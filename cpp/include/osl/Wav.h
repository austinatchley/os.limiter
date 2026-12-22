// osl::Wav - audio file I/O for the offline tools.
// Reads WAV (PCM 8/16/24/32, float 32/64), AIFF/AIFC (PCM 8/16/24/32 big- or little-endian, float 32/64)
// and FLAC (all subframe types, 4..32 bit), with the same sample values soundfile/libsndfile gives:
// integer PCM is divided by 2^(bits-1). readAudio picks the format from the file's magic bytes.
// Writes WAV float 32, or PCM 16/24 as libsndfile does.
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

struct Wav {
    int fs = 48000, ch = 2;
    std::vector<float> d;
};  // interleaved

namespace detail {
inline std::vector<char> slurp(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error(std::string("cannot open ") + path);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), {});
}

// One interleaved sample from raw bytes: integer PCM (signed, or unsigned for 8 bit in WAV) or IEEE float.
inline float decodeSample(const char* p, int bits, bool isFloat, bool bigEndian, bool unsigned8) {
    const int nb = bits / 8;
    uint8_t b[8];
    for (int i = 0; i < nb; ++i)
        b[i] = static_cast<uint8_t>(p[bigEndian ? nb - 1 - i : i]);  // to little-endian
    if (isFloat) {
        if (bits == 32) {
            float v;
            std::memcpy(&v, b, 4);
            return v;
        }
        double v;
        std::memcpy(&v, b, 8);
        return static_cast<float>(v);
    }
    if (bits == 8 && unsigned8)
        return static_cast<float>(static_cast<int>(b[0]) - 128) / 128.0f;
    int64_t v = 0;
    for (int i = 0; i < nb; ++i)
        v |= static_cast<int64_t>(b[i]) << (8 * i);
    if (v & (int64_t(1) << (bits - 1)))
        v -= int64_t(1) << bits;  // sign-extend
    return static_cast<float>(static_cast<double>(v) / static_cast<double>(int64_t(1) << (bits - 1)));
}

inline void checkFormat(int bits, bool isFloat, const char* what) {
    const bool ok = isFloat ? (bits == 32 || bits == 64) : (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    if (!ok)
        throw std::runtime_error(std::string("unsupported ") + what + " sample format");
}
}  // namespace detail

inline Wav readWav(const char* path) {
    std::vector<char> buf = detail::slurp(path);
    auto u16 = [&](size_t o) {
        uint16_t v;
        std::memcpy(&v, &buf[o], 2);
        return v;
    };
    auto u32 = [&](size_t o) {
        uint32_t v;
        std::memcpy(&v, &buf[o], 4);
        return v;
    };
    if (buf.size() < 12 || std::memcmp(&buf[0], "RIFF", 4) || std::memcmp(&buf[8], "WAVE", 4))
        throw std::runtime_error("not a WAV");
    Wav w;
    int fmt = 0, bits = 0;
    size_t o = 12;
    while (o + 8 <= buf.size()) {
        uint32_t sz = u32(o + 4);
        if (!std::memcmp(&buf[o], "fmt ", 4)) {
            fmt = u16(o + 8);
            w.ch = u16(o + 10);
            w.fs = static_cast<int>(u32(o + 12));
            bits = u16(o + 22);
            if (fmt == 0xFFFE)
                fmt = u16(o + 8 + 24);
        } else if (!std::memcmp(&buf[o], "data", 4)) {
            if (fmt != 1 && fmt != 3)
                throw std::runtime_error("unsupported WAV format");
            detail::checkFormat(bits, fmt == 3, "WAV");
            const size_t avail = std::min<size_t>(sz, buf.size() - (o + 8));
            const size_t n = avail / static_cast<size_t>(bits / 8);
            w.d.resize(n - n % static_cast<size_t>(w.ch));
            const char* p = &buf[o + 8];
            for (size_t i = 0; i < w.d.size(); ++i)
                w.d[i] = detail::decodeSample(p + i * static_cast<size_t>(bits / 8), bits, fmt == 3, false, true);
        }
        o += 8 + sz + (sz & 1);
    }
    return w;
}

// AIFF and AIFC (NONE/twos big-endian; sowt, 42n1, 23ni little-endian 16/24/32 bit; fl32/fl64 float).
inline Wav readAiff(const char* path) {
    std::vector<char> buf = detail::slurp(path);
    auto be = [&](size_t o, int n) {
        uint64_t v = 0;
        for (int i = 0; i < n; ++i)
            v = (v << 8) | static_cast<uint8_t>(buf[o + static_cast<size_t>(i)]);
        return v;
    };
    if (buf.size() < 12 || std::memcmp(&buf[0], "FORM", 4) ||
        (std::memcmp(&buf[8], "AIFF", 4) && std::memcmp(&buf[8], "AIFC", 4)))
        throw std::runtime_error("not an AIFF");
    const bool aifc = !std::memcmp(&buf[8], "AIFC", 4);
    Wav w;
    int bits = 0;
    bool isFloat = false, little = false, haveComm = false;
    size_t o = 12;
    while (o + 8 <= buf.size()) {
        const size_t sz = static_cast<size_t>(be(o + 4, 4));
        if (!std::memcmp(&buf[o], "COMM", 4) && o + 26 <= buf.size()) {
            w.ch = static_cast<int>(be(o + 8, 2));
            bits = static_cast<int>(be(o + 14, 2));
            const int ex = static_cast<int>(be(o + 16, 2) & 0x7FFF);  // 80-bit extended rate
            const uint64_t mant = be(o + 18, 8);
            w.fs = static_cast<int>(std::lround(std::ldexp(static_cast<double>(mant), ex - 16383 - 63)));
            if (aifc && o + 30 <= buf.size()) {
                const char* c = &buf[o + 26];
                if (!std::memcmp(c, "sowt", 4) || !std::memcmp(c, "42n1", 4) || !std::memcmp(c, "23ni", 4))
                    little = true;
                else if (!std::memcmp(c, "fl32", 4) || !std::memcmp(c, "FL32", 4)) {
                    isFloat = true;
                    bits = 32;
                } else if (!std::memcmp(c, "fl64", 4) || !std::memcmp(c, "FL64", 4)) {
                    isFloat = true;
                    bits = 64;
                } else if (std::memcmp(c, "NONE", 4) && std::memcmp(c, "twos", 4))
                    throw std::runtime_error("unsupported AIFC compression");
            }
            bits = (bits + 7) / 8 * 8;  // stored size of e.g. 20-bit
            haveComm = true;
        } else if (!std::memcmp(&buf[o], "SSND", 4)) {
            if (!haveComm)
                throw std::runtime_error("AIFF: SSND before COMM");
            detail::checkFormat(bits, isFloat, "AIFF");
            const size_t start = o + 16 + static_cast<size_t>(be(o + 8, 4));
            const size_t end = std::min(o + 8 + sz, buf.size());
            const size_t n = end > start ? (end - start) / static_cast<size_t>(bits / 8) : 0;
            w.d.resize(n - n % static_cast<size_t>(w.ch));
            for (size_t i = 0; i < w.d.size(); ++i)
                w.d[i] = detail::decodeSample(&buf[start + i * static_cast<size_t>(bits / 8)], bits, isFloat, !little,
                                              false);
        }
        o += 8 + sz + (sz & 1);
    }
    if (!haveComm)
        throw std::runtime_error("AIFF: no COMM chunk");
    return w;
}

// FLAC: STREAMINFO, then every frame (constant, verbatim, fixed and LPC subframes, Rice/escape residuals,
// wasted bits, stereo decorrelation). CRCs are not checked.
namespace detail {
struct BitReader {
    const uint8_t* p;
    size_t n, pos = 0;  // pos in bits
    uint64_t u(int k) {
        uint64_t v = 0;
        for (int i = 0; i < k; ++i, ++pos) {
            if ((pos >> 3) >= n)
                throw std::runtime_error("FLAC: truncated");
            v = (v << 1) | ((p[pos >> 3] >> (7 - (pos & 7))) & 1u);
        }
        return v;
    }
    int64_t s(int k) {
        if (k == 0)
            return 0;
        uint64_t v = u(k);
        return (v >> (k - 1)) & 1 ? static_cast<int64_t>(v) - (int64_t(1) << k) : static_cast<int64_t>(v);
    }
    uint64_t unary() {
        uint64_t z = 0;
        while (u(1) == 0)
            ++z;
        return z;
    }
    void align() { pos = (pos + 7) & ~size_t(7); }
};

inline void flacResidual(BitReader& br, int order, int bs, std::vector<int64_t>& out) {
    const int method = static_cast<int>(br.u(2));
    if (method > 1)
        throw std::runtime_error("FLAC: bad residual coding");
    const int pbits = method ? 5 : 4, escape = method ? 31 : 15;
    const int porder = static_cast<int>(br.u(4));
    const int parts = 1 << porder;
    int i = order;
    for (int part = 0; part < parts; ++part) {
        const int cnt = (bs >> porder) - (part == 0 ? order : 0);
        const int k = static_cast<int>(br.u(pbits));
        if (k == escape) {
            const int nb = static_cast<int>(br.u(5));
            for (int j = 0; j < cnt; ++j)
                out[static_cast<size_t>(i++)] = br.s(nb);
        } else {
            for (int j = 0; j < cnt; ++j) {
                const uint64_t v = (br.unary() << k) | br.u(k);
                out[static_cast<size_t>(i++)] = static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1);
            }
        }
    }
}

inline void flacSubframe(BitReader& br, int bps, int bs, std::vector<int64_t>& x) {
    if (br.u(1))
        throw std::runtime_error("FLAC: bad subframe");
    const int type = static_cast<int>(br.u(6));
    int wasted = 0;
    if (br.u(1))
        wasted = static_cast<int>(br.unary()) + 1;
    bps -= wasted;
    x.assign(static_cast<size_t>(bs), 0);
    if (type == 0) {
        const int64_t v = br.s(bps);
        for (auto& s : x)
            s = v;
    } else if (type == 1) {
        for (auto& s : x)
            s = br.s(bps);
    } else if (type >= 8 && type <= 12) {
        const int order = type - 8;
        for (int i = 0; i < order; ++i)
            x[static_cast<size_t>(i)] = br.s(bps);
        flacResidual(br, order, bs, x);
        for (size_t i = static_cast<size_t>(order); i < x.size(); ++i) {
            int64_t pr = 0;
            switch (order) {
                case 1: pr = x[i - 1]; break;
                case 2: pr = 2 * x[i - 1] - x[i - 2]; break;
                case 3: pr = 3 * x[i - 1] - 3 * x[i - 2] + x[i - 3]; break;
                case 4: pr = 4 * x[i - 1] - 6 * x[i - 2] + 4 * x[i - 3] - x[i - 4]; break;
                default: break;
            }
            x[i] += pr;
        }
    } else if (type >= 32) {
        const int order = (type & 31) + 1;
        for (int i = 0; i < order; ++i)
            x[static_cast<size_t>(i)] = br.s(bps);
        const int prec = static_cast<int>(br.u(4)) + 1;
        if (prec == 16)
            throw std::runtime_error("FLAC: bad LPC precision");
        const int shift = static_cast<int>(br.s(5));
        if (shift < 0)
            throw std::runtime_error("FLAC: negative LPC shift");
        std::vector<int64_t> c(static_cast<size_t>(order));
        for (auto& v : c)
            v = br.s(prec);
        flacResidual(br, order, bs, x);
        for (size_t i = static_cast<size_t>(order); i < x.size(); ++i) {
            int64_t acc = 0;
            for (int j = 0; j < order; ++j)
                acc += c[static_cast<size_t>(j)] * x[i - 1 - static_cast<size_t>(j)];
            x[i] += acc >> shift;
        }
    } else
        throw std::runtime_error("FLAC: reserved subframe type");
    if (wasted)
        for (auto& s : x)
            s *= int64_t(1) << wasted;
}
}  // namespace detail

inline Wav readFlac(const char* path) {
    std::vector<char> raw = detail::slurp(path);
    const auto* b = reinterpret_cast<const uint8_t*>(raw.data());
    size_t o = 0;
    if (raw.size() >= 10 && !std::memcmp(b, "ID3", 3))  // skip an ID3v2 tag
        o = 10 + ((size_t(b[6] & 0x7F) << 21) | (size_t(b[7] & 0x7F) << 14) | (size_t(b[8] & 0x7F) << 7) |
                  size_t(b[9] & 0x7F));
    if (raw.size() < o + 4 || std::memcmp(b + o, "fLaC", 4))
        throw std::runtime_error("not a FLAC");
    o += 4;
    Wav w;
    int bps = 0;
    uint64_t total = 0;
    bool last = false;
    while (!last) {
        if (o + 4 > raw.size())
            throw std::runtime_error("FLAC: truncated metadata");
        last = b[o] & 0x80;
        const int type = b[o] & 0x7F;
        const size_t len = (size_t(b[o + 1]) << 16) | (size_t(b[o + 2]) << 8) | b[o + 3];
        if (type == 0) {
            detail::BitReader m{b + o + 4, len};
            m.u(16);
            m.u(16);
            m.u(24);
            m.u(24);
            w.fs = static_cast<int>(m.u(20));
            w.ch = static_cast<int>(m.u(3)) + 1;
            bps = static_cast<int>(m.u(5)) + 1;
            total = m.u(36);
        }
        o += 4 + len;
    }
    if (!bps)
        throw std::runtime_error("FLAC: no STREAMINFO");
    if (total)
        w.d.reserve(static_cast<size_t>(total) * static_cast<size_t>(w.ch));
    detail::BitReader br{b, raw.size(), o * 8};
    std::vector<std::vector<int64_t>> sub(static_cast<size_t>(w.ch));
    const double scale = 1.0 / static_cast<double>(int64_t(1) << (bps - 1));
    uint64_t done = 0;
    while ((br.pos >> 3) + 2 <= raw.size() && (!total || done < total)) {
        if (br.u(14) != 0x3FFE)
            throw std::runtime_error("FLAC: lost frame sync");
        br.u(1);
        br.u(1);
        const int bsCode = static_cast<int>(br.u(4)), srCode = static_cast<int>(br.u(4));
        const int chCode = static_cast<int>(br.u(4)), ssCode = static_cast<int>(br.u(3));
        br.u(1);
        const uint64_t lead = br.u(8);  // UTF-8 coded frame/sample number
        for (uint64_t m = 0x40; lead & 0x80 && lead & m; m >>= 1)
            br.u(8);
        int bs = 0;
        if (bsCode == 1)
            bs = 192;
        else if (bsCode >= 2 && bsCode <= 5)
            bs = 576 << (bsCode - 2);
        else if (bsCode == 6)
            bs = static_cast<int>(br.u(8)) + 1;
        else if (bsCode == 7)
            bs = static_cast<int>(br.u(16)) + 1;
        else if (bsCode >= 8)
            bs = 256 << (bsCode - 8);
        else
            throw std::runtime_error("FLAC: reserved block size");
        if (srCode == 12)
            br.u(8);
        else if (srCode == 13 || srCode == 14)
            br.u(16);
        br.u(8);  // CRC-8
        static const int kSs[8] = {0, 8, 12, 0, 16, 20, 24, 32};
        const int fbps = ssCode ? kSs[ssCode] : bps;
        if (!fbps)
            throw std::runtime_error("FLAC: reserved sample size");
        const int nch = chCode < 8 ? chCode + 1 : 2;
        if (chCode > 10 || nch != w.ch)
            throw std::runtime_error("FLAC: bad channel assignment");
        for (int c = 0; c < nch; ++c) {
            const bool side = (chCode == 8 && c == 1) || (chCode == 9 && c == 0) || (chCode == 10 && c == 1);
            detail::flacSubframe(br, fbps + (side ? 1 : 0), bs, sub[static_cast<size_t>(c)]);
        }
        br.align();
        br.u(16);  // CRC-16
        if (chCode >= 8) {
            auto& a = sub[0];
            auto& s = sub[1];
            for (size_t i = 0; i < a.size(); ++i) {
                if (chCode == 8)
                    s[i] = a[i] - s[i];  // left/side
                else if (chCode == 9)
                    a[i] = a[i] + s[i];  // side/right
                else {
                    const int64_t mid = (a[i] * 2) | (s[i] & 1);
                    a[i] = (mid + s[i]) >> 1;
                    s[i] = (mid - s[i]) >> 1;
                }
            }
        }
        const size_t take = total ? static_cast<size_t>(std::min<uint64_t>(static_cast<uint64_t>(bs), total - done))
                                  : static_cast<size_t>(bs);
        for (size_t i = 0; i < take; ++i)
            for (int c = 0; c < nch; ++c)
                w.d.push_back(static_cast<float>(static_cast<double>(sub[static_cast<size_t>(c)][i]) * scale));
        done += take;
    }
    return w;
}

// Any supported file, by its magic bytes.
inline Wav readAudio(const char* path) {
    char m[12] = {};
    {
        std::ifstream f(path, std::ios::binary);
        if (!f)
            throw std::runtime_error(std::string("cannot open ") + path);
        f.read(m, 12);
    }
    if (!std::memcmp(m, "RIFF", 4))
        return readWav(path);
    if (!std::memcmp(m, "FORM", 4))
        return readAiff(path);
    if (!std::memcmp(m, "fLaC", 4) || !std::memcmp(m, "ID3", 3))
        return readFlac(path);
    throw std::runtime_error(std::string(path) + ": not WAV, AIFF or FLAC");
}

inline bool isAudioPath(const std::string& path) {
    std::string low = path;
    for (auto& c : low)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* e : {".wav", ".flac", ".aif", ".aiff"}) {
        const size_t n = std::strlen(e);
        if (low.size() >= n && low.compare(low.size() - n, n, e) == 0)
            return true;
    }
    return false;
}

inline void writeWav(const char* path, const Wav& w) {
    std::ofstream f(path, std::ios::binary);
    uint32_t data = static_cast<uint32_t>(w.d.size() * 4);
    auto w32 = [&](uint32_t v) {
        f.write(reinterpret_cast<char*>(&v), 4);
    };
    auto w16 = [&](uint16_t v) {
        f.write(reinterpret_cast<char*>(&v), 2);
    };
    f.write("RIFF", 4);
    w32(36 + data);
    f.write("WAVEfmt ", 8);
    w32(16);
    w16(3);
    w16(static_cast<uint16_t>(w.ch));
    w32(static_cast<uint32_t>(w.fs));
    w32(static_cast<uint32_t>(w.fs * w.ch * 4));
    w16(static_cast<uint16_t>(w.ch * 4));
    w16(32);
    f.write("data", 4);
    w32(data);
    f.write(reinterpret_cast<const char*>(w.d.data()), data);
}

// Integer PCM (16 or 24 bit) converted as libsndfile (soundfile.write) does with clipping on:
// scale by 2^31, clip to int32, round half-even, keep the top bits. Same bytes as the Python tools
// write (checked against libsndfile 1.2.2).
inline void writeWavPcm(const char* path, const Wav& w, int bits) {
    if (bits != 16 && bits != 24)
        throw std::runtime_error("writeWavPcm: 16 or 24 bits");
    const int bps = bits / 8;
    std::vector<char> pcm(w.d.size() * static_cast<size_t>(bps));
    for (size_t i = 0; i < w.d.size(); ++i) {
        const double s = static_cast<double>(w.d[i]) * 2147483648.0;  // exact
        const int64_t v32 = s >= 2147483647.0 ? 2147483647 : s <= -2147483648.0 ? -2147483648LL : std::llrint(s);
        const int64_t v = v32 >> (32 - bits);
        for (int b = 0; b < bps; ++b)
            pcm[i * static_cast<size_t>(bps) + static_cast<size_t>(b)] = static_cast<char>((v >> (8 * b)) & 0xFF);
    }
    std::ofstream f(path, std::ios::binary);
    const uint32_t data = static_cast<uint32_t>(pcm.size());
    auto w32 = [&](uint32_t v) {
        f.write(reinterpret_cast<char*>(&v), 4);
    };
    auto w16 = [&](uint16_t v) {
        f.write(reinterpret_cast<char*>(&v), 2);
    };
    f.write("RIFF", 4);
    w32(36 + data);
    f.write("WAVEfmt ", 8);
    w32(16);
    w16(1);
    w16(static_cast<uint16_t>(w.ch));
    w32(static_cast<uint32_t>(w.fs));
    w32(static_cast<uint32_t>(w.fs * w.ch * bps));
    w16(static_cast<uint16_t>(w.ch * bps));
    w16(static_cast<uint16_t>(bits));
    f.write("data", 4);
    w32(data);
    f.write(pcm.data(), static_cast<std::streamsize>(data));
}

// Split an interleaved WAV into two channels (mono is duplicated).
inline void deinterleave(const Wav& w, std::vector<double>& l, std::vector<double>& r) {
    const size_t ch = static_cast<size_t>(w.ch), n = w.d.size() / ch;
    l.resize(n);
    r.resize(n);
    for (size_t i = 0; i < n; ++i) {
        l[i] = static_cast<double>(w.d[i * ch]);
        r[i] = static_cast<double>(w.d[i * ch + (ch > 1 ? 1 : 0)]);
    }
}

}  // namespace osl
