// Output trim and Gain Match, applied after the limiter. Pure level: the limiter never sees it, and
// the gain is never above 1, so it cannot push a limited signal back over the ceiling.
#pragma once
#include <algorithm>
#include <cmath>

class OutputStage {
public:
    void prepare(double fs) {
        coef_ = std::exp(-1.0 / (0.020 * fs));  // same 20 ms glide as the input gain
        firstTargets_ = true;
    }

    // Gain Match undoes the Input gain (boost only: undoing a cut would raise the output).
    void setTargets(double outputDb, double inputDb, bool match) {
        output_.target = std::pow(10.0, std::min(0.0, outputDb) / 20.0);
        input_.target = std::pow(10.0, inputDb / 20.0);
        match_.target = match ? 1.0 : 0.0;
        if (firstTargets_)
            for (auto* glide : {&output_, &input_, &match_})
                glide->value = glide->target;
        firstTargets_ = false;
    }

    // RT-safe, in place; left == right is allowed (mono). Returns the largest gain used in the block.
    // Follows the glided Input gain rather than its target, so the two cancel while Input moves.
    double process(float* left, float* right, int frames) {
        if (output_.settled() && input_.settled() && match_.settled()) {
            const double settledGain = gain();
            if (settledGain != 1.0)  // exactly 1: samples untouched
                for (int i = 0; i < frames; ++i)
                    apply(left, right, i, settledGain);
            return settledGain;
        }
        double largest = 0;
        for (int i = 0; i < frames; ++i) {
            for (auto* glide : {&output_, &input_, &match_})
                glide->step(coef_);
            apply(left, right, i, gain());
            largest = std::max(largest, gain());
        }
        return largest;
    }

    double gain() const {
        const double matchGain = 1.0 / std::max(1.0, input_.value);
        return output_.value * (1.0 + match_.value * (matchGain - 1.0));
    }

private:
    struct Glide {
        double value = 1, target = 1;
        bool settled() const { return value == target; }
        void step(double coef) {
            if (settled())
                return;
            value = target + (value - target) * coef;
            if (std::abs(value - target) < 1e-9)
                value = target;
        }
    };
    static void apply(float* left, float* right, int i, double gain) {
        left[i] = static_cast<float>(left[i] * gain);
        if (right != left)
            right[i] = static_cast<float>(right[i] * gain);
    }

    Glide output_, input_, match_;
    double coef_ = 0;
    bool firstTargets_ = true;
};
