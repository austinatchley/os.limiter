// Output trim and Gain Match, applied after the limiter. Pure level: the limiter never sees it, and
// the gain is never above 1, so it cannot push a limited signal back over the ceiling.
#pragma once
#include <algorithm>
#include <cmath>

class OutputStage {
public:
    void prepare(double fs) {
        k_ = std::exp(-1.0 / (0.020 * fs));
        snap_ = true;
    }  // same 20 ms glide as the input gain

    // Gain Match undoes the Input gain (boost only: undoing a cut would raise the output).
    void setTargets(double outputDb, double inputDb, bool match) {
        out_.target = std::pow(10.0, std::min(0.0, outputDb) / 20.0);
        in_.target = std::pow(10.0, inputDb / 20.0);
        match_.target = match ? 1.0 : 0.0;
        if (snap_) {
            out_.snap();
            in_.snap();
            match_.snap();
            snap_ = false;
        }
    }

    // RT-safe, in place; L == R is allowed (mono). Returns the largest gain used in the block.
    // Follows the glided Input gain rather than its target, so the two cancel while Input moves.
    double process(float* L, float* R, int n) {
        if (settled()) {
            const double g = gain();
            if (g != 1.0)
                for (int i = 0; i < n; ++i)
                    apply(L, R, i, g);  // exactly 1: samples untouched
            return g;
        }
        double top = 0;
        for (int i = 0; i < n; ++i) {
            out_.step(k_);
            in_.step(k_);
            match_.step(k_);
            const double g = gain();
            apply(L, R, i, g);
            top = std::max(top, g);
        }
        return top;
    }
    double gain() const { return out_.v * (1.0 + match_.v * (1.0 / std::max(1.0, in_.v) - 1.0)); }

private:
    struct Glide {
        double v = 1, target = 1;
        void snap() { v = target; }
        void step(double k) {
            if (v != target) {
                v = target + (v - target) * k;
                if (std::abs(v - target) < 1e-9)
                    v = target;
            }
        }
    };
    bool settled() const { return out_.v == out_.target && in_.v == in_.target && match_.v == match_.target; }
    static void apply(float* L, float* R, int i, double g) {
        L[i] = static_cast<float>(L[i] * g);
        if (R != L)
            R[i] = static_cast<float>(R[i] * g);
    }
    Glide out_, in_, match_;
    double k_ = 0;
    bool snap_ = true;
};
