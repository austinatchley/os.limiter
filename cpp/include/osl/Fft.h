// osl::Fft - offline FFT for analysis (not for the audio thread: allocates). Radix-2 for powers of
// two, Bluestein (chirp-z via radix-2) for any other length, so rfft of arbitrary n matches numpy.
#pragma once
#include <complex>
#include <vector>

#include "Dsp.h"

namespace osl {

using cplx = std::complex<double>;

inline void fftRadix2(std::vector<cplx>& a, bool inverse = false) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = 2 * kPi / static_cast<double>(len) * (inverse ? 1 : -1);
        for (size_t i = 0; i < n; i += len)
            for (size_t k = 0; k < len / 2; ++k) {
                // twiddle computed directly (not by recurrence) to keep error at ~1 ulp per stage
                cplx w(std::cos(ang * static_cast<double>(k)), std::sin(ang * static_cast<double>(k)));
                cplx u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
            }
    }
    if (inverse)
        for (auto& v : a)
            v /= static_cast<double>(n);
}

// Forward DFT of any length.
inline std::vector<cplx> fft(const std::vector<cplx>& x) {
    const size_t n = x.size();
    if (n == 0)
        return {};
    if ((n & (n - 1)) == 0) {
        auto a = x;
        fftRadix2(a);
        return a;
    }
    size_t m = 1;
    while (m < 2 * n - 1)
        m <<= 1;
    std::vector<cplx> w(n), a(m), b(m);
    for (size_t k = 0; k < n; ++k) {
        // exp(-i*pi*k^2/n), with k^2 reduced mod 2n to keep the angle small and exact
        double kk = static_cast<double>((k * k) % (2 * n));
        w[k] = cplx(std::cos(kPi * kk / static_cast<double>(n)), -std::sin(kPi * kk / static_cast<double>(n)));
    }
    for (size_t k = 0; k < n; ++k)
        a[k] = x[k] * w[k];
    b[0] = std::conj(w[0]);
    for (size_t k = 1; k < n; ++k)
        b[k] = b[m - k] = std::conj(w[k]);
    fftRadix2(a);
    fftRadix2(b);
    for (size_t k = 0; k < m; ++k)
        a[k] *= b[k];
    fftRadix2(a, true);
    std::vector<cplx> out(n);
    for (size_t k = 0; k < n; ++k)
        out[k] = a[k] * w[k];
    return out;
}

// numpy.fft.rfft: bins 0..n/2 of the DFT of a real signal.
inline std::vector<cplx> rfft(const std::vector<double>& x) {
    std::vector<cplx> c(x.begin(), x.end());
    auto f = fft(c);
    f.resize(x.size() / 2 + 1);
    return f;
}

}  // namespace osl
