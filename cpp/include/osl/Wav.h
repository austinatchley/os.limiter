// osl::Wav - minimal WAV reader/writer for the offline tools (PCM 16/24, float 32; writes float 32).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace osl {

struct Wav { int fs = 48000, ch = 2; std::vector<float> d; };  // interleaved

inline Wav readWav(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error(std::string("cannot open ") + path);
    std::vector<char> buf((std::istreambuf_iterator<char>(f)), {});
    auto u16 = [&](size_t o) { uint16_t v; std::memcpy(&v, &buf[o], 2); return v; };
    auto u32 = [&](size_t o) { uint32_t v; std::memcpy(&v, &buf[o], 4); return v; };
    if (buf.size() < 12 || std::memcmp(&buf[0], "RIFF", 4) || std::memcmp(&buf[8], "WAVE", 4)) throw std::runtime_error("not a WAV");
    Wav w; int fmt = 0, bits = 0; size_t o = 12;
    while (o + 8 <= buf.size()) {
        uint32_t sz = u32(o + 4);
        if (!std::memcmp(&buf[o], "fmt ", 4)) {
            fmt = u16(o + 8); w.ch = u16(o + 10); w.fs = static_cast<int>(u32(o + 12)); bits = u16(o + 22);
            if (fmt == 0xFFFE) fmt = u16(o + 8 + 24);
        } else if (!std::memcmp(&buf[o], "data", 4)) {
            size_t n = sz / (bits / 8); w.d.resize(n); const char* p = &buf[o + 8];
            for (size_t i = 0; i < n; ++i) {
                if (fmt == 3 && bits == 32) { float v; std::memcpy(&v, p + 4 * i, 4); w.d[i] = v; }
                else if (fmt == 1 && bits == 16) { int16_t v; std::memcpy(&v, p + 2 * i, 2); w.d[i] = v / 32768.0f; }
                else if (fmt == 1 && bits == 24) {
                    int32_t v = (uint8_t)p[3 * i] | ((uint8_t)p[3 * i + 1] << 8) | ((int8_t)p[3 * i + 2] << 16);
                    w.d[i] = v / 8388608.0f;
                } else throw std::runtime_error("unsupported WAV format");
            }
        }
        o += 8 + sz + (sz & 1);
    }
    return w;
}

inline void writeWav(const char* path, const Wav& w) {
    std::ofstream f(path, std::ios::binary);
    uint32_t data = static_cast<uint32_t>(w.d.size() * 4);
    auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<char*>(&v), 4); };
    auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<char*>(&v), 2); };
    f.write("RIFF", 4); w32(36 + data); f.write("WAVEfmt ", 8); w32(16); w16(3); w16(static_cast<uint16_t>(w.ch));
    w32(static_cast<uint32_t>(w.fs)); w32(static_cast<uint32_t>(w.fs * w.ch * 4)); w16(static_cast<uint16_t>(w.ch * 4)); w16(32);
    f.write("data", 4); w32(data); f.write(reinterpret_cast<const char*>(w.d.data()), data);
}

// Integer PCM (16 or 24 bit) converted as libsndfile (soundfile.write) does with clipping on:
// scale by 2^31, clip to int32, round half-even, keep the top bits. Same bytes as the Python tools
// write (checked against libsndfile 1.2.2).
inline void writeWavPcm(const char* path, const Wav& w, int bits) {
    if (bits != 16 && bits != 24) throw std::runtime_error("writeWavPcm: 16 or 24 bits");
    const int bps = bits / 8;
    std::vector<char> pcm(w.d.size() * static_cast<size_t>(bps));
    for (size_t i = 0; i < w.d.size(); ++i) {
        const double s = static_cast<double>(w.d[i]) * 2147483648.0;   // exact
        const int64_t v32 = s >= 2147483647.0 ? 2147483647 : s <= -2147483648.0 ? -2147483648LL : std::llrint(s);
        const int64_t v = v32 >> (32 - bits);
        for (int b = 0; b < bps; ++b) pcm[i * static_cast<size_t>(bps) + static_cast<size_t>(b)] = static_cast<char>((v >> (8 * b)) & 0xFF);
    }
    std::ofstream f(path, std::ios::binary);
    const uint32_t data = static_cast<uint32_t>(pcm.size());
    auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<char*>(&v), 4); };
    auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<char*>(&v), 2); };
    f.write("RIFF", 4); w32(36 + data); f.write("WAVEfmt ", 8); w32(16); w16(1); w16(static_cast<uint16_t>(w.ch));
    w32(static_cast<uint32_t>(w.fs)); w32(static_cast<uint32_t>(w.fs * w.ch * bps)); w16(static_cast<uint16_t>(w.ch * bps));
    w16(static_cast<uint16_t>(bits));
    f.write("data", 4); w32(data); f.write(pcm.data(), static_cast<std::streamsize>(data));
}

// Split an interleaved WAV into two channels (mono is duplicated).
inline void deinterleave(const Wav& w, std::vector<double>& l, std::vector<double>& r) {
    size_t n = w.d.size() / static_cast<size_t>(w.ch);
    l.resize(n); r.resize(n);
    for (size_t i = 0; i < n; ++i) { l[i] = w.d[i * w.ch]; r[i] = w.d[i * w.ch + (w.ch > 1 ? 1 : 0)]; }
}

}  // namespace osl
