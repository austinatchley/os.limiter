// osl_analyze: C++ port of oslimiter.analysis.measure. Prints "metric value" lines.
//   osl_analyze in_gained.wav out.wav --gr gr.wav --tpgr tpgr.wav [--latency N] [--cpu S]
//              [--onsets i,j,...|none] [--probe name:f:ref ...]
// gr.wav: stage-1 GR per channel (dB), tpgr.wav: TP-stage GR (dB, mono), aligned with out.wav.
#include <cstdio>
#include <cstring>
#include <sstream>

#include "osl/Analysis.h"
#include "osl/Wav.h"

using namespace osl::analysis;

static Stereo load(const char* p) { Stereo s; osl::deinterleave(osl::readAudio(p), s.l, s.r); return s; }

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: osl_analyze in.wav out.wav --gr gr.wav --tpgr tpgr.wav [...]\n"); return 1; }
    try {
        Stereo x = load(argv[1]), y = load(argv[2]);
        const double fs = osl::readAudio(argv[2]).fs;
        Traces tr; std::vector<Probe> probes; std::vector<int64_t> ons; bool haveOns = false;
        tr.tpGr.assign(y.size(), 0.0); tr.grL.assign(y.size(), 0.0); tr.grR.assign(y.size(), 0.0);
        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            auto next = [&]() -> std::string { if (i + 1 >= argc) throw std::runtime_error("missing value for " + a); return argv[++i]; };
            if (a == "--gr") { Stereo g = load(next().c_str()); tr.grL = g.l; tr.grR = g.r; }
            else if (a == "--tpgr") { Stereo g = load(next().c_str()); tr.tpGr = g.l; }
            else if (a == "--latency") tr.latency = std::stoi(next());
            else if (a == "--cpu") tr.cpuSeconds = std::stod(next());
            else if (a == "--onsets") {
                haveOns = true; std::string v = next(); if (v == "none") continue;
                std::stringstream ss(v); std::string tok;
                while (std::getline(ss, tok, ',')) if (!tok.empty()) ons.push_back(std::stoll(tok));
            } else if (a == "--probe") {
                std::string v = next(); auto c1 = v.find(':'), c2 = v.rfind(':');
                probes.push_back({v.substr(0, c1), std::stod(v.substr(c1 + 1, c2 - c1 - 1)), std::stod(v.substr(c2 + 1))});
            } else throw std::runtime_error("unknown option " + a);
        }
        auto m = measure(x, y, tr, fs, haveOns ? &ons : nullptr, probes);
        for (auto& [k, v] : m) std::printf("%s %.17g\n", k.c_str(), v);
    } catch (const std::exception& e) { std::fprintf(stderr, "error: %s\n", e.what()); return 2; }
    return 0;
}
