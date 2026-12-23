// osl::AudioFile - audio file I/O for the offline tools.
// Reads WAV (PCM 8/16/24/32, float 32/64), AIFF/AIFC (PCM 8/16/24/32 big- or little-endian, float 32/64)
// and FLAC (Flac.h), with the same sample values libsndfile gives: integer PCM is divided by 2^(bits-1).
// Writes WAV: float 32, or PCM 16/24 as libsndfile does.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace osl {

struct AudioFile {
    int sampleRate = 48000;
    int channels = 2;
    std::vector<float> samples;  // interleaved

    int64_t frames() const { return static_cast<int64_t>(samples.size() / static_cast<size_t>(channels)); }
};

namespace detail {

inline std::vector<char> readBytes(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("cannot open " + path);
    return std::vector<char>((std::istreambuf_iterator<char>(file)), {});
}

// A four-character tag at `offset`; false past the end.
inline bool hasTag(const std::vector<char>& bytes, size_t offset, const char* tag) {
    const size_t length = std::strlen(tag);
    return offset + length <= bytes.size() && std::memcmp(&bytes[offset], tag, length) == 0;
}

inline uint64_t readUnsigned(const std::vector<char>& bytes, size_t offset, int count, bool bigEndian) {
    if (offset + static_cast<size_t>(count) > bytes.size())
        throw std::runtime_error("truncated audio file");
    uint64_t value = 0;
    for (int i = 0; i < count; ++i) {
        const size_t position = offset + static_cast<size_t>(bigEndian ? i : count - 1 - i);
        value = (value << 8) | static_cast<uint8_t>(bytes[position]);
    }
    return value;
}

struct SampleFormat {
    int bits = 0;
    bool isFloat = false;
    bool bigEndian = false;
    bool unsigned8 = false;  // 8-bit WAV is unsigned

    size_t bytes() const { return static_cast<size_t>(bits / 8); }
    void check(const std::string& what) const {
        const bool known = isFloat ? (bits == 32 || bits == 64) : (bits == 8 || bits == 16 || bits == 24 || bits == 32);
        if (!known)
            throw std::runtime_error("unsupported " + what + " sample format");
    }
};

inline float decodeSample(const char* bytes, const SampleFormat& format) {
    const int count = format.bits / 8;
    uint8_t little[8];
    for (int i = 0; i < count; ++i)
        little[i] = static_cast<uint8_t>(bytes[format.bigEndian ? count - 1 - i : i]);
    if (format.isFloat && format.bits == 32) {
        float value;
        std::memcpy(&value, little, 4);
        return value;
    }
    if (format.isFloat) {
        double value;
        std::memcpy(&value, little, 8);
        return static_cast<float>(value);
    }
    if (format.unsigned8)
        return static_cast<float>(static_cast<int>(little[0]) - 128) / 128.0f;
    int64_t value = 0;
    for (int i = 0; i < count; ++i)
        value |= static_cast<int64_t>(little[i]) << (8 * i);
    const int64_t fullScale = int64_t(1) << (format.bits - 1);
    if (value & fullScale)
        value -= 2 * fullScale;  // sign-extend
    return static_cast<float>(static_cast<double>(value) / static_cast<double>(fullScale));
}

// Decodes bytes [begin, end), cut to the end of the file and to whole frames.
inline std::vector<float> decodeSamples(const std::vector<char>& bytes, size_t begin, size_t end, int channels,
                                        const SampleFormat& format) {
    end = std::min(end, bytes.size());
    size_t count = end > begin ? (end - begin) / format.bytes() : 0;
    count -= count % static_cast<size_t>(channels);
    std::vector<float> samples(count);
    for (size_t i = 0; i < count; ++i)
        samples[i] = decodeSample(&bytes[begin + i * format.bytes()], format);
    return samples;
}

inline void checkChannels(const AudioFile& file) {
    if (file.channels < 1)
        throw std::runtime_error("audio file has no channels");
}

}  // namespace detail

inline AudioFile readWav(const std::string& path) {
    constexpr int kPcm = 1, kFloat = 3, kExtensible = 0xFFFE;
    const std::vector<char> bytes = detail::readBytes(path);
    const auto read = [&](size_t offset, int count) {
        return static_cast<uint32_t>(detail::readUnsigned(bytes, offset, count, false));
    };
    if (!detail::hasTag(bytes, 0, "RIFF") || !detail::hasTag(bytes, 8, "WAVE"))
        throw std::runtime_error("not a WAV");

    AudioFile file;
    detail::SampleFormat format;
    int encoding = 0;
    for (size_t chunk = 12; chunk + 8 <= bytes.size();) {
        const size_t size = read(chunk + 4, 4), body = chunk + 8;
        if (detail::hasTag(bytes, chunk, "fmt ")) {
            encoding = static_cast<int>(read(body, 2));
            file.channels = static_cast<int>(read(body + 2, 2));
            file.sampleRate = static_cast<int>(read(body + 4, 4));
            format.bits = static_cast<int>(read(body + 14, 2));
            if (encoding == kExtensible)
                encoding = static_cast<int>(read(body + 24, 2));
            format.isFloat = encoding == kFloat;
            format.unsigned8 = encoding == kPcm && format.bits == 8;
        } else if (detail::hasTag(bytes, chunk, "data")) {
            if (encoding != kPcm && encoding != kFloat)
                throw std::runtime_error("unsupported WAV format");
            format.check("WAV");
            detail::checkChannels(file);
            file.samples = detail::decodeSamples(bytes, body, body + size, file.channels, format);
        }
        chunk = body + size + (size & 1);
    }
    return file;
}

namespace detail {

// AIFC compression types: NONE/twos big-endian; sowt, 42n1, 23ni little-endian 16/24/32 bit; fl32/fl64 float.
inline void applyAifcCompression(const std::vector<char>& bytes, size_t offset, SampleFormat& format) {
    const auto is = [&](const char* tag) {
        return hasTag(bytes, offset, tag);
    };
    if (is("sowt") || is("42n1") || is("23ni")) {
        format.bigEndian = false;
    } else if (is("fl32") || is("FL32")) {
        format.isFloat = true;
        format.bits = 32;
    } else if (is("fl64") || is("FL64")) {
        format.isFloat = true;
        format.bits = 64;
    } else if (!is("NONE") && !is("twos")) {
        throw std::runtime_error("unsupported AIFC compression");
    }
}

}  // namespace detail

inline AudioFile readAiff(const std::string& path) {
    const std::vector<char> bytes = detail::readBytes(path);
    const auto read = [&](size_t offset, int count) {
        return detail::readUnsigned(bytes, offset, count, true);
    };
    const bool isAifc = detail::hasTag(bytes, 8, "AIFC");
    if (!detail::hasTag(bytes, 0, "FORM") || (!isAifc && !detail::hasTag(bytes, 8, "AIFF")))
        throw std::runtime_error("not an AIFF");

    AudioFile file;
    detail::SampleFormat format;
    format.bigEndian = true;
    bool haveFormat = false;
    for (size_t chunk = 12; chunk + 8 <= bytes.size();) {
        const size_t size = static_cast<size_t>(read(chunk + 4, 4)), body = chunk + 8;
        if (detail::hasTag(bytes, chunk, "COMM")) {
            file.channels = static_cast<int>(read(body, 2));
            format.bits = static_cast<int>(read(body + 6, 2));
            const int exponent = static_cast<int>(read(body + 8, 2) & 0x7FFF);  // 80-bit extended sample rate
            const double mantissa = static_cast<double>(read(body + 10, 8));
            file.sampleRate = static_cast<int>(std::lround(std::ldexp(mantissa, exponent - 16383 - 63)));
            if (isAifc)
                detail::applyAifcCompression(bytes, body + 18, format);
            format.bits = (format.bits + 7) / 8 * 8;  // stored size of e.g. 20-bit
            haveFormat = true;
        } else if (detail::hasTag(bytes, chunk, "SSND")) {
            if (!haveFormat)
                throw std::runtime_error("AIFF: SSND before COMM");
            format.check("AIFF");
            detail::checkChannels(file);
            const size_t begin = body + 8 + static_cast<size_t>(read(body, 4));
            file.samples = detail::decodeSamples(bytes, begin, body + size, file.channels, format);
        }
        chunk = body + size + (size & 1);
    }
    if (!haveFormat)
        throw std::runtime_error("AIFF: no COMM chunk");
    return file;
}

}  // namespace osl

#include "Flac.h"

namespace osl {

// Any supported file, by its magic bytes.
inline AudioFile readAudio(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("cannot open " + path);
    std::vector<char> magic(4);
    file.read(magic.data(), 4);
    if (detail::hasTag(magic, 0, "RIFF"))
        return readWav(path);
    if (detail::hasTag(magic, 0, "FORM"))
        return readAiff(path);
    if (detail::hasTag(magic, 0, "fLaC") || detail::hasTag(magic, 0, "ID3"))
        return readFlac(path);
    throw std::runtime_error(path + ": not WAV, AIFF or FLAC");
}

inline bool isAudioPath(const std::string& path) {
    std::string lower = path;
    for (auto& c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const std::string extension : {".wav", ".flac", ".aif", ".aiff"})
        if (lower.size() >= extension.size() &&
            lower.compare(lower.size() - extension.size(), extension.size(), extension) == 0)
            return true;
    return false;
}

namespace detail {

// Integer PCM as libsndfile writes it with clipping on: scale by 2^31, clip to int32, round half-even, keep
// the top bits (checked against libsndfile 1.2.2).
inline std::vector<char> encodePcm(const std::vector<float>& samples, int bits) {
    std::vector<char> bytes;
    bytes.reserve(samples.size() * static_cast<size_t>(bits / 8));
    for (const float sample : samples) {
        const double scaled = std::clamp(static_cast<double>(sample) * 2147483648.0, -2147483648.0, 2147483647.0);
        const int64_t value = static_cast<int64_t>(std::llrint(scaled)) >> (32 - bits);
        for (int shift = 0; shift < bits; shift += 8)
            bytes.push_back(static_cast<char>((value >> shift) & 0xFF));
    }
    return bytes;
}

}  // namespace detail

// bits: 16 or 24 (integer), 32 (float)
inline void writeWav(const std::string& path, const AudioFile& audio, int bits = 32) {
    if (bits != 16 && bits != 24 && bits != 32)
        throw std::runtime_error("WAV output is 16, 24 or 32 bits, not " + std::to_string(bits));
    std::vector<char> data;
    if (bits == 32) {
        data.resize(audio.samples.size() * sizeof(float));
        if (!data.empty())
            std::memcpy(data.data(), audio.samples.data(), data.size());
    } else {
        data = detail::encodePcm(audio.samples, bits);
    }

    std::ofstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("cannot write " + path);
    const auto write = [&](uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i)
            file.put(static_cast<char>((value >> (8 * i)) & 0xFF));
    };
    const uint32_t dataSize = static_cast<uint32_t>(data.size());
    const uint32_t frameSize = static_cast<uint32_t>(audio.channels * bits / 8);
    const uint32_t sampleRate = static_cast<uint32_t>(audio.sampleRate);
    file.write("RIFF", 4);
    write(36 + dataSize, 4);
    file.write("WAVEfmt ", 8);
    write(16, 4);
    write(bits == 32 ? 3 : 1, 2);  // float : PCM
    write(static_cast<uint32_t>(audio.channels), 2);
    write(sampleRate, 4);
    write(sampleRate * frameSize, 4);
    write(frameSize, 2);
    write(static_cast<uint32_t>(bits), 2);
    file.write("data", 4);
    write(dataSize, 4);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
}

}  // namespace osl
