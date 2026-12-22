// osl::Dsp - small real-time-safe building blocks. No allocation outside prepare().
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace osl {

constexpr double kPi = 3.14159265358979323846;

inline double msCoef(double ms, double fs) {
    return ms > 0 ? std::exp(-1.0 / (ms * 1e-3 * fs)) : 0.0;
}
inline double macro(double lo, double hi, bool geo, double c) {
    return geo ? lo * std::pow(hi / lo, c) : lo + (hi - lo) * c;
}
// Character macro with its own value at 50 %, so each half of the knob has its own range.
inline double macro3(double lo, double mid, double hi, bool geo, double c) {
    return c < 0.5 ? macro(lo, mid, geo, 2 * c) : macro(mid, hi, geo, 2 * c - 1);
}
inline double dbOver(double a, double thrDb) {
    return std::max(0.0, 20.0 * std::log10(std::max(a, 1e-12)) - thrDb);
}

// Parameter bag for one slot: type name + explicit overrides. Looked up only in prepare().
struct SlotConfig {
    std::string type;
    std::map<std::string, double> v;
    // Set only while Limiter::prepare runs: collects the names the component asks for, so an override
    // it never reads (a typo) can be reported. Null on the audio thread.
    std::set<std::string>* namesRead = nullptr;

    double get(const std::string& k, double def) const {
        if (namesRead)
            namesRead->insert(k);
        auto it = v.find(k);
        return it == v.end() ? def : it->second;
    }
};

// std::vector indexed by a signed integer. Sample positions, ring indexes and channels are int or
// int64_t throughout the engine, so containers take them directly (keeps clang's -Wsign-conversion
// quiet without a cast at every use). Indexes are never negative.
template <class T>
struct IVec {
    std::vector<T> v;
    template <class I>
    T& operator[](I i) {
        return v[static_cast<size_t>(i)];
    }
    template <class I>
    const T& operator[](I i) const {
        return v[static_cast<size_t>(i)];
    }
    template <class I>
    void assign(I n, T x) {
        v.assign(static_cast<size_t>(n), x);
    }
    template <class I>
    void resize(I n) {
        v.resize(static_cast<size_t>(n));
    }
    T* data() { return v.data(); }
    const T* data() const { return v.data(); }
    auto begin() { return v.begin(); }
    auto end() { return v.end(); }
};

// Monotonic-deque sliding extreme over the last W samples (W may vary per sample, W <= capacity-2).
// Uses a global sample counter so state carries across blocks. Max if IsMax, else min.
template <bool IsMax>
class SlidingExtreme {
public:
    void prepare(int maxWindow) {
        cap_ = maxWindow + 2;
        idx_.assign(cap_, 0);
        val_.assign(cap_, 0.0);
        reset();
    }
    void reset() {
        head_ = tail_ = 0;
        n_ = 0;
    }
    double push(double x, int64_t W) {
        auto better = [](double a, double b) {
            return IsMax ? a <= b : a >= b;
        };  // a dominated by b
        while (tail_ > head_ && better(val_[(tail_ - 1) % cap_], x))
            --tail_;
        idx_[tail_ % cap_] = n_;
        val_[tail_ % cap_] = x;
        ++tail_;
        if (W < 1)
            W = 1;
        while (idx_[head_ % cap_] <= n_ - W)
            ++head_;
        ++n_;
        return val_[head_ % cap_];
    }

private:
    IVec<int64_t> idx_;
    IVec<double> val_;
    int64_t head_ = 0, tail_ = 0, n_ = 0, cap_ = 2;
};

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
    static Biquad highpass(double fc, double fs, double Q) {
        double w0 = 2 * kPi * fc / fs, c = std::cos(w0), al = std::sin(w0) / (2 * Q), a0 = 1 + al;
        Biquad b;
        b.b0 = (1 + c) / 2 / a0;
        b.b1 = -(1 + c) / a0;
        b.b2 = b.b0;
        b.a1 = -2 * c / a0;
        b.a2 = (1 - al) / a0;
        return b;
    }
    static Biquad lowpass(double fc, double fs, double Q) {  // RBJ = bilinear w/ prewarp at fc
        double w0 = 2 * kPi * fc / fs, c = std::cos(w0), al = std::sin(w0) / (2 * Q), a0 = 1 + al;
        Biquad b;
        b.b0 = (1 - c) / 2 / a0;
        b.b1 = (1 - c) / a0;
        b.b2 = b.b0;
        b.a1 = -2 * c / a0;
        b.a2 = (1 - al) / a0;
        return b;
    }
};

// 4th-order Butterworth LP as two biquads.
struct Butter4LP {
    Biquad s[2];
    void design(double fc, double fs) {  // coefficients only: filter state is preserved
        auto set = [](Biquad& d, const Biquad& c) {
            d.b0 = c.b0;
            d.b1 = c.b1;
            d.b2 = c.b2;
            d.a1 = c.a1;
            d.a2 = c.a2;
        };
        set(s[0], Biquad::lowpass(fc, fs, 1.0 / (2 * std::cos(kPi / 8))));
        set(s[1], Biquad::lowpass(fc, fs, 1.0 / (2 * std::cos(3 * kPi / 8))));
    }
    void reset() {
        s[0].reset();
        s[1].reset();
    }
    double process(double x) { return s[1].process(s[0].process(x)); }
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

// scipy.signal.firwin(numtaps, cutoff, window=('kaiser', beta)) for a low-pass, cutoff relative to
// Nyquist, scaled to unit DC gain.
inline std::vector<double> firwinKaiser(int numtaps, double cutoff, double beta) {
    const double alpha = 0.5 * (numtaps - 1), i0b = besselI0(beta);
    std::vector<double> h(static_cast<size_t>(numtaps));
    double sum = 0;
    for (int i = 0; i < numtaps; ++i) {
        double m = i - alpha, xs = cutoff * m;
        double sinc = m == 0 ? 1.0 : std::sin(kPi * xs) / (kPi * xs);
        double t = (i - alpha) / alpha;
        double w = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - t * t))) / i0b;
        h[static_cast<size_t>(i)] = cutoff * sinc * w;
        sum += h[static_cast<size_t>(i)];
    }
    for (auto& v : h)
        v /= sum;
    return h;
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
    void prepare(int d) {
        d_ = d;
        buf_.assign(2 * (d + 1), 0.0);
        pos_ = 0;
    }
    void reset() {
        std::fill(buf_.begin(), buf_.end(), 0.0);
        pos_ = 0;
    }
    void process(double& l, double& r) {
        if (d_ == 0)
            return;
        int n = d_ + 1, rd = (pos_ + 1) % n;
        buf_[2 * pos_] = l;
        buf_[2 * pos_ + 1] = r;
        l = buf_[2 * rd];
        r = buf_[2 * rd + 1];
        pos_ = rd;
    }

private:
    IVec<double> buf_;
    int d_ = 0, pos_ = 0;
};

}  // namespace osl
