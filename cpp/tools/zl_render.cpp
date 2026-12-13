// zl_render: offline renderer for the C++ engine (parity tests, listening renders, CPU bench).
//   zl_render in.wav out.wav [--block 512] [key=value ...]
// Output is latency-compensated (tail flushed, head trimmed) so it aligns with the input.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>

#include "zl/Limiter.h"

struct Wav { int fs = 48000, ch = 2; std::vector<float> d; };  // interleaved

static Wav readWav(const char* path) {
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

static void writeWav(const char* path, const Wav& w) {
    std::ofstream f(path, std::ios::binary);
    uint32_t data = static_cast<uint32_t>(w.d.size() * 4);
    auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<char*>(&v), 4); };
    auto w16 = [&](uint16_t v) { f.write(reinterpret_cast<char*>(&v), 2); };
    f.write("RIFF", 4); w32(36 + data); f.write("WAVEfmt ", 8); w32(16); w16(3); w16(static_cast<uint16_t>(w.ch));
    w32(static_cast<uint32_t>(w.fs)); w32(static_cast<uint32_t>(w.fs * w.ch * 4)); w16(static_cast<uint16_t>(w.ch * 4)); w16(32);
    f.write("data", 4); w32(data); f.write(reinterpret_cast<const char*>(w.d.data()), data);
}

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: zl_render in.wav out.wav [--block N] [key=value ...]\n"; return 1; }
    try {
        Wav in = readWav(argv[1]);
        zl::Config cfg; int block = 512;
        for (int i = 3; i < argc; ++i) {
            if (!std::strcmp(argv[i], "--block") && i + 1 < argc) block = std::atoi(argv[++i]);
            else cfg.set(argv[i]);
        }
        size_t n = in.d.size() / in.ch;
        std::vector<float> L(n), R(n);
        for (size_t i = 0; i < n; ++i) { L[i] = in.d[i * in.ch]; R[i] = in.d[i * in.ch + (in.ch > 1 ? 1 : 0)]; }
        zl::Limiter lim; lim.prepare(in.fs, block, cfg);
        int lat = lim.latency();
        L.resize(n + lat, 0.f); R.resize(n + lat, 0.f);    // flush tail
        auto t0 = std::chrono::steady_clock::now();
        for (size_t s = 0; s < L.size(); s += block) {
            int m = static_cast<int>(std::min<size_t>(block, L.size() - s));
            lim.process(&L[s], &R[s], m);
        }
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        Wav out; out.fs = in.fs; out.ch = 2; out.d.resize(2 * n);
        for (size_t i = 0; i < n; ++i) { out.d[2 * i] = L[i + lat]; out.d[2 * i + 1] = R[i + lat]; }
        writeWav(argv[2], out);
        std::fprintf(stderr, "latency %d samples, max GR %.2f dB, max TP-GR %.2f dB, realtime x%.0f\n",
                     lat, lim.maxGr(), lim.maxTpGr(), (n / static_cast<double>(in.fs)) / secs);
    } catch (const std::exception& e) { std::cerr << "error: " << e.what() << "\n"; return 2; }
    return 0;
}
