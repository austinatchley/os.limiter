// osl::Limiter - the chain:
//   input gain -> detector -> linker -> window -> release -> smoother -> gain -> true-peak stage
// Each slot holds a std::variant of its components (Stages.h) and is dispatched once per block, so being
// able to swap them costs nothing per sample.
#pragma once
#ifdef OSL_PROFILE_SLOTS
#include <chrono>
#endif

#include "Stages.h"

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

class Limiter {
public:
    // May allocate; call off the audio thread. Throws on a block size below 1, an unknown component type
    // or a parameter the chosen component does not have.
    void prepare(double fs, int maxBlock, const Config& config) {
        if (maxBlock < 1)
            throw std::runtime_error("block size must be at least 1, got " + std::to_string(maxBlock));
        config_ = config;
        config_.character = std::clamp(config.character, 0.0, 1.0);
        sampleRate_ = fs;
        prepareSlot("detector", detector_, config_.detector, maxBlock);
        prepareSlot("linker", linker_, config_.linker, maxBlock);
        prepareSlot("window", window_, config_.window, maxBlock);
        prepareSlot("release", release_, config_.release, maxBlock);
        prepareSlot("smoother", smoother_, config_.smoother, maxBlock);
        prepareSlot("tp", tpStage_, config_.tp, maxBlock);
        block_.prepare(maxBlock);
        inputGain_ = inputGainTarget_ = dbToGain(config.inputGainDb);
        inputGainCoef_ = std::exp(-1.0 / (0.020 * fs));  // 20 ms glide
        resetMeters();
    }

    // Stereo, in place; frames <= maxBlock.
    void process(float* left, float* right, int frames) noexcept OSL_NONBLOCKING {
        block_.frames = frames;
        block_.thresholdDb = config_.ceilingDb - config_.headroomDb;
        startTiming();
        applyInputGain(left, right);
        endTiming(0);
        const auto run = [this](auto& component) {
            component.process(block_);
        };
        std::visit(run, detector_);
        endTiming(1);
        std::visit(run, linker_);
        endTiming(2);
        std::visit(run, window_);
        endTiming(3);
        std::visit(run, release_);
        endTiming(4);
        std::visit(run, smoother_);
        endTiming(5);
        applyReduction(left, right);
        endTiming(6);
    }

    // ---- live parameter changes: real-time safe (no allocation, no state reset) ----
    void setInputGainDb(double db) noexcept OSL_NONBLOCKING {
        config_.inputGainDb = db;
        inputGainTarget_ = dbToGain(db);
    }
    void setCeilingDb(double db) noexcept OSL_NONBLOCKING { config_.ceilingDb = db; }  // from the next block
    void setCharacter(double character) noexcept OSL_NONBLOCKING {
        config_.character = std::clamp(character, 0.0, 1.0);
        configureSlots();
    }
    // Change one numeric slot parameter, e.g. ("linker", "min", 0.3). To stay allocation-free it only changes
    // parameters that were set in the Config given to prepare(); others are left alone.
    void setSlotParam(const char* slot, const char* name, double value) noexcept OSL_NONBLOCKING {
        auto& params = config_.slot(slot)->params;
        const auto it = params.find(name);
        if (it != params.end())
            it->second = value;
        configureSlots();
    }

    const Config& config() const { return config_; }

    // Samples between input and output. The stage-1 gain reduction is detectorLatency() behind the input.
    int latency() const { return detectorLatency() + slotLatency(tpStage_); }
    int detectorLatency() const { return slotLatency(detector_); }

    // ---- readouts ----
    // Largest gain reduction (dB) since the last resetMeters(): stage 1 and TP stage.
    double maxGr() const { return maxReductionDb_; }
    double maxTpGr() const { return maxTpReductionDb_; }
    void resetMeters() { maxReductionDb_ = maxTpReductionDb_ = 0; }
    // At the last sample; 0 if the slot does not produce it.
    double lastLinkAmount() const { return last(block_.linkAmount); }
    double lastWindowMs() const { return last(block_.windowMs); }
    // Gain reduction (dB) of the last processed block, per sample.
    const double* grTrace(int ch) const { return block_.reductionDb[ch].data(); }
    const double* tpGrTrace() const { return block_.tpReductionDb.data(); }

#ifdef OSL_PROFILE_SLOTS  // osl_cpubench only: time spent in each part of process()
    // input gain, detector, linker, window, release, smoother, gain + TP stage
    static constexpr int kSlotTimes = 7;
    const double* slotNs() const { return slotNs_; }
#endif

private:
    template <class Slot>
    void prepareSlot(const std::string& slot, Slot& stage, const SlotConfig& config, int maxBlock) {
        selectComponent(stage, config.type);
        std::set<std::string> known;
        SlotConfig recording = config;
        recording.namesRead = &known;
        std::visit([&](auto& component) { component.prepare(sampleRate_, maxBlock, config_.character, recording); },
                   stage);
        for (const auto& param : config.params)
            if (known.count(param.first) == 0)
                throw std::runtime_error("unknown parameter " + slot + "." + param.first + " (" + slot +
                                         ".type=" + config.type + ")");
    }

    void configureSlots() {
        const auto configure = [this](auto& stage, const SlotConfig& config) {
            std::visit([&](auto& component) { component.configure(sampleRate_, config_.character, config); }, stage);
        };
        configure(detector_, config_.detector);
        configure(linker_, config_.linker);
        configure(window_, config_.window);
        configure(release_, config_.release);
        configure(smoother_, config_.smoother);
        configure(tpStage_, config_.tp);
    }

    void applyInputGain(const float* left, const float* right) {
        // A NaN or inf from upstream would poison every recursive state for good (silence or NaN until the
        // next reset). Treat it as silence instead; finite input is untouched.
        const auto finite = [](float x) {
            return static_cast<double>(std::isfinite(x) ? x : 0.0f);
        };
        for (int i = 0; i < block_.frames; ++i) {
            if (inputGain_ != inputGainTarget_) {
                inputGain_ = glide(inputGain_, inputGainTarget_, inputGainCoef_);
                if (std::abs(inputGain_ - inputGainTarget_) < 1e-9)
                    inputGain_ = inputGainTarget_;
            }
            block_.audio[0][i] = finite(left[i]) * inputGain_;
            block_.audio[1][i] = finite(right[i]) * inputGain_;
        }
    }

    void applyReduction(float* leftOut, float* rightOut) {
        std::visit(
            [&](auto& tpStage) {
                for (int i = 0; i < block_.frames; ++i) {
                    const double leftDb = block_.reductionDb[0][i], rightDb = block_.reductionDb[1][i];
                    double left = block_.audio[0][i] * dbToGain(-leftDb);
                    double right = block_.audio[1][i] * dbToGain(-rightDb);
                    const double tpDb = tpStage.process(left, right, config_.ceilingDb);
                    block_.tpReductionDb[i] = tpDb;
                    maxReductionDb_ = std::max({maxReductionDb_, leftDb, rightDb});
                    maxTpReductionDb_ = std::max(maxTpReductionDb_, tpDb);
                    leftOut[i] = static_cast<float>(left);
                    rightOut[i] = static_cast<float>(right);
                }
            },
            tpStage_);
    }

    template <class Slot>
    static int slotLatency(const Slot& stage) {
        return std::visit([](const auto& component) { return component.latency(); }, stage);
    }
    double last(const Samples& samples) const { return block_.frames ? samples[block_.frames - 1] : 0.0; }

#ifdef OSL_PROFILE_SLOTS
    void startTiming() { lapStart_ = std::chrono::steady_clock::now(); }
    void endTiming(int part) {
        const auto now = std::chrono::steady_clock::now();
        slotNs_[part] += std::chrono::duration<double, std::nano>(now - lapStart_).count();
        lapStart_ = now;
    }
    std::chrono::steady_clock::time_point lapStart_;
    double slotNs_[kSlotTimes] = {};
#else
    void startTiming() {}
    void endTiming(int) {}
#endif

    Config config_;
    double sampleRate_ = 48000;
    double inputGain_ = 1, inputGainTarget_ = 1, inputGainCoef_ = 0;
    Block block_;
    Detector detector_;
    Linker linker_;
    Window window_;
    Release release_;
    Smoother smoother_;
    TruePeakStage tpStage_;
    double maxReductionDb_ = 0, maxTpReductionDb_ = 0;
};

}  // namespace osl
