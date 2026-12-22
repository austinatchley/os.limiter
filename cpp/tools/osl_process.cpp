// osl_process: the command-line processor (first ported from the retired Python CLI). Process a file with a preset and overrides.
//   osl_process in.wav out.wav [--preset presets/recommended.json] [--gain 2] [--ceiling -0.6]
//              [--character 0..100] [--set slot.param=value ...] [--null removed.wav] [--gr gr.wav]
//              [--bits 16|24|32]
// --null writes output - gained input (the limiter's delta); --gr writes the GR trace: L, R, TP
// (dB, negative). Output is latency-compensated and aligned with the input. Reads WAV, AIFF or FLAC.
#include <cstdio>
#include <cstring>

#include "osl/Offline.h"

using namespace osl;
using namespace osl::offline;
using osl::analysis::Stereo;

static Wav toWav(const std::vector<const std::vector<double>*>& chans, int fs) {
    Wav w;
    w.fs = fs;
    w.ch = static_cast<int>(chans.size());
    const size_t n = chans[0]->size();
    w.d.resize(n * chans.size());
    for (size_t i = 0; i < n; ++i)
        for (size_t c = 0; c < chans.size(); ++c)
            w.d[i * chans.size() + c] = static_cast<float>((*chans[c])[i]);
    return w;
}

int main(int argc, char** argv) {
    try {
        if (argc < 3) {
            std::fprintf(stderr,
                         "usage: osl_process in.wav out.wav [--preset p.json] [--gain dB] [--ceiling dB] "
                         "[--character 0..100] [--set k=v ...] [--null f.wav] [--gr f.wav] [--bits 16|24|32]\n");
            return 1;
        }
        std::string in = argv[1], out = argv[2], preset, nullPath, grPath;
        std::vector<std::string> sets;
        double gain = std::nan(""), ceiling = std::nan(""), character = std::nan("");
        int bits = 24;
        for (int i = 3; i < argc; ++i) {
            std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc)
                    throw std::runtime_error("missing value for " + a);
                return argv[++i];
            };
            if (a == "--preset")
                preset = next();
            else if (a == "--gain")
                gain = std::stod(next());
            else if (a == "--ceiling")
                ceiling = std::stod(next());
            else if (a == "--character")
                character = std::stod(next());
            else if (a == "--set")
                sets.push_back(next());
            else if (a == "--null")
                nullPath = next();
            else if (a == "--gr")
                grPath = next();
            else if (a == "--bits")
                bits = std::stoi(next());
            else
                throw std::runtime_error("unknown argument " + a);
        }
        if (bits != 16 && bits != 24 && bits != 32)
            throw std::runtime_error("--bits must be 16, 24 or 32");

        Config cfg;  // order: preset, gain/ceiling, character, --set
        if (!preset.empty())
            mergeJson(cfg, Json::load(preset));
        if (!std::isnan(gain))
            cfg.inputGainDb = gain;
        if (!std::isnan(ceiling))
            cfg.ceilingDb = ceiling;
        if (!std::isnan(character))
            cfg.character = character / 100;
        for (auto& s : sets)
            cfg.set(s);

        double fs = kFs;
        Stereo x = readStereo(in, &fs);
        Render r = render(cfg, x, fs);
        std::printf("detector:%s | linker:%s | window:%s | release:%s | smoother:%s | tp:%s\n",
                    cfg.detector.type.c_str(), cfg.linker.type.c_str(), cfg.window.type.c_str(),
                    cfg.release.type.c_str(), cfg.smoother.type.c_str(), cfg.tp.type.c_str());
        for (auto [name, z] : {std::pair<const char*, const Stereo*>{"in(gained)", &r.xg}, {"out", &r.out}})
            std::printf("%-11s LUFS-I %7.2f  SP %6.2f  TP %6.2f\n", name, analysis::lufsI(*z, fs),
                        analysis::samplePeakDb(*z), analysis::truePeakDb(*z));
        double grMax = 0;
        for (double v : r.tr.grL)
            grMax = std::max(grMax, v);
        for (double v : r.tr.grR)
            grMax = std::max(grMax, v);
        std::printf("latency %d samples (%.2f ms), GR max %.2f dB\n", r.tr.latency, 1000.0 * r.tr.latency / fs, grMax);

        const int ifs = static_cast<int>(fs);
        Wav w = toWav({&r.out.l, &r.out.r}, ifs);
        if (bits == 32)
            writeWav(out.c_str(), w);
        else
            writeWavPcm(out.c_str(), w, bits);
        if (!nullPath.empty()) {
            Stereo d = r.out;
            for (size_t i = 0; i < d.size(); ++i) {
                d.l[i] -= r.xg.l[i];
                d.r[i] -= r.xg.r[i];
            }
            writeWav(nullPath.c_str(), toWav({&d.l, &d.r}, ifs));
        }
        if (!grPath.empty()) {
            std::vector<double> l(r.tr.grL.size()), rr(l.size()), tp(l.size());
            for (size_t i = 0; i < l.size(); ++i) {
                l[i] = -r.tr.grL[i];
                rr[i] = -r.tr.grR[i];
                tp[i] = -r.tr.tpGr[i];
            }
            writeWav(grPath.c_str(), toWav({&l, &rr, &tp}, ifs));
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
    return 0;
}
