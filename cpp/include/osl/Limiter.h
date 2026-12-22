// osl::Limiter - the chain. Slots hold std::variant<...> of components; std::visit happens once
// per slot per block, so swapping costs nothing per sample. Config keys mirror the Python
// presets / `--set` syntax: "character", "input_gain_db", "smoother.type", "smoother.order", ...
#pragma once
#include <functional>
#include <sstream>
#ifdef OSL_PROFILE_SLOTS
#include <chrono>
#endif

#include "Components.h"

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

using DetectorV = std::variant<PeakDetector, SlopePredictDetector, TruePeakDetector, BassAwareDetector>;
using LinkerV = std::variant<CorrelationLink, DualMonoLink, FixedLink, MidWeightedLink>;
using WindowV = std::variant<LFTrackedWindow, NoWindow, FixedWindow, NoteWindow>;
using ReleaseV = std::variant<DualRelease, OnePoleRelease, CrestRelease>;
using SmootherV = std::variant<CascadeSmoother, NoSmoother, SlewJerkSmoother, ShapedSmoother<0>, ShapedSmoother<1>>;
using TPV = std::variant<LookaheadHannTP, NoTP, HardClipTP, SoftClipOSTP>;

// The whole of `text` as a number; "12abc" and "" are errors, unlike with std::stod.
inline double parseNumber(const std::string& name, const std::string& text) {
    size_t used = 0;
    double value = 0;
    try {
        value = std::stod(text, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    if (used == 0 || used != text.size())
        throw std::runtime_error(name + ": not a number: '" + text + "'");
    return value;
}

struct Config {
    double inputGainDb = 0, ceilingDb = -0.6, headroomDb = 0.3, character = 0.5;
    SlotConfig detector{"peak", {}}, linker{"correlation", {}}, window{"lf_tracked", {}}, release{"dual", {}},
        smoother{"cascade", {}}, tp{"lookahead_hann", {}};

    // "key=value" with the same keys as Python (`smoother.type=cascade`, `character=0.7`).
    void set(const std::string& kv) {
        auto eq = kv.find('=');
        if (eq == std::string::npos)
            throw std::runtime_error("expected key=value: " + kv);
        std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
        auto dot = k.find('.');
        if (dot == std::string::npos) {
            setGlobal(k, parseNumber(k, v));
            return;
        }
        SlotConfig* s = slot(k.substr(0, dot));
        std::string p = k.substr(dot + 1);
        if (p == "type") {
            if (v != s->type) {
                s->type = v;
                s->v.clear();
            }
        } else
            s->v[p] = v == "true" ? 1.0 : v == "false" ? 0.0 : parseNumber(k, v);  // JSON booleans, as in Python
    }
    // A setting of the whole chain, as opposed to one slot's parameter.
    void setGlobal(const std::string& name, double value) {
        if (name == "input_gain_db")
            inputGainDb = value;
        else if (name == "ceiling_db")
            ceilingDb = value;
        else if (name == "headroom_db")
            headroomDb = value;
        else if (name == "character")
            character = value;
        else
            throw std::runtime_error("unknown key " + name);
    }
    SlotConfig* slot(const std::string& n) {
        if (n == "detector")
            return &detector;
        if (n == "linker")
            return &linker;
        if (n == "window")
            return &window;
        if (n == "release")
            return &release;
        if (n == "smoother")
            return &smoother;
        if (n == "tp")
            return &tp;
        throw std::runtime_error("unknown slot " + n);
    }
};

template <class V>
V makeVariant(const std::string& type, const std::map<std::string, std::function<V()>>& f) {
    auto it = f.find(type);
    if (it == f.end())
        throw std::runtime_error("unknown component type " + type);
    return it->second();
}

class Limiter {
public:
    // May allocate; call off the audio thread. Throws on a block size below 1, an unknown component type
    // or a parameter the chosen component does not have.
    void prepare(double fs, int maxBlock, const Config& cfg) {
        if (maxBlock < 1)
            throw std::runtime_error("block size must be at least 1, got " + std::to_string(maxBlock));
        cfg_ = cfg;
        fs_ = fs;
        maxBlock_ = maxBlock;
        double ch = std::clamp(cfg.character, 0.0, 1.0);
        det_ = makeVariant<DetectorV>(cfg.detector.type, {{"peak",
                                                           [] {
                                                               return DetectorV{PeakDetector{}};
                                                           }},
                                                          {"slope_predict",
                                                           [] {
                                                               return DetectorV{SlopePredictDetector{}};
                                                           }},
                                                          {"true_peak",
                                                           [] {
                                                               return DetectorV{TruePeakDetector{}};
                                                           }},
                                                          {"bass_aware", [] {
                                                               return DetectorV{BassAwareDetector{}};
                                                           }}});
        lnk_ = makeVariant<LinkerV>(cfg.linker.type, {{"correlation",
                                                       [] {
                                                           return LinkerV{CorrelationLink{}};
                                                       }},
                                                      {"dual_mono",
                                                       [] {
                                                           return LinkerV{DualMonoLink{}};
                                                       }},
                                                      {"fixed",
                                                       [] {
                                                           return LinkerV{FixedLink{}};
                                                       }},
                                                      {"mid_weighted", [] {
                                                           return LinkerV{MidWeightedLink{}};
                                                       }}});
        win_ = makeVariant<WindowV>(cfg.window.type, {{"lf_tracked",
                                                       [] {
                                                           return WindowV{LFTrackedWindow{}};
                                                       }},
                                                      {"none",
                                                       [] {
                                                           return WindowV{NoWindow{}};
                                                       }},
                                                      {"fixed",
                                                       [] {
                                                           return WindowV{FixedWindow{}};
                                                       }},
                                                      {"note", [] {
                                                           return WindowV{NoteWindow{}};
                                                       }}});
        rel_ = makeVariant<ReleaseV>(cfg.release.type, {{"dual",
                                                         [] {
                                                             return ReleaseV{DualRelease{}};
                                                         }},
                                                        {"one_pole",
                                                         [] {
                                                             return ReleaseV{OnePoleRelease{}};
                                                         }},
                                                        {"crest", [] {
                                                             return ReleaseV{CrestRelease{}};
                                                         }}});
        smo_ = makeVariant<SmootherV>(cfg.smoother.type, {{"cascade",
                                                           [] {
                                                               return SmootherV{CascadeSmoother{}};
                                                           }},
                                                          {"none",
                                                           [] {
                                                               return SmootherV{NoSmoother{}};
                                                           }},
                                                          {"slew_jerk",
                                                           [] {
                                                               return SmootherV{SlewJerkSmoother{}};
                                                           }},
                                                          {"raised_cosine",
                                                           [] {
                                                               return SmootherV{ShapedSmoother<0>{}};
                                                           }},
                                                          {"smoothstep", [] {
                                                               return SmootherV{ShapedSmoother<1>{}};
                                                           }}});
        tp_ = makeVariant<TPV>(cfg.tp.type, {{"lookahead_hann",
                                              [] {
                                                  return TPV{LookaheadHannTP{}};
                                              }},
                                             {"none",
                                              [] {
                                                  return TPV{NoTP{}};
                                              }},
                                             {"hard_clip",
                                              [] {
                                                  return TPV{HardClipTP{}};
                                              }},
                                             {"softclip_os", [] {
                                                  return TPV{SoftClipOSTP{}};
                                              }}});
        auto prep = [&](const char* slot, auto& var, const SlotConfig& sc) {
            std::set<std::string> known;
            SlotConfig recording = sc;
            recording.namesRead = &known;
            std::visit([&](auto& c) { c.prepare(fs, maxBlock, ch, recording); }, var);
            for (const auto& param : sc.v)
                if (known.count(param.first) == 0)
                    throw std::runtime_error("unknown parameter " + std::string(slot) + "." + param.first + " (" +
                                             slot + ".type=" + sc.type + ")");
        };
        prep("detector", det_, cfg.detector);
        prep("linker", lnk_, cfg.linker);
        prep("window", win_, cfg.window);
        prep("release", rel_, cfg.release);
        prep("smoother", smo_, cfg.smoother);
        prep("tp", tp_, cfg.tp);
        blk_.prepare(maxBlock);
        inGain_ = inGainTarget_ = std::pow(10.0, cfg.inputGainDb / 20.0);
        gainSmooth_ = std::exp(-1.0 / (0.020 * fs));  // 20 ms input-gain glide
        maxGr_ = maxTpGr_ = 0;
    }

    // ---- live parameter changes: RT-safe (no allocation, no state reset) ----
    void setInputGainDb(double db) noexcept OSL_NONBLOCKING {
        cfg_.inputGainDb = db;
        inGainTarget_ = std::pow(10.0, db / 20.0);
    }
    void setCeilingDb(double db) noexcept OSL_NONBLOCKING { cfg_.ceilingDb = db; }  // applied per block (threshold)
    void setCharacter(double c) noexcept OSL_NONBLOCKING {
        cfg_.character = std::clamp(c, 0.0, 1.0);
        reconfigure();
    }
    // Change one numeric slot parameter, e.g. ("linker", "min", 0.3). Keys must already exist in the
    // slot's map to stay allocation-free; prime them via Config before prepare() for automation.
    void setSlotParam(const char* slot, const char* key, double v) noexcept OSL_NONBLOCKING {
        auto* sc = cfg_.slot(slot);
        auto it = sc->v.find(key);
        if (it != sc->v.end())
            it->second = v;
        reconfigure();
    }
    const Config& config() const { return cfg_; }

    int latency() const {
        int l = 0;
        std::visit([&](auto& c) { l += c.latency(); }, det_);
        std::visit([&](auto& c) { l += c.latency(); }, tp_);
        return l;
    }

    // RT-safe. n <= maxBlock. Stereo in place.
    void process(float* L, float* R, int n) noexcept OSL_NONBLOCKING {
        Block& b = blk_;
#ifdef OSL_PROFILE_SLOTS  // osl_cpubench only: time spent per slot, in kSlotTimes order
        auto t = std::chrono::steady_clock::now();
        auto lap = [&](int k) {
            auto now = std::chrono::steady_clock::now();
            slotNs_[k] += static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - t).count());
            t = now;
        };
#else
        auto lap = [](int) {
        };
#endif
        b.n = n;
        b.ceilingDb = cfg_.ceilingDb;
        b.thrDb = cfg_.ceilingDb - cfg_.headroomDb;
        for (int i = 0; i < n; ++i) {
            if (inGain_ != inGainTarget_) {
                inGain_ = inGainTarget_ + (inGain_ - inGainTarget_) * gainSmooth_;
                if (std::abs(inGain_ - inGainTarget_) < 1e-9)
                    inGain_ = inGainTarget_;
            }
            // A NaN or inf from upstream would poison every recursive state for good (silence or
            // NaN until the next reset). Treat it as silence instead; finite input is untouched.
            const float l = std::isfinite(L[i]) ? L[i] : 0.0f, r = std::isfinite(R[i]) ? R[i] : 0.0f;
            b.x[0][i] = static_cast<double>(l) * inGain_;
            b.x[1][i] = static_cast<double>(r) * inGain_;
        }
        lap(0);
        std::visit([&](auto& c) { c.process(b); }, det_);
        lap(1);
        std::visit([&](auto& c) { c.process(b); }, lnk_);
        lap(2);
        std::visit([&](auto& c) { c.process(b); }, win_);
        lap(3);
        std::visit([&](auto& c) { c.process(b); }, rel_);
        lap(4);
        std::visit([&](auto& c) { c.process(b); }, smo_);
        lap(5);
        std::visit(
            [&](auto& tp) {
                for (int i = 0; i < n; ++i) {
                    double l = b.x[0][i] * std::pow(10.0, -b.gr[0][i] / 20.0);
                    double r = b.x[1][i] * std::pow(10.0, -b.gr[1][i] / 20.0);
                    maxGr_ = std::max({maxGr_, b.gr[0][i], b.gr[1][i]});
                    b.tpGr[i] = tp.process(l, r, cfg_.ceilingDb);
                    maxTpGr_ = std::max(maxTpGr_, b.tpGr[i]);
                    L[i] = static_cast<float>(l);
                    R[i] = static_cast<float>(r);
                }
            },
            tp_);
        lap(6);
    }

#ifdef OSL_PROFILE_SLOTS
    // input gain, detector, linker, window, release, smoother, gain + TP stage
    static constexpr int kSlotTimes = 7;
    const double* slotNs() const { return slotNs_; }
    void resetSlotNs() {
        for (double& v : slotNs_)
            v = 0;
    }
#endif

    void resetMeters() { maxGr_ = maxTpGr_ = 0; }
    double maxGr() const { return maxGr_; }
    double maxTpGr() const { return maxTpGr_; }
    // last-sample internal state, for UI readouts (0 if the slot does not produce it)
    double lastLambda() const { return blk_.n ? blk_.lambda[blk_.n - 1] : 0.0; }
    // TP-stage gain reduction (dB) of the last processed block, per output sample
    const double* tpGrTrace() const { return blk_.tpGr.data(); }
    int detectorLatency() const {
        int l = 0;
        std::visit([&](auto& c) { l = c.latency(); }, det_);
        return l;
    }
    // stage-1 gain reduction (dB) of the last processed block, per channel
    const double* grTrace(int ch) const { return blk_.gr[ch & 1].data(); }
    double lastWindowMs() const { return blk_.n ? blk_.windowMs[blk_.n - 1] : 0.0; }

private:
    void reconfigure() {
        double ch = cfg_.character;
        auto conf = [&](auto& var, const SlotConfig& sc) {
            std::visit([&](auto& c) { c.configure(fs_, ch, sc); }, var);
        };
        conf(det_, cfg_.detector);
        conf(lnk_, cfg_.linker);
        conf(win_, cfg_.window);
        conf(rel_, cfg_.release);
        conf(smo_, cfg_.smoother);
        conf(tp_, cfg_.tp);
    }
    double inGainTarget_ = 1, gainSmooth_ = 0;
    Config cfg_;
    double fs_ = 48000;
    int maxBlock_ = 0;
    double inGain_ = 1, maxGr_ = 0, maxTpGr_ = 0;
    Block blk_;
#ifdef OSL_PROFILE_SLOTS
    double slotNs_[7] = {};
#endif
    DetectorV det_;
    LinkerV lnk_;
    WindowV win_;
    ReleaseV rel_;
    SmootherV smo_;
    TPV tp_;
};

}  // namespace osl
