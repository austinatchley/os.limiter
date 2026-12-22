// osl::offline - whole-file helpers for the offline tools (osl_bench, osl_shootout): render the
// engine with traces aligned with the input, merge JSON configs (nested keys, later wins), load
// the corpus (fixtures or audio files), normalise.
// Allocates freely: never call from the audio thread.
#pragma once
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <numeric>
#include <regex>

#include "Analysis.h"
#include "Json.h"
#include "Limiter.h"
#include "Wav.h"

namespace osl::offline {

using analysis::Stereo;
using analysis::Traces;
constexpr double kFs = 48000.0;  // corpus rate

// ------------------------------------------------------------------------------ config
inline const char* const kSlots[] = {"detector", "linker", "window", "release", "smoother", "tp"};

// Component registry order (as the bench lists them), with DOC strings.
struct ComponentInfo {
    const char* slot;
    const char* name;
    const char* doc;
};
inline const std::vector<ComponentInfo>& registry() {
    static const std::vector<ComponentInfo> r = {
        {"detector", "peak", "Sample-peak |x| per channel. Zero latency."},
        {"detector", "true_peak",
         "4x polyphase true-peak in the stage-1 detector. align=True delays the audio by the interpolator latency "
         "(honest lookahead); align=False keeps zero latency but the detector is that many samples late."},
        {"detector", "slope_predict",
         "Zero-lookahead anticipation: extrapolate the dB slope of a fast peak envelope horizon_ms ahead, capped at "
         "cap_db."},
        {"detector", "bass_aware",
         "Sample peak with a bass-dependent threshold: raise_db higher on normal material, back to the chain threshold "
         "when content below lp_hz dominates."},
        {"linker", "dual_mono", "Independent channels."},
        {"linker", "fixed", "r' = (1-amount) r + amount max(rL, rR). amount=1 is classic full link."},
        {"linker", "correlation",
         "Amount follows running L/R correlation: min + (max-min) * clamp((rho-thr)/(1-thr))^slope."},
        {"linker", "mid_weighted", "Link amount follows how much of the overshoot is mid (centre) energy."},
        {"window", "none", "No hold."},
        {"window", "fixed", "Fixed hold; Character morphs 0.5 -> 15 ms."},
        {"window", "note", "Quarter-period of a note (AL-1 Timing style)."},
        {"window", "lf_tracked",
         "Wavelength-aware: hold >= mult * half-period of the dominant LF content, clamped [floor, max]."},
        {"release", "one_pole", "Single exponential release (instant attack)."},
        {"release", "dual", "max(fast, slow) envelopes: transients recover fast, dense limiting sets a slow floor."},
        {"release", "crest", "Release time follows the crest factor of the program."},
        {"smoother", "none", "No smoothing (C0)."},
        {"smoother", "cascade", "Critically damped cascade of identical one-poles (order 3 = C2)."},
        {"smoother", "slew_jerk", "Slew/jerk-limited gain control (AL-1 Mode 1 style)."},
        {"smoother", "raised_cosine", "Causal raised-cosine shaped transitions."},
        {"smoother", "smoothstep", "Causal smoothstep shaped transitions."},
        {"tp", "none", "No true-peak stage."},
        {"tp", "hard_clip", "Sample-rate hard clip at the ceiling (baseline)."},
        {"tp", "lookahead_hann",
         "Strict: causal oversampled TP detector -> sliding min over La -> Hann FIR. The detector FIR is designed for "
         "the session rate (#42); fir=0: the 48 kHz design at every rate. Latency = La-1 + the FIR's delay (12 at 48 "
         "kHz)."},
        {"tp", "softclip_os",
         "Oversampled C2 tanh soft-knee clip in the audio path, then lookahead_hann to hold the ceiling."},
    };
    return r;
}

// Merge a preset (nested JSON) into cfg. "_" keys are comments. A slot whose type changes starts from the
// new object's params only; otherwise params update in place. Unknown keys and wrong value types throw
// (a slot parameter the component does not have is reported later, by Limiter::prepare).
inline void mergeJson(Config& cfg, const Json& j) {
    auto number = [](const std::string& name, const Json& value) {
        if (value.type != Json::Number && value.type != Json::Bool)
            throw std::runtime_error(name + ": expected a number");
        return value.asNumber();
    };
    for (const auto& [key, value] : j.obj) {
        if (!key.empty() && key[0] == '_')
            continue;
        if (value.type != Json::Object) {
            cfg.setGlobal(key, number(key, value));
            continue;
        }
        SlotConfig* slot = cfg.slot(key);
        if (value.has("type")) {
            const Json& type = value["type"];
            if (type.type != Json::String)
                throw std::runtime_error(key + ".type: expected a component name");
            if (type.str != slot->type) {
                slot->type = type.str;
                slot->v.clear();
            }
        }
        for (const auto& [param, paramValue] : value.obj)
            if (param != "type")
                slot->v[param] = number(key + "." + param, paramValue);
    }
}

// ------------------------------------------------------------------------------ render
struct Render {
    Stereo xg, out;
    Traces tr;
};

// Offline equivalent of Chain.process(x, fs, return_ctx=True): output, gained input and GR
// traces all aligned with the input (latency flushed and trimmed).
inline Render render(const Config& cfg, const Stereo& x, double fs, int block = 4096) {
    Render r;
    const double g = std::pow(10.0, cfg.inputGainDb / 20.0);
    const size_t n = x.size();
    r.xg.l.resize(n);
    r.xg.r.resize(n);
    // The engine runs in float: measure the input it actually sees (float-rounded, then gained).
    for (size_t i = 0; i < n; ++i) {
        r.xg.l[i] = static_cast<double>(static_cast<float>(x.l[i])) * g;
        r.xg.r[i] = static_cast<double>(static_cast<float>(x.r[i])) * g;
    }
    Limiter lim;
    lim.prepare(fs, block, cfg);
    const int lat = lim.latency(), dl = lim.detectorLatency();
    const size_t tot = n + static_cast<size_t>(lat);
    std::vector<float> L(tot, 0.f), R(tot, 0.f);
    for (size_t i = 0; i < n; ++i) {
        L[i] = static_cast<float>(x.l[i]);
        R[i] = static_cast<float>(x.r[i]);
    }
    std::vector<double> grL(tot), grR(tot), tp(tot);
    auto t0 = std::chrono::steady_clock::now();
    for (size_t s = 0; s < tot; s += static_cast<size_t>(block)) {
        int m = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), tot - s));
        lim.process(&L[s], &R[s], m);
        const double *a = lim.grTrace(0), *b = lim.grTrace(1), *c = lim.tpGrTrace();
        std::copy(a, a + m, grL.begin() + (long)s);
        std::copy(b, b + m, grR.begin() + (long)s);
        std::copy(c, c + m, tp.begin() + (long)s);
    }
    r.tr.cpuSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    r.tr.latency = lat;
    r.out.l.resize(n);
    r.out.r.resize(n);
    r.tr.grL.resize(n);
    r.tr.grR.resize(n);
    r.tr.tpGr.resize(n);
    for (size_t i = 0; i < n; ++i) {
        r.out.l[i] = static_cast<double>(L[i + (size_t)lat]);
        r.out.r[i] = static_cast<double>(R[i + (size_t)lat]);
        r.tr.grL[i] = grL[i + (size_t)dl];
        r.tr.grR[i] = grR[i + (size_t)dl];   // stage-1 GR: detector time
        r.tr.tpGr[i] = tp[i + (size_t)lat];  // TP GR: output time
    }
    return r;
}

// ------------------------------------------------------------------------------ resample
// scipy.signal.resample_poly(x, up, down) along the time axis, default Kaiser filter, same
// alignment (used to bring non-48 kHz files to the corpus rate, as corpus.load_files does).
inline std::vector<double> resamplePoly(const std::vector<double>& x, int up, int down) {
    int g = std::gcd(up, down);
    up /= g;
    down /= g;
    if (up == 1 && down == 1)
        return x;
    const int64_t nIn = static_cast<int64_t>(x.size()), nOut = nIn * up / down + ((nIn * up) % down ? 1 : 0);
    const int maxRate = std::max(up, down), half = 10 * maxRate;
    auto h = resamplePolyFir(up, down);
    const int64_t pre = down - half % down, preRemove = (half + pre) / down, taps = static_cast<int64_t>(h.size());
    std::vector<double> y(static_cast<size_t>(nOut));
    for (int64_t i = 0; i < nOut; ++i) {
        // y[i] = sum_k hp[(i + preRemove)*down - up*k] x[k], hp = [zeros(pre), h, ...]
        const int64_t base = (i + preRemove) * down - pre;  // index into h for k = 0
        int64_t kLo = std::max<int64_t>(0, (base - (taps - 1) + up - 1) / up), kHi = std::min(nIn - 1, base / up);
        if (base < 0)
            kHi = -1;
        double s = 0;
        for (int64_t k = kLo; k <= kHi; ++k)
            s += h[(size_t)(base - up * k)] * x[(size_t)k];
        y[(size_t)i] = s;
    }
    return y;
}

// ------------------------------------------------------------------------------ corpus
struct Item {
    std::string name, kind;
    Stereo x;
    bool hasOnsets = false;
    std::vector<int64_t> onsets;
    std::vector<analysis::Probe> probes;
};

inline Stereo readStereo(const std::string& path, double* fsOut = nullptr) {
    Wav w = readAudio(path.c_str());
    Stereo s;
    deinterleave(w, s.l, s.r);
    if (fsOut)
        *fsOut = w.fs;
    return s;
}

// Fixture corpus in fixtures/corpus (frozen).
inline std::vector<Item> loadFixtures(const std::string& dir) {
    Json man = Json::load(dir + "/manifest.json");
    std::vector<Item> items;
    for (auto& [name, m] : man["items"].obj) {
        Item it;
        it.name = name;
        it.kind = m["kind"].str;
        double fs = 0;
        it.x = readStereo(dir + "/" + m["file"].str, &fs);
        if (fs != kFs)
            throw std::runtime_error(name + ": fixture rate is not 48 kHz");
        if (m.has("onsets")) {
            it.hasOnsets = true;
            for (auto& v : m["onsets"].arr)
                it.onsets.push_back(static_cast<int64_t>(v.num));
        }
        if (m.has("probes"))
            for (auto& [pn, pv] : m["probes"].obj)
                it.probes.push_back({pn, pv.arr[0].num, pv.arr[1].num});
        items.push_back(std::move(it));
    }
    return items;
}

// An environment variable, or "" (MSVC deprecates getenv under /W4: C4996).
inline std::string envVar(const char* name) {
#ifdef _MSC_VER
    char* v = nullptr;
    size_t n = 0;
    std::string out;
    if (_dupenv_s(&v, &n, name) == 0 && v)
        out = v;
    std::free(v);
    return out;
#else
    const char* v = std::getenv(name);
    return v ? v : "";
#endif
}

// Python glob.glob(pattern, recursive=True), sorted: *, ?, ** (any depth). ~ expands to $HOME.
inline std::vector<std::string> glob(std::string pat) {
    namespace fs = std::filesystem;
    if (!pat.empty() && pat[0] == '~') {
        std::string h = envVar("HOME");
        if (h.empty())
            h = envVar("USERPROFILE");
        if (!h.empty())
            pat = h + pat.substr(1);
    }
    for (auto& c : pat)
        if (c == '\\')
            c = '/';
    size_t wc = pat.find_first_of("*?[");
    if (wc == std::string::npos)
        return fs::exists(pat) ? std::vector<std::string>{pat} : std::vector<std::string>{};
    size_t slash = pat.rfind('/', wc);
    std::string root = slash == std::string::npos ? "." : pat.substr(0, slash == 0 ? 1 : slash);
    std::string rx;
    for (size_t i = 0; i < pat.size(); ++i) {
        char c = pat[i];
        if (c == '*' && i + 1 < pat.size() && pat[i + 1] == '*') {
            rx += (i + 2 < pat.size() && pat[i + 2] == '/') ? "(.*/)?" : ".*";
            i += (i + 2 < pat.size() && pat[i + 2] == '/') ? 2 : 1;
        } else if (c == '*')
            rx += "[^/]*";
        else if (c == '?')
            rx += "[^/]";
        else if (std::string(".+()^$|{}\\").find(c) != std::string::npos) {
            rx += '\\';
            rx += c;
        } else
            rx += c;
    }
    std::regex re(rx);
    std::vector<std::string> out;
    std::error_code ec;
    if (!fs::exists(root, ec))
        return out;
    for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        std::string p = it->path().generic_string();
        if (root == "." && p.rfind("./", 0) == 0 && pat.rfind("./", 0) != 0)
            p = p.substr(2);
        if (std::regex_match(p, re))
            out.push_back(p);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// corpus.load_files: WAV, FLAC and AIFF files, resampled to 48 kHz.
inline std::vector<Item> loadFiles(const std::vector<std::string>& patterns, const std::string& kind) {
    std::vector<Item> items;
    for (auto& pat : patterns)
        for (auto& path : glob(pat)) {
            if (!isAudioPath(path))
                continue;
            double fs = 0;
            Item it;
            it.kind = kind;
            it.x = readStereo(path, &fs);
            if (fs != kFs) {
                int f = static_cast<int>(fs), g = std::gcd(f, static_cast<int>(kFs));
                it.x.l = resamplePoly(it.x.l, static_cast<int>(kFs) / g, f / g);
                it.x.r = resamplePoly(it.x.r, static_cast<int>(kFs) / g, f / g);
            }
            std::string stem = std::filesystem::path(path).stem().string().substr(0, 40);
            for (auto& c : stem)
                if (c == ' ')
                    c = '_';
            it.name = kind + "_" + stem;
            items.push_back(std::move(it));
        }
    return items;
}

// corpus.normalise: 10 ms sin^2 fades, then peak to ceiling + over dB.
inline void normalise(std::vector<Item>& items, double ceilingDb = -0.6, double overDb = 2.0) {
    const double target = std::pow(10.0, (ceilingDb + overDb) / 20.0);
    const size_t f = static_cast<size_t>(0.01 * kFs);
    std::vector<double> ramp(f);
    const double step = (kPi / 2) / static_cast<double>(f - 1);
    for (size_t i = 0; i < f; ++i) {
        double a = i + 1 == f ? kPi / 2 : static_cast<double>(i) * step;
        ramp[i] = std::sin(a) * std::sin(a);
    }
    for (auto& it : items) {
        size_t n = it.x.size();
        for (int c = 0; c < 2; ++c) {
            auto& v = c ? it.x.r : it.x.l;
            for (size_t i = 0; i < f && i < n; ++i) {
                v[i] *= ramp[i];
                v[n - 1 - i] *= ramp[i];
            }
        }
        double pk = 0;
        for (int c = 0; c < 2; ++c)
            for (double v : it.x.ch(c))
                pk = std::max(pk, std::abs(v));
        double gsc = pk > 0 ? target / pk : 1.0;
        for (int c = 0; c < 2; ++c)
            for (auto& v : (c ? it.x.r : it.x.l))
                v *= gsc;
    }
}

// ------------------------------------------------------------------------------ text output
// Shortest text that round-trips, as Python's repr(float) / pandas to_csv write it.
inline std::string pyNum(double v) {
    if (std::isnan(v))
        return "";
    if (std::isinf(v))
        return v > 0 ? "inf" : "-inf";
    char buf[40];
    for (int p = 1; p <= 17; ++p) {
        std::snprintf(buf, sizeof buf, "%.*g", p, v);
        if (std::stod(buf) == v)
            break;
    }
    std::string s = buf;
    if (s.find_first_of(".en") == std::string::npos)
        s += ".0";
    return s;
}

// DataFrame.round(2).to_markdown(): tabulate "pipe" format, %g cells, numeric columns aligned on
// the decimal point, headers padded by 2. NaN shows as "nan".
inline std::string pipeTable(const std::string& indexName, const std::vector<std::string>& cols,
                             const std::vector<std::pair<std::string, std::vector<double>>>& rows) {
    const size_t nc = cols.size() + 1;
    std::vector<std::vector<std::string>> cells(nc);
    std::vector<std::string> heads{indexName};
    for (auto& c : cols)
        heads.push_back(c);
    char b[64];
    for (auto& [name, vals] : rows) {
        cells[0].push_back(name);
        for (size_t j = 0; j < cols.size(); ++j) {
            const double v = vals[j];
            if (std::isnan(v))
                cells[j + 1].push_back("nan");
            else {
                std::snprintf(b, sizeof b, "%g", std::round(v * 100) / 100 + 0.0);
                cells[j + 1].push_back(b);
            }
        }
    }
    std::vector<size_t> w(nc);
    for (size_t j = 0; j < nc; ++j) {
        if (j > 0) {
            auto after = [](const std::string& s) -> int {
                auto p = s.find('.');
                return p == std::string::npos ? -1 : static_cast<int>(s.size() - p - 1);
            };
            int mx = -1;
            for (auto& c : cells[j])
                mx = std::max(mx, after(c));
            for (auto& c : cells[j])
                c += std::string(static_cast<size_t>(mx - after(c)), ' ');
        }
        w[j] = heads[j].size() + 2;
        for (auto& c : cells[j])
            w[j] = std::max(w[j], c.size());
    }
    auto pad = [](const std::string& s, size_t n, bool left) {
        std::string f(n - s.size(), ' ');
        return left ? s + f : f + s;
    };
    std::string o = "|";
    for (size_t j = 0; j < nc; ++j)
        o += " " + pad(heads[j], w[j], j == 0) + " |";
    o += "\n|";
    for (size_t j = 0; j < nc; ++j)
        o += (j == 0 ? ":" + std::string(w[j] + 1, '-') : std::string(w[j] + 1, '-') + ":") + "|";
    for (size_t i = 0; i < rows.size(); ++i) {
        o += "\n|";
        for (size_t j = 0; j < nc; ++j)
            o += " " + pad(cells[j][i], w[j], j == 0) + " |";
    }
    return o;
}

}  // namespace osl::offline
