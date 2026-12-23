// TPDF dither: rounds the output to 16 or 24 bits so that the rounding error is a steady, very quiet noise
// instead of distortion that follows the music. The last step before export: a level change after it undoes it.
#pragma once
#include "Dsp.h"

namespace osl {

class Dither {
public:
    static constexpr int kOff = 0;

    // Restarts the noise, so that every render of a session is the same.
    void reset() {
        for (uint64_t ch = 0; ch < 2; ++ch)
            random_[ch] = 0x9E3779B97F4A7C15u * (ch + 1);
    }
    // kOff, 16 or 24
    void setBits(int bits) noexcept OSL_NONBLOCKING { bits_ = bits; }

    // In place; left == right is allowed (mono). The samples it writes are exact in a file of that many bits.
    void process(float* left, float* right, int frames) noexcept OSL_NONBLOCKING {
        if (bits_ == kOff)
            return;
        processChannel(left, frames, random_[0]);
        if (right != left)
            processChannel(right, frames, random_[1]);
    }

private:
    void processChannel(float* samples, int frames, uint64_t& random) const {
        const double steps = static_cast<double>(1 << (bits_ - 1));  // from 0 to full scale
        for (int i = 0; i < frames; ++i) {
            const double noise = uniform(random) - uniform(random);  // triangular, within one step
            const double rounded = std::floor(static_cast<double>(samples[i]) * steps + noise + 0.5);
            samples[i] = static_cast<float>(std::clamp(rounded, -steps, steps - 1) / steps);
        }
    }
    // 0 to 1, from the high bits of a 64-bit linear congruential generator (Knuth's MMIX)
    static double uniform(uint64_t& state) {
        state = state * 6364136223846793005u + 1442695040888963407u;
        return static_cast<double>(state >> 32) / 4294967296.0;
    }

    int bits_ = kOff;
    uint64_t random_[2] = {0x9E3779B97F4A7C15u, 0x3C6EF372FE94F82Au};
};

}  // namespace osl
