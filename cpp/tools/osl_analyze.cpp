// osl_analyze: the analysis metrics (osl::analysis::measure). Prints "metric value" lines.
//   osl_analyze in_gained.wav out.wav --gr gr.wav --tpgr tpgr.wav [--latency N] [--cpu S]
//              [--onsets i,j,...|none] [--probe name:f:ref ...]
//   osl_analyze --check fixtures/analysis [--tol 1e-6]
//   osl_analyze --dump fixtures/analysis          (prints "case metric value": tools/regen_fixtures.py analysis)
// gr.wav: stage-1 GR per channel (dB), tpgr.wav: TP-stage GR (dB, mono), aligned with out.wav.
// --check measures every case in DIR/expected.json and compares with the values stored there (first
// written by the retired Python analysis, which these metrics were ported from): the analysis metrics
// checked on their own, without the limiter engine (#8). Exit 1 on any mismatch.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

#include "osl/Analysis.h"
#include "osl/Json.h"
#include "osl/Wav.h"

using namespace osl::analysis;

static Stereo load(const char* p) {
    Stereo s;
    osl::deinterleave(osl::readAudio(p), s.l, s.r);
    return s;
}

static int check(const std::string& dir, double tol, bool dump = false) {
    const osl::Json man = osl::Json::load(dir + "/expected.json");
    const double fs = man["fs"].num, scale = man["gr_scale"].num;
    int fails = 0, checked = 0;
    for (auto& [name, c] : man["cases"].obj) {
        const std::string caseDir = dir + "/" + name + "/";  // (a lambda can't capture a structured binding in C++17)
        auto path = [&caseDir](const char* f) {
            return caseDir + f;
        };
        Stereo x = load(path("x.flac").c_str()), y = load(path("y.flac").c_str());
        Stereo g = load(path("gr.flac").c_str()), t = load(path("tpgr.flac").c_str());
        Traces tr;
        tr.grL = g.l;
        tr.grR = g.r;
        tr.tpGr = t.l;
        for (auto* v : {&tr.grL, &tr.grR, &tr.tpGr})
            for (double& s : *v)
                s *= scale;
        const osl::Json& a = c["args"];
        tr.latency = static_cast<int>(a["latency"].num);
        tr.cpuSeconds = 1.0;
        std::vector<int64_t> ons;
        if (a.has("onsets"))
            for (auto& o : a["onsets"].arr)
                ons.push_back(static_cast<int64_t>(o.num));
        std::vector<Probe> probes;
        if (a.has("probes"))
            for (auto& [pn, pv] : a["probes"].obj)
                probes.push_back({pn, pv.arr[0].num, pv.arr[1].num});
        auto m = measure(x, y, tr, fs, a.has("onsets") ? &ons : nullptr, probes);
        if (dump) {
            for (auto& [k, v] : m)
                std::printf("%s %s %.17g\n", name.c_str(), k.c_str(), v);
            continue;
        }
        for (auto& [k, e] : c["expected"].obj) {
            auto it = m.find(k);
            ++checked;
            if (it == m.end()) {
                std::printf("FAIL %s: %s missing\n", name.c_str(), k.c_str());
                ++fails;
                continue;
            }
            const double v = it->second;
            const bool ok =
                e.type == osl::Json::Null ? std::isnan(v) : std::abs(v - e.num) <= tol * std::max(1.0, std::abs(e.num));
            if (!ok) {
                std::printf("FAIL %s: %s = %.12g, expected %s\n", name.c_str(), k.c_str(), v,
                            e.type == osl::Json::Null ? "NaN" : e.str.c_str());
                ++fails;
            }
        }
    }
    if (dump)
        return 0;
    std::printf("%s: %d of %d metric values differ from the stored results (tol %g)\n", fails ? "FAILED" : "ok", fails,
                checked, tol);
    return fails ? 1 : 0;
}

int main(int argc, char** argv) {
    if (argc >= 3 && !std::strcmp(argv[1], "--check")) {
        try {
            double tol = 1e-6;
            if (argc >= 5 && !std::strcmp(argv[3], "--tol"))
                tol = std::stod(argv[4]);
            return check(argv[2], tol);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "error: %s\n", e.what());
            return 2;
        }
    }
    if (argc >= 3 && !std::strcmp(argv[1], "--dump")) {
        try {
            return check(argv[2], 0, true);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "error: %s\n", e.what());
            return 2;
        }
    }
    if (argc < 3) {
        std::fprintf(stderr, "usage: osl_analyze in.wav out.wav --gr gr.wav --tpgr tpgr.wav [...]\n");
        return 1;
    }
    try {
        Stereo x = load(argv[1]), y = load(argv[2]);
        const double fs = osl::readAudio(argv[2]).fs;
        Traces tr;
        std::vector<Probe> probes;
        std::vector<int64_t> ons;
        bool haveOns = false;
        tr.tpGr.assign(y.size(), 0.0);
        tr.grL.assign(y.size(), 0.0);
        tr.grR.assign(y.size(), 0.0);
        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc)
                    throw std::runtime_error("missing value for " + a);
                return argv[++i];
            };
            if (a == "--gr") {
                Stereo g = load(next().c_str());
                tr.grL = g.l;
                tr.grR = g.r;
            } else if (a == "--tpgr") {
                Stereo g = load(next().c_str());
                tr.tpGr = g.l;
            } else if (a == "--latency")
                tr.latency = std::stoi(next());
            else if (a == "--cpu")
                tr.cpuSeconds = std::stod(next());
            else if (a == "--onsets") {
                haveOns = true;
                std::string v = next();
                if (v == "none")
                    continue;
                std::stringstream ss(v);
                std::string tok;
                while (std::getline(ss, tok, ','))
                    if (!tok.empty())
                        ons.push_back(std::stoll(tok));
            } else if (a == "--probe") {
                std::string v = next();
                auto c1 = v.find(':'), c2 = v.rfind(':');
                probes.push_back(
                    {v.substr(0, c1), std::stod(v.substr(c1 + 1, c2 - c1 - 1)), std::stod(v.substr(c2 + 1))});
            } else
                throw std::runtime_error("unknown option " + a);
        }
        auto m = measure(x, y, tr, fs, haveOns ? &ons : nullptr, probes);
        for (auto& [k, v] : m)
            std::printf("%s %.17g\n", k.c_str(), v);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
    return 0;
}
