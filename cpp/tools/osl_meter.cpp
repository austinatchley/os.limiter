// osl_meter in.wav [--trace] : prints "momentary shortterm integrated truepeak" from the C++ meters (for
// tests). --trace also prints "t momentary shortterm" every 10 ms (the meter's update step).
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>
#include "osl/Meters.h"
int main(int argc, char** argv) {
    if (argc < 2) return 1;
    const bool trace = argc > 2 && std::strcmp(argv[2], "--trace") == 0;
    std::ifstream f(argv[1], std::ios::binary); std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
    size_t o = 12, ch = 2; int fs = 48000; const float* d = nullptr; size_t n = 0;
    while (o + 8 <= b.size()) {
        uint32_t sz; std::memcpy(&sz, &b[o + 4], 4);
        if (!std::memcmp(&b[o], "fmt ", 4)) { uint16_t c; uint32_t s; std::memcpy(&c, &b[o + 10], 2); std::memcpy(&s, &b[o + 12], 4); ch = c; fs = (int)s; }
        if (!std::memcmp(&b[o], "data", 4)) { d = reinterpret_cast<const float*>(&b[o + 8]); n = sz / 4 / ch; }
        o += 8 + sz + (sz & 1);
    }
    osl::LoudnessMeter lm; lm.prepare(fs); osl::TruePeakMeter tp; tp.prepare(fs);
    const size_t step = static_cast<size_t>(std::lround(0.01 * fs));
    for (size_t i = 0; i < n; ++i) {
        double l = static_cast<double>(d[i * ch]), r = static_cast<double>(d[i * ch + (ch > 1)]);
        lm.push(l, r); tp.push(l, r);
        if (trace && (i + 1) % step == 0) std::printf("%.3f %.4f %.4f\n", static_cast<double>(i + 1) / fs, lm.momentary(), lm.shortTerm());
    }
    std::printf("%.4f %.4f %.4f %.4f\n", lm.momentary(), lm.shortTerm(), lm.integrated(), tp.heldDb());
}
