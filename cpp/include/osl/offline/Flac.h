// FLAC reader: every frame type (constant, verbatim, fixed and LPC subframes, Rice/escape residuals, wasted
// bits, stereo decorrelation), 4..32 bit. CRCs are not checked. Included by AudioFile.h.
#pragma once
#include "AudioFile.h"

namespace osl {
namespace detail {

struct BitReader {
    const uint8_t* bytes;
    size_t size;
    size_t position = 0;  // in bits

    uint64_t bits(int count) {
        uint64_t value = 0;
        for (int i = 0; i < count; ++i, ++position) {
            if ((position >> 3) >= size)
                throw std::runtime_error("FLAC: truncated");
            value = (value << 1) | ((bytes[position >> 3] >> (7 - (position & 7))) & 1u);
        }
        return value;
    }
    int number(int count) { return static_cast<int>(bits(count)); }
    int64_t signedBits(int count) {
        if (count == 0)
            return 0;
        const int64_t value = static_cast<int64_t>(bits(count));
        const bool negative = (value >> (count - 1)) & 1;
        return negative ? value - (int64_t(1) << count) : value;
    }
    uint64_t unary() {
        uint64_t zeros = 0;
        while (bits(1) == 0)
            ++zeros;
        return zeros;
    }
    void alignToByte() { position = (position + 7) & ~size_t(7); }
};

struct FlacStreamInfo {
    int sampleRate = 0, channels = 0, bitsPerSample = 0;
    uint64_t totalFrames = 0;  // 0 = unknown
};

using FlacSamples = std::vector<int64_t>;

// Fills samples[order..] with the residual.
inline void readFlacResidual(BitReader& reader, int order, FlacSamples& samples) {
    const int method = reader.number(2);
    if (method > 1)
        throw std::runtime_error("FLAC: bad residual coding");
    const int parameterBits = method ? 5 : 4, escape = method ? 31 : 15;
    const int partitionOrder = reader.number(4);
    const int partitions = 1 << partitionOrder;
    const int partitionSize = static_cast<int>(samples.size()) >> partitionOrder;
    size_t i = static_cast<size_t>(order);
    for (int partition = 0; partition < partitions; ++partition) {
        const int count = partitionSize - (partition == 0 ? order : 0);
        const int parameter = reader.number(parameterBits);
        const int rawBits = parameter == escape ? reader.number(5) : 0;
        for (int j = 0; j < count; ++j) {
            if (parameter == escape) {
                samples.at(i++) = reader.signedBits(rawBits);
            } else {
                const uint64_t high = reader.unary() << parameter;
                const uint64_t folded = high | reader.bits(parameter);
                samples.at(i++) = static_cast<int64_t>(folded >> 1) ^ -static_cast<int64_t>(folded & 1);
            }
        }
    }
}

// Adds the linear prediction to the residual: samples[i] += (sum of coefficients[j] * samples[i-1-j]) >> shift.
inline void addFlacPrediction(const std::vector<int64_t>& coefficients, int shift, FlacSamples& samples) {
    for (size_t i = coefficients.size(); i < samples.size(); ++i) {
        int64_t sum = 0;
        for (size_t j = 0; j < coefficients.size(); ++j)
            sum += coefficients[j] * samples[i - 1 - j];
        samples[i] += sum >> shift;
    }
}

inline void readFlacSubframe(BitReader& reader, int bitsPerSample, int blockSize, FlacSamples& samples) {
    static const std::vector<int64_t> kFixedPredictors[] = {{}, {1}, {2, -1}, {3, -3, 1}, {4, -6, 4, -1}};
    if (reader.bits(1))
        throw std::runtime_error("FLAC: bad subframe");
    const int type = reader.number(6);
    const int wastedBits = reader.bits(1) ? static_cast<int>(reader.unary()) + 1 : 0;
    bitsPerSample -= wastedBits;

    const auto readWarmUp = [&](int order) {
        for (int i = 0; i < order; ++i)
            samples.at(static_cast<size_t>(i)) = reader.signedBits(bitsPerSample);
    };
    samples.assign(static_cast<size_t>(blockSize), 0);
    if (type == 0) {  // constant
        std::fill(samples.begin(), samples.end(), reader.signedBits(bitsPerSample));
    } else if (type == 1) {  // verbatim
        readWarmUp(blockSize);
    } else if (type >= 8 && type <= 12) {  // fixed predictor
        const int order = type - 8;
        readWarmUp(order);
        readFlacResidual(reader, order, samples);
        addFlacPrediction(kFixedPredictors[order], 0, samples);
    } else if (type >= 32) {  // LPC
        const int order = (type & 31) + 1;
        readWarmUp(order);
        const int precision = reader.number(4) + 1;
        if (precision == 16)
            throw std::runtime_error("FLAC: bad LPC precision");
        const int shift = static_cast<int>(reader.signedBits(5));
        if (shift < 0)
            throw std::runtime_error("FLAC: negative LPC shift");
        std::vector<int64_t> coefficients(static_cast<size_t>(order));
        for (auto& coefficient : coefficients)
            coefficient = reader.signedBits(precision);
        readFlacResidual(reader, order, samples);
        addFlacPrediction(coefficients, shift, samples);
    } else {
        throw std::runtime_error("FLAC: reserved subframe type");
    }
    for (auto& sample : samples)
        sample *= int64_t(1) << wastedBits;
}

// How a frame stores its two channels; below LeftSide the channels are independent.
enum FlacStereo { LeftSide = 8, SideRight = 9, MidSide = 10 };

struct FlacFrameHeader {
    int blockSize = 0, bitsPerSample = 0, channels = 0, channelCode = 0;

    // The side (difference) channel needs one more bit.
    bool isSideChannel(int channel) const {
        return channelCode == SideRight ? channel == 0 : channelCode >= LeftSide && channel == 1;
    }
};

inline int readFlacBlockSize(BitReader& reader, int code) {
    if (code == 0)
        throw std::runtime_error("FLAC: reserved block size");
    if (code == 1)
        return 192;
    if (code <= 5)
        return 576 << (code - 2);
    if (code == 6)
        return reader.number(8) + 1;
    if (code == 7)
        return reader.number(16) + 1;
    return 256 << (code - 8);
}

inline FlacFrameHeader readFlacFrameHeader(BitReader& reader, const FlacStreamInfo& info) {
    static const int kSampleSizes[8] = {0, 8, 12, 0, 16, 20, 24, 32};
    if (reader.bits(14) != 0x3FFE)
        throw std::runtime_error("FLAC: lost frame sync");
    reader.bits(2);  // reserved, blocking strategy
    const int blockSizeCode = reader.number(4);
    const int sampleRateCode = reader.number(4);
    FlacFrameHeader header;
    header.channelCode = reader.number(4);
    const int sampleSizeCode = reader.number(3);
    reader.bits(1);                        // reserved
    const uint64_t lead = reader.bits(8);  // frame or sample number, coded like UTF-8
    for (uint64_t mask = 0x40; (lead & 0x80) && (lead & mask); mask >>= 1)
        reader.bits(8);
    header.blockSize = readFlacBlockSize(reader, blockSizeCode);
    if (sampleRateCode == 12)
        reader.bits(8);
    else if (sampleRateCode == 13 || sampleRateCode == 14)
        reader.bits(16);
    reader.bits(8);  // CRC-8

    header.bitsPerSample = sampleSizeCode ? kSampleSizes[sampleSizeCode] : info.bitsPerSample;
    if (header.bitsPerSample == 0)
        throw std::runtime_error("FLAC: reserved sample size");
    header.channels = header.channelCode < LeftSide ? header.channelCode + 1 : 2;
    if (header.channelCode > MidSide || header.channels != info.channels)
        throw std::runtime_error("FLAC: bad channel assignment");
    return header;
}

// Turns a stored pair (left/side, side/right or mid/side) back into left and right.
inline void restoreFlacStereo(int channelCode, FlacSamples& first, FlacSamples& second) {
    for (size_t i = 0; i < first.size(); ++i) {
        if (channelCode == LeftSide) {
            second[i] = first[i] - second[i];
        } else if (channelCode == SideRight) {
            first[i] = first[i] + second[i];
        } else {
            const int64_t side = second[i];
            const int64_t mid = (first[i] * 2) | (side & 1);
            first[i] = (mid + side) >> 1;
            second[i] = (mid - side) >> 1;
        }
    }
}

// Reads the metadata blocks from `offset` on and leaves it at the first frame.
inline FlacStreamInfo readFlacMetadata(const uint8_t* bytes, size_t size, size_t& offset) {
    FlacStreamInfo info;
    for (bool last = false; !last;) {
        if (offset + 4 > size)
            throw std::runtime_error("FLAC: truncated metadata");
        BitReader header{bytes + offset, size - offset};
        last = header.bits(1) != 0;
        const int type = header.number(7);
        const size_t length = static_cast<size_t>(header.bits(24));
        if (type == 0) {      // STREAMINFO
            header.bits(16);  // block and frame size limits
            header.bits(16);
            header.bits(24);
            header.bits(24);
            info.sampleRate = header.number(20);
            info.channels = header.number(3) + 1;
            info.bitsPerSample = header.number(5) + 1;
            info.totalFrames = header.bits(36);
        }
        offset += 4 + length;
    }
    if (info.bitsPerSample == 0)
        throw std::runtime_error("FLAC: no STREAMINFO");
    return info;
}

// Length of an ID3v2 tag in front of the stream, 0 if there is none.
inline size_t id3Length(const std::vector<char>& bytes) {
    if (bytes.size() < 10 || !hasTag(bytes, 0, "ID3"))
        return 0;
    size_t length = 0;
    for (size_t i = 6; i < 10; ++i)
        length = (length << 7) | static_cast<size_t>(bytes[i] & 0x7F);
    return 10 + length;
}

}  // namespace detail

inline AudioFile readFlac(const std::string& path) {
    const std::vector<char> raw = detail::readBytes(path);
    const auto* bytes = reinterpret_cast<const uint8_t*>(raw.data());
    size_t offset = detail::id3Length(raw);
    if (!detail::hasTag(raw, offset, "fLaC"))
        throw std::runtime_error("not a FLAC");
    offset += 4;
    const detail::FlacStreamInfo info = detail::readFlacMetadata(bytes, raw.size(), offset);

    AudioFile file;
    file.sampleRate = info.sampleRate;
    file.channels = info.channels;
    file.samples.reserve(static_cast<size_t>(info.totalFrames) * static_cast<size_t>(info.channels));
    const double scale = 1.0 / static_cast<double>(int64_t(1) << (info.bitsPerSample - 1));
    std::vector<detail::FlacSamples> channels(static_cast<size_t>(info.channels));
    detail::BitReader reader{bytes, raw.size(), offset * 8};
    uint64_t framesRead = 0;
    while ((reader.position >> 3) + 2 <= raw.size() && (!info.totalFrames || framesRead < info.totalFrames)) {
        const detail::FlacFrameHeader header = detail::readFlacFrameHeader(reader, info);
        for (int ch = 0; ch < header.channels; ++ch)
            detail::readFlacSubframe(reader, header.bitsPerSample + (header.isSideChannel(ch) ? 1 : 0),
                                     header.blockSize, channels[static_cast<size_t>(ch)]);
        reader.alignToByte();
        reader.bits(16);  // CRC-16
        if (header.channelCode >= detail::LeftSide)
            detail::restoreFlacStereo(header.channelCode, channels[0], channels[1]);

        uint64_t take = static_cast<uint64_t>(header.blockSize);
        if (info.totalFrames)
            take = std::min(take, info.totalFrames - framesRead);
        for (size_t i = 0; i < take; ++i)
            for (const auto& channel : channels)
                file.samples.push_back(static_cast<float>(static_cast<double>(channel[i]) * scale));
        framesRead += take;
    }
    return file;
}

}  // namespace osl
