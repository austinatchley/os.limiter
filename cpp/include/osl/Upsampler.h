// osl::PolyUpsampler - scipy.signal.resample_poly(x, factor, 1) with its default filter, as a stream.
#pragma once
#include "Dsp.h"

namespace osl {

// resample_poly is zero-phase: output phase p of sample n needs x[n-10 .. n+10], so the phases of sample n
// come out kLookahead samples late, from the newest kTaps inputs.
struct PolyUpsampler {
    static constexpr int kLookahead = 10;  // filter half-length / factor, for every factor
    static constexpr int kTaps = 2 * kLookahead + 1;

    int factor = 4;
    std::vector<double> fir;
    IndexedVector<double> history[2];  // ring per channel, newest at `newest`
    int newest = 0;

    void prepare(int factor_) {
        factor = std::max(1, factor_);
        fir = resamplePolyFir(factor, 1);
        for (auto& ring : history)
            ring.assign(kTaps, 0.0);
        reset();
    }
    void reset() {
        for (auto& ring : history)
            std::fill(ring.begin(), ring.end(), 0.0);
        newest = 0;
    }
    void push(double left, double right) {
        newest = (newest + kTaps - 1) % kTaps;
        history[0][newest] = left;
        history[1][newest] = right;
    }

    // The input sample the current phases belong to: the newest, delayed by kLookahead.
    double delayed(int ch) const { return history[ch][(newest + kLookahead) % kTaps]; }

    double phase(int ch, int p) const {
        const int firLength = static_cast<int>(fir.size());
        double sum = 0;
        for (int j = 0; j < kTaps; ++j) {
            const int k = factor * j + p;
            if (k >= firLength)
                break;
            sum += fir[static_cast<size_t>(k)] * history[ch][(newest + j) % kTaps];
        }
        return sum;
    }
};

}  // namespace osl
