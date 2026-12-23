// scipy.signal.resample_poly(x, up, down) with its default Kaiser filter and the same alignment.
#pragma once
#include <numeric>

#include "Stereo.h"

namespace osl {

inline Signal resamplePoly(const Signal& input, int up, int down) {
    const int divisor = std::gcd(up, down);
    up /= divisor;
    down /= divisor;
    if (up == down)
        return input;

    // output[i] = sum over k of padded[(i + skip) * down - up * k] * input[k], where padded is the FIR
    // behind `padding` zeros, which line its centre up with an output sample.
    const std::vector<double> fir = resamplePolyFir(up, down);
    const int64_t taps = static_cast<int64_t>(fir.size());
    const int64_t halfLength = 10 * std::max(up, down);
    const int64_t padding = down - halfLength % down;
    const int64_t skip = (halfLength + padding) / down;

    Signal output((input.size() * up + down - 1) / down);
    for (int64_t i = 0; i < output.size(); ++i) {
        const int64_t newestTap = (i + skip) * down - padding;  // the tap that meets input[0]
        if (newestTap < 0)
            continue;
        const int64_t first = std::max<int64_t>(0, (newestTap - (taps - 1) + up - 1) / up);
        const int64_t last = std::min(input.size() - 1, newestTap / up);
        for (int64_t k = first; k <= last; ++k)
            output[i] += fir[static_cast<size_t>(newestTap - up * k)] * input[k];
    }
    return output;
}

inline Stereo resamplePoly(const Stereo& input, int up, int down) {
    Stereo output;
    output.left = resamplePoly(input.left, up, down);
    output.right = resamplePoly(input.right, up, down);
    return output;
}

}  // namespace osl
