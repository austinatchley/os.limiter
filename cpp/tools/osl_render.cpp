// osl_render: offline renderer for the C++ engine (parity tests, listening renders, CPU bench).
//   osl_render in.wav out.wav [--block 512] [key=value ...]
// Output is latency-compensated (tail flushed, head trimmed) so it aligns with the input.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>

#include "osl/Limiter.h"
#include "osl/Wav.h"

using osl::Wav; using osl::readAudio; using osl::writeWav;

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: osl_render in.wav out.wav [--block N] [key=value ...]\n"; return 1; }
    try {
        Wav in = readAudio(argv[1]);
        osl::Config cfg; int block = 512;
        for (int i = 3; i < argc; ++i) {
            if (!std::strcmp(argv[i], "--block") && i + 1 < argc) block = static_cast<int>(osl::parseNumber("--block", argv[++i]));
            else cfg.set(argv[i]);
        }
        const size_t ch = static_cast<size_t>(in.ch), n = in.d.size() / ch;
        std::vector<float> L(n), R(n);
        for (size_t i = 0; i < n; ++i) { L[i] = in.d[i * ch]; R[i] = in.d[i * ch + (ch > 1 ? 1 : 0)]; }
        osl::Limiter lim; lim.prepare(in.fs, block, cfg);
        int lat = lim.latency();
        const size_t ulat = static_cast<size_t>(lat), ublock = static_cast<size_t>(block);
        L.resize(n + ulat, 0.f); R.resize(n + ulat, 0.f);    // flush tail
        auto t0 = std::chrono::steady_clock::now();
        for (size_t s = 0; s < L.size(); s += ublock) {
            int m = static_cast<int>(std::min<size_t>(ublock, L.size() - s));
            lim.process(&L[s], &R[s], m);
        }
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        Wav out; out.fs = in.fs; out.ch = 2; out.d.resize(2 * n);
        for (size_t i = 0; i < n; ++i) { out.d[2 * i] = L[i + ulat]; out.d[2 * i + 1] = R[i + ulat]; }
        writeWav(argv[2], out);
        std::fprintf(stderr, "latency %d samples, max GR %.2f dB, max TP-GR %.2f dB, realtime x%.0f\n",
                     lat, lim.maxGr(), lim.maxTpGr(), (static_cast<double>(n) / static_cast<double>(in.fs)) / secs);
    } catch (const std::exception& e) { std::cerr << "error: " << e.what() << "\n"; return 2; }
    return 0;
}
