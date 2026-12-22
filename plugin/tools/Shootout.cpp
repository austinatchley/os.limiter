// osl_shootout: first ported from the retired Python shootout. Loudness-matched shootout between limiter plugins
// (ours, Pro-L 2, Ozone, any VST3/AU), hosted in-process.
//
//   osl_shootout shootout.json [--corpus '~/mixes/*.wav' ...] [--target -9] [--out shootout_out]
//               [--subtype PCM_24|PCM_16|FLOAT] [--only name ...] [--fixtures fixtures/corpus]
//
// Every contender is driven, per file, to the same integrated loudness by bisecting its own gain
// parameter, rendered through the real plugin binary, then measured black-box from input and output.
// Renders land in the layout listening/blind_test.html reads; every render also goes to
// prints/<mix>__<contender>.wav. Without --corpus the synthetic mixes come from the corpus fixtures.
// The config format is shootouts/*.json;
// "host" is ignored, since plugins load in this process. Real files must be WAV.
#include <cstdio>
#include <iostream>

#include "HostCommon.h"
#include "osl/Offline.h"

using namespace osl;
using namespace osl::offline;
using osl::analysis::Stereo;
namespace fsys = std::filesystem;

// ------------------------------------------------------------------------------ config
struct Contender {
    std::string name, plugin, drive, driveFmt = "{:.2f}";
    double driveScale = 1, driveOffset = 0;
    std::vector<std::pair<std::string, std::string>> params;
};

static void setKv(std::vector<std::pair<std::string, std::string>>& kv, const std::string& k, const std::string& v) {
    for (auto& [kk, vv] : kv)
        if (kk == k) {
            vv = v;
            return;
        }
    kv.push_back({k, v});
}

// shootout.expand: one contender per combination of "sweep" values (last key varies fastest).
static std::vector<Contender> expand(const Json& contenders) {
    std::vector<Contender> out;
    for (auto& [name, c] : contenders.obj) {
        Contender base;
        base.name = name;
        base.plugin = c["plugin"].str;
        base.drive = c["drive"].str;
        if (c.has("drive_fmt"))
            base.driveFmt = c["drive_fmt"].str;
        if (c.has("drive_scale"))
            base.driveScale = c["drive_scale"].asNumber();
        if (c.has("drive_offset"))
            base.driveOffset = c["drive_offset"].asNumber();
        if (c.has("params"))
            for (auto& [k, v] : c["params"].obj)
                setKv(base.params, k, v.text());
        if (!c.has("sweep") || c["sweep"].obj.empty()) {
            out.push_back(base);
            continue;
        }
        const auto& sw = c["sweep"].obj;
        std::vector<size_t> ix(sw.size(), 0);
        while (true) {
            Contender cc = base;
            std::string label;
            for (size_t s = 0; s < sw.size(); ++s) {
                const Json& v = sw[s].second.arr[ix[s]];
                const std::string t = v.text();
                const bool keep = v.type == Json::Number || t.rfind('#', 0) == 0 || t.rfind('@', 0) == 0;
                setKv(cc.params, sw[s].first, keep ? t : "#" + t);
                label += (s ? "," : "") + sw[s].first + "=" + t;
            }
            cc.name = name + "[" + label + "]";
            out.push_back(cc);
            size_t s = sw.size();
            bool done = false;
            while (true) {
                if (s == 0) {
                    done = true;
                    break;
                }
                --s;
                if (++ix[s] < sw[s].second.arr.size())
                    break;
                ix[s] = 0;
            }
            if (done)
                break;
        }
    }
    return out;
}

static std::string safeDir(const std::string& n) {
    std::string o;
    for (unsigned char ch : n)
        o += (std::isalnum(ch) || std::strchr("-_.=,", ch)) ? static_cast<char>(ch) : '_';
    return o;
}

// Python str.format for one float field: "{}", "{:.2f}", "#{:+.2f} dB", "{:g}" ...
static std::string pyFormat(const std::string& fmt, double v) {
    auto a = fmt.find('{'), b = fmt.find('}', a);
    if (a == std::string::npos || b == std::string::npos)
        return fmt;
    std::string spec = fmt.substr(a + 1, b - a - 1), out;
    if (spec.empty())
        out = pyNum(v);
    else {
        if (spec[0] != ':')
            throw std::runtime_error("unsupported drive_fmt " + fmt);
        spec = spec.substr(1);
        char type = 'g';
        if (!spec.empty() && std::isalpha(static_cast<unsigned char>(spec.back()))) {
            type = spec.back();
            spec.pop_back();
        }
        if (type != 'f' && type != 'g' && type != 'e' && type != 'F' && type != 'G' && type != 'E')
            throw std::runtime_error("unsupported drive_fmt " + fmt);
        char buf[64];
        std::snprintf(buf, sizeof buf, ("%" + spec + type).c_str(), v);
        out = buf;
    }
    return fmt.substr(0, a) + out + fmt.substr(b + 1);
}

// ------------------------------------------------------------------------------ rendering
static juce::AudioBuffer<float> toBuffer(const Stereo& x) {
    juce::AudioBuffer<float> b(2, static_cast<int>(x.size()));
    for (int c = 0; c < 2; ++c)
        for (size_t i = 0; i < x.size(); ++i)
            b.setSample(c, static_cast<int>(i), static_cast<float>(x.ch(c)[i]));
    return b;
}
static Stereo fromBuffer(const juce::AudioBuffer<float>& b) {
    Stereo s;
    s.l.resize(static_cast<size_t>(b.getNumSamples()));
    s.r.resize(s.l.size());
    for (int i = 0; i < b.getNumSamples(); ++i) {
        s.l[(size_t)i] = b.getSample(0, i);
        s.r[(size_t)i] = b.getSample(1, i);
    }
    return s;
}

// A fresh instance per render, as the Python tool gets from one osl_host_render process per render.
static Stereo renderPlugin(oslhost::Host& host, const Stereo& x,
                           const std::vector<std::pair<std::string, std::string>>& params) {
    juce::String err;
    auto plug = host.create(kFs, 512, err);
    if (!plug)
        throw std::runtime_error(("load failed: " + err).toStdString());
    oslhost::configure(*plug, kFs, 512);
    for (auto& [k, v] : params)
        if (!oslhost::setParam(*plug, k, v))
            throw std::runtime_error("unknown param " + k);
    juce::AudioBuffer<float> in = toBuffer(x), out;
    oslhost::render(*plug, in, out, kFs, 512);
    return fromBuffer(out);
}

// Cross-correlation sum over both channels for lags -maxLag..maxLag (scipy.signal.correlate
// "full", read around zero lag): c[lag] = sum_t y[t + lag] x[t].
static std::vector<double> xcorr(const Stereo& y, const Stereo& x, int64_t maxLag) {
    size_t N = 1;
    while (N < y.size() + x.size())
        N <<= 1;
    std::vector<cplx> acc(N, cplx(0, 0));
    for (int c = 0; c < 2; ++c) {
        std::vector<cplx> Y(N, cplx(0, 0)), X(N, cplx(0, 0));
        for (size_t i = 0; i < y.size(); ++i)
            Y[i] = y.ch(c)[i];
        for (size_t i = 0; i < x.size(); ++i)
            X[i] = x.ch(c)[i];
        fftRadix2(Y);
        fftRadix2(X);
        for (size_t k = 0; k < N; ++k)
            acc[k] += Y[k] * std::conj(X[k]);
    }
    fftRadix2(acc, true);
    std::vector<double> r(static_cast<size_t>(2 * maxLag + 1));
    for (int64_t lag = -maxLag; lag <= maxLag; ++lag)
        r[(size_t)(lag + maxLag)] = acc[(size_t)((lag + (int64_t)N) % (int64_t)N)].real();
    return r;
}

// shootout.render_aligned: pad with silence, render, remove any latency the host missed.
static Stereo renderAligned(oslhost::Host& host, const Stereo& x,
                            const std::vector<std::pair<std::string, std::string>>& params, double padS = 0.25) {
    const int64_t pad = static_cast<int64_t>(padS * kFs), n = static_cast<int64_t>(x.size());
    Stereo xp;
    xp.l.assign((size_t)(n + 2 * pad), 0.0);
    xp.r = xp.l;
    for (int64_t i = 0; i < n; ++i) {
        xp.l[(size_t)(i + pad)] = x.l[(size_t)i];
        xp.r[(size_t)(i + pad)] = x.r[(size_t)i];
    }
    Stereo y = renderPlugin(host, xp, params);
    auto c = xcorr(y, xp, pad);
    const int64_t lag = static_cast<int64_t>(std::max_element(c.begin(), c.end()) - c.begin()) - pad;
    const int64_t s = std::abs(lag) < pad ? pad + lag : pad;
    Stereo o;
    o.l.assign(y.l.begin() + s, y.l.begin() + s + n);
    o.r.assign(y.r.begin() + s, y.r.begin() + s + n);
    return o;
}

struct Match {
    double drive;
    Stereo y;
    double lufs;
};

// shootout.match: bisect the drive so the output hits `target` LUFS-I.
static Match match(oslhost::Host& host, const Contender& c, const Stereo& x, double target, double lo = -6.0,
                   double hi = 24.0, double tol = 0.05, int iters = 9) {
    Match best{};
    for (int it = 0; it < iters; ++it) {
        const double mid = 0.5 * (lo + hi);
        auto p = c.params;
        setKv(p, c.drive, pyFormat(c.driveFmt, c.driveOffset + mid * c.driveScale));
        Stereo y = renderAligned(host, x, p);
        const double L = analysis::lufsI(y, kFs);
        best = {mid, std::move(y), L};
        if (std::abs(L - target) < tol)
            break;
        if (L < target)
            lo = mid;
        else
            hi = mid;
    }
    return best;
}

// ------------------------------------------------------------------------------ metrics
// shootout.gr_estimate: per-channel GR (dB) from 1 ms RMS ratios (centred box, scipy "same").
static std::array<std::vector<double>, 2> grEstimate(const Stereo& x, const Stereo& y, double fs, double ms = 1.0) {
    const int64_t n = std::max<int64_t>(1, static_cast<int64_t>(ms * 1e-3 * fs)), N = static_cast<int64_t>(x.size());
    const int64_t lo = n / 2, hi = (n - 1) / 2;  // window [i - n/2, i + (n-1)/2]
    std::array<std::vector<double>, 2> gr;
    for (int c = 0; c < 2; ++c) {
        auto boxRms = [&](const std::vector<double>& v) {
            std::vector<double> cs(static_cast<size_t>(N + 1), 0.0);
            for (int64_t i = 0; i < N; ++i)
                cs[(size_t)(i + 1)] = cs[(size_t)i] + v[(size_t)i] * v[(size_t)i];
            std::vector<double> r(static_cast<size_t>(N));
            for (int64_t i = 0; i < N; ++i) {
                const int64_t a = std::max<int64_t>(0, i - lo), b = std::min<int64_t>(N, i + hi + 1);
                r[(size_t)i] = std::sqrt(std::max(0.0, cs[(size_t)b] - cs[(size_t)a]) / static_cast<double>(n)) + 1e-9;
            }
            return r;
        };
        auto rx = boxRms(x.ch(c)), ry = boxRms(y.ch(c));
        gr[(size_t)c].resize(static_cast<size_t>(N));
        for (int64_t i = 0; i < N; ++i) {
            double g = std::clamp(analysis::db(rx[(size_t)i]) - analysis::db(ry[(size_t)i]), 0.0, 40.0);
            gr[(size_t)c][(size_t)i] = rx[(size_t)i] < 1e-4 ? 0.0 : g;
        }
    }
    return gr;
}

struct Row {
    std::vector<std::pair<std::string, double>> m;
    std::string contender, signal;
    bool matched;
};

static std::vector<std::pair<std::string, double>> metrics(const Stereo& x, const Stereo& y, double fs, double drive,
                                                           const Item& it) {
    const double g = std::pow(10.0, drive / 20);
    Stereo xg = x;
    for (auto& v : xg.l)
        v *= g;
    for (auto& v : xg.r)
        v *= g;
    auto gr = grEstimate(xg, y, fs);
    std::vector<double> mx(gr[0].size());
    double wander = 0;
    size_t act = 0;
    for (size_t i = 0; i < mx.size(); ++i) {
        mx[i] = std::max(gr[0][i], gr[1][i]);
        if (mx[i] > 0.05) {
            wander += std::abs(gr[0][i] - gr[1][i]);
            ++act;
        }
    }
    const double lufs = analysis::lufsI(y, fs), tp4 = analysis::truePeakDb(y);
    auto ons = it.hasOnsets ? it.onsets : analysis::onsets(xg, fs);
    std::vector<std::pair<std::string, double>> m = {
        {"drive_db", drive},
        {"lufs_out", lufs},
        {"tp4", tp4},
        {"tp16", analysis::truePeakRefDb(y)},
        {"plr", tp4 - lufs},
        {"punch", analysis::punch(xg, y, fs, ons)},
        {"image_wander_est", act ? wander / static_cast<double>(act) : 0.0}};
    auto gm = analysis::gainModulation(mx, fs);
    m.push_back({"gmod_lf_est", gm.at("gmod_lf")});
    m.push_back({"gmod_hf_est", gm.at("gmod_hf")});
    return m;
}

static void write(const std::string& path, const Stereo& s, const std::string& subtype = "FLOAT") {
    const int bits = subtype == "FLOAT" ? 32 : subtype == "PCM_24" ? 24 : subtype == "PCM_16" ? 16 : 0;
    if (!bits)
        throw std::runtime_error("unsupported --subtype " + subtype + " (FLOAT, PCM_24, PCM_16)");
    Wav w;
    w.fs = static_cast<int>(kFs);
    w.ch = 2;
    w.d.resize(2 * s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        w.d[2 * i] = static_cast<float>(s.l[i]);
        w.d[2 * i + 1] = static_cast<float>(s.r[i]);
    }
    if (bits == 32)
        writeWav(path.c_str(), w);
    else
        writeWavPcm(path.c_str(), w, bits);
}

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI init;
    try {
        if (argc < 2) {
            std::fprintf(stderr,
                         "usage: osl_shootout config.json [--corpus globs...] [--target -9] [--out dir] [--subtype "
                         "PCM_24] [--only names...] [--fixtures dir]\n");
            return 1;
        }
        std::string config = argv[1], out = "shootout_out", subtype = "PCM_24", fixtures = "fixtures/corpus";
        double target = -9.0;
        std::vector<std::string> corpus, only;
        std::vector<std::string>* list = nullptr;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc)
                    throw std::runtime_error("missing value for " + a);
                return argv[++i];
            };
            if (a == "--corpus")
                list = &corpus;
            else if (a == "--only")
                list = &only;
            else if (a == "--target") {
                target = std::stod(next());
                list = nullptr;
            } else if (a == "--out") {
                out = next();
                list = nullptr;
            } else if (a == "--subtype") {
                subtype = next();
                list = nullptr;
            } else if (a == "--fixtures") {
                fixtures = next();
                list = nullptr;
            } else if (a.rfind("--", 0) == 0)
                throw std::runtime_error("unknown option " + a);
            else if (list)
                list->push_back(a);
            else
                throw std::runtime_error("unexpected argument " + a);
        }
        Json cfg = Json::load(config);
        auto contenders = expand(cfg["contenders"]);
        if (!only.empty())
            contenders.erase(std::remove_if(contenders.begin(), contenders.end(),
                                            [&](const Contender& c) {
                                                for (auto& o : only)
                                                    if (c.name.find(o) != std::string::npos)
                                                        return false;
                                                return true;
                                            }),
                             contenders.end());
        std::map<std::string, std::unique_ptr<oslhost::Host>> hosts;
        for (auto& c : contenders) {
            if (hosts.count(c.plugin))
                continue;
            auto h = std::make_unique<oslhost::Host>();
            if (auto e = h->find(c.plugin); e.isNotEmpty())
                throw std::runtime_error(e.toStdString());
            hosts[c.plugin] = std::move(h);
        }

        std::vector<Item> items;
        if (!corpus.empty())
            items = loadFiles(corpus, "real");
        else
            for (auto& it : loadFixtures(fixtures))
                if (it.name.rfind("mix_", 0) == 0)
                    items.push_back(it);
        normalise(items);

        const std::string refDir = out + "/renders/_reference", inDir = out + "/inputs", prDir = out + "/prints";
        fsys::create_directories(refDir);
        fsys::create_directories(inDir);
        fsys::create_directories(prDir);
        std::vector<Row> rows;
        for (auto& it : items) {
            write(inDir + "/" + it.name + ".wav", it.x);
            const double g =
                std::pow(10.0, (target - analysis::lufsI(it.x, kFs)) / 20);  // unlimited, matched reference
            Stereo ref = it.x;
            for (auto& v : ref.l)
                v *= g;
            for (auto& v : ref.r)
                v *= g;
            write(refDir + "/" + it.name + ".wav", ref);
            for (auto& c : contenders) {
                Match mt = match(*hosts[c.plugin], c, it.x, target);
                const std::string d = out + "/renders/" + safeDir(c.name);
                fsys::create_directories(d);
                write(d + "/" + it.name + ".wav", mt.y);
                write(prDir + "/" + it.name + "__" + safeDir(c.name) + ".wav", mt.y, subtype);
                Row r{metrics(it.x, mt.y, kFs, mt.drive, it), c.name, it.name, std::abs(mt.lufs - target) < 0.25};
                if (!r.matched)
                    std::printf(
                        "  WARNING %s on %s: reached %.2f LUFS, not %s (drive range exhausted). "
                        "Not a fair loudness match: compare it separately.\n",
                        c.name.c_str(), it.name.c_str(), mt.lufs, pyNum(target).c_str());
                double tp4 = r.m[2].second, tp16 = r.m[3].second;
                std::printf("  %-24s %-14s drive %+6.2f dB  LUFS %6.2f  TP %+.2f/%+.2f\n", it.name.c_str(),
                            c.name.c_str(), mt.drive, mt.lufs, tp4, tp16);
                std::fflush(stdout);
                rows.push_back(std::move(r));
            }
        }

        // shootout.csv: metric columns, contender, signal, matched
        {
            std::ofstream f(out + "/shootout.csv");
            if (!rows.empty()) {
                for (auto& [k, v] : rows[0].m)
                    f << k << ",";
                f << "contender,signal,matched\n";
                auto q = [](const std::string& s) {
                    return s.find_first_of(",\"") != std::string::npos ? "\"" + s + "\"" : s;
                };
                for (auto& r : rows) {
                    for (auto& [k, v] : r.m)
                        f << pyNum(v) << ",";
                    f << q(r.contender) << "," << q(r.signal) << "," << (r.matched ? "True" : "False") << "\n";
                }
            }
        }
        // per-contender means (groupby sorts), then tp16_worst and matched_pct
        std::vector<std::string> names;
        for (auto& r : rows)
            if (std::find(names.begin(), names.end(), r.contender) == names.end())
                names.push_back(r.contender);
        std::sort(names.begin(), names.end());
        std::vector<std::string> cols;
        if (!rows.empty())
            for (auto& [k, v] : rows[0].m)
                cols.push_back(k);
        cols.push_back("matched");
        cols.push_back("tp16_worst");
        cols.push_back("matched_pct");
        std::vector<std::pair<std::string, std::vector<double>>> agg;
        for (auto& nm : names) {
            std::vector<double> sum(cols.size(), 0.0);
            double worst = -INFINITY;
            int cnt = 0;
            for (auto& r : rows) {
                if (r.contender != nm)
                    continue;
                ++cnt;
                for (size_t j = 0; j < r.m.size(); ++j)
                    sum[j] += r.m[j].second;
                sum[r.m.size()] += r.matched ? 1.0 : 0.0;
                worst = std::max(worst, r.m[3].second);
            }
            for (size_t j = 0; j + 2 < cols.size(); ++j)
                sum[j] /= cnt;
            sum[cols.size() - 2] = worst;
            sum[cols.size() - 1] = 100 * sum[cols.size() - 3];
            agg.push_back({nm, sum});
        }
        const std::string table = pipeTable("contender", cols, agg);
        std::cout << table << "\n";
        std::ofstream md(out + "/shootout.md");
        md << "Matched to " << pyNum(target) << " LUFS-I. *_est metrics are black-box estimates from input/output.\n\n"
           << table;
        std::printf("\nrenders: %s/renders\nlisten:  listening/listen.py \"%s\"\n", out.c_str(), out.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
    return 0;
}
