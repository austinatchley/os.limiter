// FFT for the offline analysis. Radix-2 for powers of two, Bluestein (chirp-z via radix-2) for any other
// length, so rfft of any length matches numpy.
#pragma once
#include <complex>
#include <vector>

#include "../Dsp.h"

namespace osl {

using Complex = std::complex<double>;

inline void bitReversePermute(std::vector<Complex>& data) {
    for (size_t i = 1, j = 0; i < data.size(); ++i) {
        size_t bit = data.size() >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(data[i], data[j]);
    }
}

// In place; the length must be a power of two.
inline void fftRadix2(std::vector<Complex>& data, bool inverse = false) {
    const size_t size = data.size();
    bitReversePermute(data);
    for (size_t length = 2; length <= size; length <<= 1) {
        const size_t half = length / 2;
        const double step = 2 * kPi / static_cast<double>(length) * (inverse ? 1 : -1);
        for (size_t start = 0; start < size; start += length)
            for (size_t k = 0; k < half; ++k) {
                // computed directly, not by recurrence, to keep the error at ~1 ulp per stage
                const double angle = step * static_cast<double>(k);
                const Complex even = data[start + k];
                const Complex odd = data[start + k + half] * Complex(std::cos(angle), std::sin(angle));
                data[start + k] = even + odd;
                data[start + k + half] = even - odd;
            }
    }
    if (inverse)
        for (auto& value : data)
            value /= static_cast<double>(size);
}

// Forward DFT of any length as a convolution with a chirp.
inline std::vector<Complex> fftBluestein(const std::vector<Complex>& input) {
    const size_t size = input.size();
    size_t padded = 1;
    while (padded < 2 * size - 1)
        padded <<= 1;

    std::vector<Complex> chirp(size);
    for (size_t k = 0; k < size; ++k) {
        // exp(-i pi k^2 / size), with k^2 reduced mod 2 * size to keep the angle small and exact
        const double square = static_cast<double>((k * k) % (2 * size));
        const double angle = kPi * square / static_cast<double>(size);
        chirp[k] = Complex(std::cos(angle), -std::sin(angle));
    }
    std::vector<Complex> signal(padded), kernel(padded);
    for (size_t k = 0; k < size; ++k)
        signal[k] = input[k] * chirp[k];
    kernel[0] = std::conj(chirp[0]);
    for (size_t k = 1; k < size; ++k)
        kernel[k] = kernel[padded - k] = std::conj(chirp[k]);

    fftRadix2(signal);
    fftRadix2(kernel);
    for (size_t k = 0; k < padded; ++k)
        signal[k] *= kernel[k];
    fftRadix2(signal, true);
    std::vector<Complex> output(size);
    for (size_t k = 0; k < size; ++k)
        output[k] = signal[k] * chirp[k];
    return output;
}

inline std::vector<Complex> fft(std::vector<Complex> input) {
    const bool powerOfTwo = (input.size() & (input.size() - 1)) == 0;
    if (!powerOfTwo)
        return fftBluestein(input);
    if (!input.empty())
        fftRadix2(input);
    return input;
}

// numpy.fft.rfft: bins 0..n/2 of the DFT of a real signal.
inline std::vector<Complex> rfft(const std::vector<double>& signal) {
    std::vector<Complex> bins = fft({signal.begin(), signal.end()});
    bins.resize(signal.size() / 2 + 1);
    return bins;
}

}  // namespace osl
