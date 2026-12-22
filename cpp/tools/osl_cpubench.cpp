// osl_cpubench: CPU cost of every component, with a regression check (#12).
//
//   osl_cpubench [--audio fixtures/corpus/mix_edm.wav] [--preset presets/recommended.json] [--reps 7]
//                [--write cpu.json] [--check fixtures/expected/cpu.json] [--tolerance 1.5] [--slack 0.02]
//                [--min-rt 10]
//
// Renders one file through the plugin's default chain (the preset) at +12 dB of Input in 512-sample
// blocks, then once per component with that component swapped into its slot (as `bench ofat` does).
// The engine is built with OSL_PROFILE_SLOTS, so Limiter::process times each slot; best of --reps.
// Reports, per component, the time its slot takes as a share of the default chain's total time.
// The share is what is stored and checked: it varies far less between machines than absolute speed.
//
// --check fails (exit 1) when a component's share exceeds stored x --tolerance + --slack, or when the
// default chain runs slower than --min-rt x realtime. Getting faster never fails.
// Regenerate the stored file after an intended change: osl_cpubench --write fixtures/expected/cpu.json
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>

#include "osl/Offline.h"

using namespace osl;

namespace {

const char* const kSlotNames[] = {"input", "detector", "linker", "window", "release", "smoother", "tp"};
constexpr int kN = Limiter::kSlotTimes;

struct Timing {
    double total;
    double slot[kN];
};  // seconds, best of reps (each slot separately)

Timing timeChain(const Config& cfg, const Wav& in, int reps) {
    const size_t ch = static_cast<size_t>(in.ch), n = in.d.size() / ch;
    std::vector<float> L0(n), R0(n);
    for (size_t i = 0; i < n; ++i) {
        L0[i] = in.d[i * ch];
        R0[i] = in.d[i * ch + (ch > 1 ? 1 : 0)];
    }
    Timing best{1e30, {}};
    for (double& v : best.slot)
        v = 1e30;
    const int block = 512;
    for (int r = 0; r < reps; ++r) {
        std::vector<float> L = L0, R = R0;
        Limiter lim;
        lim.prepare(in.fs, block, cfg);
        lim.resetSlotNs();
        auto t0 = std::chrono::steady_clock::now();
        for (size_t s = 0; s < n; s += block) {
            int m = static_cast<int>(std::min<size_t>(block, n - s));
            lim.process(&L[s], &R[s], m);
        }
        best.total = std::min(best.total, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        for (int k = 0; k < kN; ++k)
            best.slot[k] = std::min(best.slot[k], lim.slotNs()[k] * 1e-9);
    }
    return best;
}

int slotIndex(const std::string& slot) {
    for (int k = 0; k < kN; ++k)
        if (slot == kSlotNames[k])
            return k;
    return -1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string audio = "fixtures/corpus/mix_edm.wav", preset = "presets/recommended.json", write, check;
    int reps = 7;
    double tol = 1.5, minRt = 10, slack = 0.02;
    for (int i = 1; i < argc; ++i) {
        auto next = [&]() -> std::string {
            if (i + 1 >= argc)
                throw std::runtime_error(std::string("missing value for ") + argv[i]);
            return argv[++i];
        };
        try {
            if (!std::strcmp(argv[i], "--audio"))
                audio = next();
            else if (!std::strcmp(argv[i], "--preset"))
                preset = next();
            else if (!std::strcmp(argv[i], "--reps"))
                reps = std::stoi(next());
            else if (!std::strcmp(argv[i], "--write"))
                write = next();
            else if (!std::strcmp(argv[i], "--check"))
                check = next();
            else if (!std::strcmp(argv[i], "--tolerance"))
                tol = std::stod(next());
            else if (!std::strcmp(argv[i], "--min-rt"))
                minRt = std::stod(next());
            else if (!std::strcmp(argv[i], "--slack"))
                slack = std::stod(next());
            else {
                std::cerr << "unknown argument " << argv[i] << "\n";
                return 2;
            }
        } catch (const std::exception& e) {
            std::cerr << e.what() << "\n";
            return 2;
        }
    }
    try {
        Wav in = readAudio(audio.c_str());
        const double secs = static_cast<double>(in.d.size() / static_cast<size_t>(in.ch)) / in.fs;
        Config base;
        offline::mergeJson(base, Json::load(preset));
        base.inputGainDb = 12;

        // Each component is timed in its slot of the default chain (the default's own components in
        // the default chain itself). share = its slot time / the default chain's total time.
        const Timing def = timeChain(base, in, reps);
        std::map<std::string, double> share;
        std::vector<std::string> order;
        std::printf(
            "Default chain: x%.0f realtime\n\n| slot | component | share of the default chain | ns per sample |\n"
            "|---|---|---|---|\n",
            secs / def.total);
        const double perSample = 1e9 / (secs * in.fs);
        std::printf("| input | gain | %.1f %% | %.1f |\n", 100 * def.slot[0] / def.total, def.slot[0] * perSample);
        share["input"] = def.slot[0] / def.total;
        order.push_back("input");
        for (auto& c : offline::registry()) {
            Config v = base;
            SlotConfig* s = v.slot(c.slot);
            const bool isDefault = s->type == c.name;
            Timing t = def;
            if (!isDefault) {
                s->type = c.name;
                s->v.clear();
                t = timeChain(v, in, reps);
            }
            const int k = slotIndex(c.slot);
            const std::string label = std::string(c.slot) + "=" + c.name;
            share[label] = t.slot[k] / def.total;
            order.push_back(label);
            std::printf("| %s | %s%s | %.1f %% | %.1f |\n", c.slot, c.name, isDefault ? " (default)" : "",
                        100 * share[label], t.slot[k] * perSample);
        }
        const double tDefault = def.total;
        if (!write.empty()) {
            std::ofstream f(write);
            f << "{\n \"_doc\": \"osl_cpubench: time each component takes in its slot of the plugin default chain, as "
                 "a "
                 "share of that chain's total time (mix_edm, +12 dB, 512-sample blocks). Regenerate with "
                 "osl_cpubench --write.\",\n";
            f << " \"default_realtime\": " << static_cast<int>(secs / tDefault) << ",\n \"share\": {\n";
            size_t k = 0;
            for (auto& label : order) {
                char buf[64];
                std::snprintf(buf, sizeof buf, "%.4f", share[label]);
                f << "  \"" << label << "\": " << buf << (++k < order.size() ? ",\n" : "\n");
            }
            f << " }\n}\n";
            std::printf("\nwrote %s\n", write.c_str());
        }

        if (!check.empty()) {
            Json exp = Json::load(check);
            int fails = 0;
            const double rt = secs / tDefault;
            if (rt < minRt) {
                std::printf("FAIL default chain runs at x%.1f realtime, below the floor x%.0f\n", rt, minRt);
                ++fails;
            }
            for (auto& [label, r] : exp["share"].obj) {
                auto it = share.find(label);
                if (it == share.end()) {
                    std::printf("note: %s is no longer a component\n", label.c_str());
                    continue;
                }
                const double lim = r.num * tol + slack;
                if (it->second > lim) {
                    std::printf("FAIL %s takes %.1f %% of the default chain's time; stored %.1f %%, limit %.1f %%\n",
                                label.c_str(), 100 * it->second, 100 * r.num, 100 * lim);
                    ++fails;
                }
            }
            std::printf("\n%s: %d check(s) failed (limit: stored share x %.2f + %.0f %% of the chain)\n",
                        fails ? "FAILED" : "ok", fails, tol, 100 * slack);
            return fails ? 1 : 0;
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 2;
    }
    return 0;
}
