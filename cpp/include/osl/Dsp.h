// osl::Dsp - small real-time-safe building blocks. No allocation outside prepare().
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// RealtimeSanitizer (#12): with clang >= 20 and -fsanitize=realtime, every function marked
// OSL_NONBLOCKING aborts the program if it allocates, locks or makes a blocking system call,
// directly or in anything it calls. Elsewhere the mark is empty.
#if defined(__clang__) && defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::nonblocking)
#define OSL_NONBLOCKING [[clang::nonblocking]]
#endif
#endif
#ifndef OSL_NONBLOCKING
#define OSL_NONBLOCKING
#endif

namespace osl {

constexpr double kPi = 3.14159265358979323846;

inline double dbToGain(double db) {
    return std::pow(10.0, db / 20.0);
}

inline double gainToDb(double gain) {
    return 20 * std::log10(gain);
}

// How far a level is above the threshold, in dB; 0 below it.
inline double dbAbove(double level, double thresholdDb) {
    return std::max(0.0, 20.0 * std::log10(std::max(level, 1e-12)) - thresholdDb);
}

// Per-sample coefficient of a one-pole smoother with this time constant; 0 ms means no smoothing.
inline double msCoef(double ms, double fs) {
    return ms > 0 ? std::exp(-1.0 / (ms * 1e-3 * fs)) : 0.0;
}

// One step of a one-pole smoother from `current` towards `target`.
inline double glide(double current, double target, double coef) {
    return target + (current - target) * coef;
}

// Peak follower: jumps up at once, falls with `coef`.
inline double decayingPeak(double current, double input, double coef) {
    return input > current ? input : glide(current, input, coef);
}

// How a parameter follows the Character knob (0..1) between its end values.
enum class Curve { Linear, Geometric };

inline double characterMap(double lo, double hi, Curve curve, double character) {
    return curve == Curve::Geometric ? lo * std::pow(hi / lo, character) : lo + (hi - lo) * character;
}

// The same with its own value at 50 %, so each half of the knob has its own range.
inline double characterMap(double lo, double mid, double hi, Curve curve, double character) {
    return character < 0.5 ? characterMap(lo, mid, curve, 2 * character)
                           : characterMap(mid, hi, curve, 2 * character - 1);
}

// std::vector indexed by a signed integer. Sample positions, ring indexes and channels are int or int64_t
// throughout, so containers take them directly, without a cast at every use. Indexes are never negative.
template <class T>
struct IndexedVector {
    std::vector<T> items;

    IndexedVector() = default;
    explicit IndexedVector(int64_t size, T value = T{}) : items(static_cast<size_t>(size), value) {}

    template <class Index>
    T& operator[](Index i) {
        return items[static_cast<size_t>(i)];
    }
    template <class Index>
    const T& operator[](Index i) const {
        return items[static_cast<size_t>(i)];
    }
    int64_t size() const { return static_cast<int64_t>(items.size()); }
    void assign(int64_t size, T value) { items.assign(static_cast<size_t>(size), value); }
    void resize(int64_t size) { items.resize(static_cast<size_t>(size)); }
    T* data() { return items.data(); }
    const T* data() const { return items.data(); }
    auto begin() { return items.begin(); }
    auto end() { return items.end(); }
    auto begin() const { return items.begin(); }
    auto end() const { return items.end(); }
};

// Largest (or smallest) of the last `window` samples; the window may change with every sample, up to the
// prepared maximum. A deque of candidates: a sample leaves it when a newer one is at least as extreme.
template <bool IsMax>
class SlidingExtreme {
public:
    void prepare(int maxWindow) {
        capacity_ = maxWindow + 2;
        index_.assign(capacity_, 0);
        value_.assign(capacity_, 0.0);
        reset();
    }
    void reset() { head_ = tail_ = now_ = 0; }
    double push(double x, int64_t window) {
        while (tail_ > head_ && replaces(x, value_[(tail_ - 1) % capacity_]))
            --tail_;
        index_[tail_ % capacity_] = now_;
        value_[tail_ % capacity_] = x;
        ++tail_;
        const int64_t oldestExpired = now_ - std::max<int64_t>(window, 1);
        while (index_[head_ % capacity_] <= oldestExpired)
            ++head_;
        ++now_;
        return value_[head_ % capacity_];
    }

private:
    static bool replaces(double newer, double older) { return IsMax ? older <= newer : older >= newer; }

    IndexedVector<int64_t> index_;
    IndexedVector<double> value_;
    int64_t head_ = 0, tail_ = 0;  // candidates are [head, tail), positions modulo the capacity
    int64_t now_ = 0;              // samples pushed, so the state carries across blocks
    int64_t capacity_ = 2;
};
using SlidingMax = SlidingExtreme<true>;
using SlidingMin = SlidingExtreme<false>;

// TDF-II biquad (matches scipy sosfilt), double precision.
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void reset() { z1 = z2 = 0; }
    double process(double x) {
        double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    // RBJ cookbook designs (the bilinear transform, pre-warped at fc).
    static Biquad highpass(double fc, double fs, double q) {
        const double w0 = 2 * kPi * fc / fs, cosW = std::cos(w0);
        Biquad b = withPoles(w0, q);
        const double a0 = 1 + std::sin(w0) / (2 * q);
        b.b0 = b.b2 = (1 + cosW) / 2 / a0;
        b.b1 = -(1 + cosW) / a0;
        return b;
    }
    static Biquad lowpass(double fc, double fs, double q) {
        const double w0 = 2 * kPi * fc / fs, cosW = std::cos(w0);
        Biquad b = withPoles(w0, q);
        const double a0 = 1 + std::sin(w0) / (2 * q);
        b.b0 = b.b2 = (1 - cosW) / 2 / a0;
        b.b1 = (1 - cosW) / a0;
        return b;
    }

private:
    static Biquad withPoles(double w0, double q) {
        const double alpha = std::sin(w0) / (2 * q), a0 = 1 + alpha;
        Biquad b;
        b.a1 = -2 * std::cos(w0) / a0;
        b.a2 = (1 - alpha) / a0;
        return b;
    }
};

// 4th-order Butterworth low-pass as two biquads.
struct Butterworth4LowPass {
    Biquad sections[2];

    void design(double fc, double fs) {  // coefficients only: the filter state is kept
        const double q[2] = {1.0 / (2 * std::cos(kPi / 8)), 1.0 / (2 * std::cos(3 * kPi / 8))};
        for (int k = 0; k < 2; ++k) {
            Biquad designed = Biquad::lowpass(fc, fs, q[k]);
            designed.z1 = sections[k].z1;
            designed.z2 = sections[k].z2;
            sections[k] = designed;
        }
    }
    void reset() {
        for (auto& section : sections)
            section.reset();
    }
    double process(double x) { return sections[1].process(sections[0].process(x)); }
};

// Modified Bessel function I0 (power series; converges fast for the beta values used here).
inline double besselI0(double x) {
    double sum = 1.0, term = 1.0, q = x * x / 4.0;
    for (int k = 1; k < 500; ++k) {
        term *= q / (static_cast<double>(k) * k);
        sum += term;
        if (term < sum * 1e-17)
            break;
    }
    return sum;
}

// scipy.signal.firwin(taps, cutoff, window=('kaiser', beta)) for a low-pass, cutoff relative to
// Nyquist, scaled to unit DC gain.
inline std::vector<double> firwinKaiser(int taps, double cutoff, double beta) {
    const double centre = 0.5 * (taps - 1);
    std::vector<double> fir;
    double sum = 0;
    for (int i = 0; i < taps; ++i) {
        const double fromCentre = i - centre;
        const double x = cutoff * fromCentre;
        const double sinc = fromCentre == 0 ? 1.0 : std::sin(kPi * x) / (kPi * x);
        const double t = fromCentre / centre;  // -1..1 across the window
        const double window = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - t * t))) / besselI0(beta);
        fir.push_back(cutoff * sinc * window);
        sum += fir.back();
    }
    for (auto& tap : fir)
        tap /= sum;
    return fir;
}

// The anti-alias FIR scipy.signal.resample_poly designs by default for the given rates:
// firwin(20*r + 1, 1/r, window=('kaiser', 5.0)) * up, r = max(up, down). Centre tap = 10*r.
inline std::vector<double> resamplePolyFir(int up, int down) {
    const int r = std::max(up, down);
    auto h = firwinKaiser(20 * r + 1, 1.0 / r, 5.0);
    for (auto& v : h)
        v *= up;
    return h;
}

// Fixed-length delay line (stereo, double).
class DelayLine {
public:
    void prepare(int delay) {
        length_ = delay + 1;
        for (auto& ring : ring_)
            ring.assign(length_, 0.0);
        pos_ = 0;
    }
    void reset() {
        for (auto& ring : ring_)
            std::fill(ring.begin(), ring.end(), 0.0);
        pos_ = 0;
    }
    void process(double& left, double& right) {
        ring_[0][pos_] = left;
        ring_[1][pos_] = right;
        pos_ = (pos_ + 1) % length_;  // the oldest sample; with no delay, the one just written
        left = ring_[0][pos_];
        right = ring_[1][pos_];
    }

private:
    IndexedVector<double> ring_[2];
    int length_ = 1, pos_ = 0;
};

}  // namespace osl
