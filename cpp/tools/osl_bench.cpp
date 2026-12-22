// osl_bench: the component bench (first ported from the retired Python bench; same CSV and leaderboard).
//   osl_bench ofat                                    # swap one slot at a time vs baseline
//   osl_bench grid --grid grids/x.json                # full product of listed variants
//   osl_bench preset presets/a.json presets/b.json    # compare named presets
//   osl_bench list
//   common: --fixtures fixtures/corpus --corpus 'mixes/*.wav' --stems 'stems/**/*.wav'
//           --character 0.5[,1] --only a,b --over 2 --iso --render N --out bench_out --base p.json
// The synthetic corpus comes from fixtures/corpus (frozen); real files must be WAV.
#include <cstdio>
#include <iostream>
#include <set>

#include "osl/Offline.h"

using namespace osl;
using namespace osl::offline;
namespace fsys = std::filesystem;

// metric -> (direction, weight): +1 higher is better (bench.SCORING)
static const std::vector<std::tuple<std::string, int, double>> kScoring = {
    {"lufs_out", +1, 1.0},     {"drive", -1, 1.0},   {"punch", +1, 1.0},   {"gmod_lf", -1, 1.0},
    {"gmod_hf", -1, 0.5},      {"sub_h3", -1, 1.0},  {"sub_imd", -1, 0.5}, {"smpte_imd", -1, 0.5},
    {"image_wander", -1, 0.5}, {"latency", -1, 0.25}};

static std::string num(double v) {
    return pyNum(v);
}

struct Row {
    std::map<std::string, double> m;
    std::vector<std::string> order;
    std::string combo, signal, kind;
    bool tpOk = true;
};

static Render isoProcess(Config cfg, const Stereo& x, double target, double& driveOut) {
    double g = cfg.inputGainDb;
    std::vector<std::pair<double, double>> hist;
    Render r;
    double rendered = g;
    for (int it = 0; it < 4; ++it) {
        rendered = g;
        cfg.inputGainDb = g;
        r = render(cfg, x, kFs);
        double err = target - analysis::lufsI(r.out, kFs);
        hist.push_back({g, err});
        if (std::abs(err) < 0.02)
            break;
        if (hist.size() >= 2 && hist.back().second != hist[hist.size() - 2].second) {
            auto [g0, e0] = hist[hist.size() - 2];
            auto [g1, e1] = hist.back();
            g = g1 - e1 * (g1 - g0) / (e1 - e0);
        } else
            g = g + err * 1.2;
        g = std::clamp(g, -6.0, 12.0);
    }
    driveOut = rendered;  // the gain `r` was rendered with, even if not converged (as Python)
    return r;
}

static std::string dirLabel(std::string s) {
    std::string o;
    for (char c : s) {
        if (c == '|')
            o += '_';
        else if (c == ' ')
            continue;
        else if (c == ':')
            o += '-';
        else
            o += c;
    }
    return o;
}

static void writeStereo(const std::string& path, const Stereo& s) {
    Wav w;
    w.fs = static_cast<int>(kFs);
    w.ch = 2;
    w.d.resize(2 * s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        w.d[2 * i] = static_cast<float>(s.l[i]);
        w.d[2 * i + 1] = static_cast<float>(s.r[i]);
    }
    writeWav(path.c_str(), w);
}

static std::vector<Row> run(const std::vector<std::pair<std::string, Config>>& cfgs, const std::vector<Item>& items,
                            const std::string& renderDir, const std::map<std::string, double>* iso) {
    std::vector<Row> rows;
    for (auto& [label, cfg] : cfgs) {
        for (auto& it : items) {
            double drive = cfg.inputGainDb;
            Render r =
                iso && it.kind != "probe" ? isoProcess(cfg, it.x, iso->at(it.name), drive) : render(cfg, it.x, kFs);
            Row row;
            row.m = analysis::measure(r.xg, r.out, r.tr, kFs, it.hasOnsets ? &it.onsets : nullptr, it.probes);
            row.order = {"lufs_in",        "lufs_out",      "tp_out",    "tp_ref16",     "sp_out",  "gr_max",
                         "gr_mean_active", "tp_active_pct", "tp_gr_max", "image_wander", "latency", "rt_factor",
                         "lufs_delta",     "gmod_lf",       "gmod_hf",   "punch"};
            for (auto& p : it.probes)
                row.order.push_back(p.name);
            row.m["drive_db"] = drive;
            row.combo = label;
            row.signal = it.name;
            row.kind = it.kind;
            row.tpOk = row.m["tp_out"] <= cfg.ceilingDb + 0.01;
            rows.push_back(row);
            if (!renderDir.empty()) {
                std::string d = renderDir + "/" + dirLabel(label);
                fsys::create_directories(d);
                writeStereo(d + "/" + it.name + ".wav", r.out);
            }
        }
        std::printf("  done %s\n", label.c_str());
        std::fflush(stdout);
    }
    return rows;
}

static void writeCsv(const std::string& path, const std::vector<Row>& rows) {
    // pandas column union in first-appearance order: measure keys, drive_db, combo, signal, kind, tp_ok, probes
    std::vector<std::string> cols;
    std::set<std::string> seen;
    auto add = [&](const std::string& c) {
        if (seen.insert(c).second)
            cols.push_back(c);
    };
    for (auto& r : rows) {
        for (auto& k : r.order)
            if (k.rfind("sub_", 0) != 0 && k != "smpte_imd")
                add(k);
        for (auto* k : {"drive_db", "combo", "signal", "kind", "tp_ok"})
            add(k);
        for (auto& k : r.order)
            add(k);
    }
    std::ofstream f(path);
    for (size_t i = 0; i < cols.size(); ++i)
        f << (i ? "," : "") << cols[i];
    f << "\n";
    for (auto& r : rows) {
        for (size_t i = 0; i < cols.size(); ++i) {
            const auto& c = cols[i];
            f << (i ? "," : "");
            if (c == "combo")
                f << (r.combo.find(',') != std::string::npos ? "\"" + r.combo + "\"" : r.combo);
            else if (c == "signal")
                f << r.signal;
            else if (c == "kind")
                f << r.kind;
            else if (c == "tp_ok")
                f << (r.tpOk ? "True" : "False");
            else if (c == "latency")
                f << static_cast<long long>(r.m.at(c));
            else {
                auto it = r.m.find(c);
                if (it != r.m.end())
                    f << num(it->second);
            }
        }
        f << "\n";
    }
}

// ---------------------------------------------------------------------------- leaderboard
struct Agg {
    std::string combo;
    std::map<std::string, double> v;
    bool tpOk = true;
    double score = 0;
};

static double meanSkipNan(const std::vector<double>& v) {
    double s = 0;
    int n = 0;
    for (double x : v)
        if (!std::isnan(x)) {
            s += x;
            ++n;
        }
    return n ? s / n : analysis::kNaN;
}
static double maxSkipNan(const std::vector<double>& v) {
    double m = analysis::kNaN;
    for (double x : v)
        if (!std::isnan(x) && (std::isnan(m) || x > m))
            m = x;
    return m;
}
// pandas Series.rank(pct=True): average ranks of non-NaN values / their count; NaN stays NaN
static std::vector<double> rankPct(const std::vector<double>& v) {
    std::vector<size_t> idx;
    for (size_t i = 0; i < v.size(); ++i)
        if (!std::isnan(v[i]))
            idx.push_back(i);
    std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return v[a] < v[b]; });
    std::vector<double> r(v.size(), analysis::kNaN);
    for (size_t i = 0; i < idx.size();) {
        size_t j = i;
        while (j < idx.size() && v[idx[j]] == v[idx[i]])
            ++j;
        double avg = 0.5 * static_cast<double>(i + 1 + j);  // mean of ranks i+1..j
        for (size_t k = i; k < j; ++k)
            r[idx[k]] = avg / static_cast<double>(idx.size());
        i = j;
    }
    return r;
}

static std::vector<Agg> leaderboard(const std::vector<Row>& rows, std::vector<std::string>& cols) {
    std::vector<std::string> combos;  // groupby sorts keys
    for (auto& r : rows)
        if (std::find(combos.begin(), combos.end(), r.combo) == combos.end())
            combos.push_back(r.combo);
    std::sort(combos.begin(), combos.end());
    std::vector<Agg> agg;
    bool anyProbe = false;
    std::set<std::string> probeCols;
    for (auto& r : rows)
        if (r.kind == "probe") {
            anyProbe = true;
            for (auto& k : {"sub_h3", "sub_imd", "smpte_imd"})
                if (r.m.count(k))
                    probeCols.insert(k);
        }
    for (auto& c : combos) {
        Agg a;
        a.combo = c;
        std::map<std::string, std::vector<double>> mus, pr;
        bool any = false;
        for (auto& r : rows) {
            if (r.combo != c)
                continue;
            if (r.kind == "probe") {
                for (auto& [k, v] : r.m)
                    pr[k].push_back(v);
                continue;
            }
            any = true;
            for (auto& [k, v] : r.m)
                mus[k].push_back(v);
            a.tpOk = a.tpOk && r.tpOk;
        }
        if (!any)
            continue;  // pandas groups only the musical rows
        a.v["lufs_out"] = meanSkipNan(mus["lufs_out"]);
        a.v["punch"] = meanSkipNan(mus["punch"]);
        a.v["gmod_lf"] = meanSkipNan(mus["gmod_lf"]);
        a.v["gmod_hf"] = meanSkipNan(mus["gmod_hf"]);
        a.v["image_wander"] = meanSkipNan(mus["image_wander"]);
        a.v["latency"] = maxSkipNan(mus["latency"]);
        a.v["drive"] = meanSkipNan(mus["drive_db"]);
        a.v["tp_worst"] = maxSkipNan(mus["tp_out"]);
        a.v["tp16_worst"] = maxSkipNan(mus["tp_ref16"]);
        a.v["tp_active"] = meanSkipNan(mus["tp_active_pct"]);
        double rt = analysis::kNaN;
        for (double x : mus["rt_factor"])
            if (std::isnan(rt) || x < rt)
                rt = x;
        a.v["rt"] = rt;
        for (auto& p : probeCols)
            a.v[p] = pr.count(p) ? maxSkipNan(pr[p]) : analysis::kNaN;
        agg.push_back(a);
    }
    double wsum = 0;
    std::vector<double> score(agg.size(), 0.0);
    for (auto& [k, d, w] : kScoring) {
        if (agg.empty() || !agg[0].v.count(k))
            continue;
        wsum += w;
        std::vector<double> col;
        bool anyVal = false;
        for (auto& a : agg) {
            double x = a.v[k];
            col.push_back(d > 0 ? x : -x);
            anyVal |= !std::isnan(x);
        }
        if (!anyVal)
            continue;
        auto r = rankPct(col);
        for (size_t i = 0; i < agg.size(); ++i)
            score[i] += w * (std::isnan(r[i]) ? 0.5 : r[i]);
    }
    for (size_t i = 0; i < agg.size(); ++i) {
        agg[i].score = score[i] / wsum - (agg[i].tpOk ? 0.0 : 1.0);
        agg[i].v["score"] = agg[i].score;
    }
    std::stable_sort(agg.begin(), agg.end(), [](const Agg& a, const Agg& b) { return a.score > b.score; });
    cols = {"score",     "drive",        "lufs_out", "punch",      "gmod_lf",   "gmod_hf", "sub_h3", "sub_imd",
            "smpte_imd", "image_wander", "tp_worst", "tp16_worst", "tp_active", "latency", "rt"};
    if (!anyProbe || agg.empty())
        cols.erase(std::remove_if(cols.begin(), cols.end(),
                                  [&](auto& c) { return c.rfind("sub_", 0) == 0 || c == "smpte_imd"; }),
                   cols.end());
    else
        cols.erase(std::remove_if(
                       cols.begin(), cols.end(),
                       [&](auto& c) { return (c.rfind("sub_", 0) == 0 || c == "smpte_imd") && !probeCols.count(c); }),
                   cols.end());
    return agg;
}

static std::vector<Agg> pareto(const std::vector<Agg>& agg) {
    std::vector<std::pair<std::string, int>> cols;
    for (auto& c : {"lufs_out", "punch", "sub_h3", "gmod_lf"})
        if (!agg.empty() && agg[0].v.count(c))
            for (auto& [k, d, w] : kScoring)
                if (k == c)
                    cols.push_back({c, d});
    std::vector<Agg> keep;
    for (size_t i = 0; i < agg.size(); ++i) {
        bool dom = false;
        for (size_t j = 0; j < agg.size() && !dom; ++j) {
            bool allGe = true, anyGt = false;
            for (auto& [c, s] : cols) {
                double a = agg.at(j).v.at(c) * s, b = agg.at(i).v.at(c) * s;
                allGe &= a >= b;
                anyGt |= a > b;  // NaN compares false, as in numpy
            }
            dom = allGe && anyGt;
        }
        if (!dom && agg[i].tpOk)
            keep.push_back(agg[i]);
    }
    return keep;
}

static std::string mdTable(const std::vector<Agg>& agg, const std::vector<std::string>& cols) {
    std::vector<std::pair<std::string, std::vector<double>>> rows;
    for (auto& a : agg) {
        std::vector<double> v;
        for (auto& c : cols)
            v.push_back(a.v.count(c) ? a.v.at(c) : analysis::kNaN);
        rows.push_back({a.combo, v});
    }
    return pipeTable("combo", cols, rows);
}

static std::string table(const std::vector<Agg>& agg, const std::vector<std::string>& cols) {
    std::ostringstream o;
    char b[64];
    size_t w = 5;
    for (auto& a : agg)
        w = std::max(w, a.combo.size());
    o << std::string(w, ' ');
    for (auto& c : cols) {
        std::snprintf(b, sizeof b, " %*s", static_cast<int>(std::max<size_t>(c.size(), 7)), c.c_str());
        o << b;
    }
    o << "\n";
    for (auto& a : agg) {
        o << a.combo << std::string(w - a.combo.size(), ' ');
        for (auto& c : cols) {
            double v = a.v.count(c) ? a.v.at(c) : analysis::kNaN;
            std::string t = std::isnan(v)
                                ? "NaN"
                                : (std::snprintf(b, sizeof b, "%.2f", std::round(v * 100) / 100 + 0.0), std::string(b));
            std::snprintf(b, sizeof b, " %*s", static_cast<int>(std::max<size_t>(c.size(), 7)), t.c_str());
            o << b;
        }
        o << "\n";
    }
    return o.str();
}

static std::string labelValue(const Json& v) {
    return v.text();
}

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::fprintf(stderr, "usage: osl_bench ofat|grid|preset|list [presets...] [options]\n");
            return 1;
        }
        std::string mode = argv[1], grid, base, character, only, out = "bench_out", fixtures = "fixtures/corpus";
        std::vector<std::string> presets, corpus, stems;
        double over = 2.0;
        bool iso = false, noFixtures = false;
        int renderN = 0;
        std::vector<std::string>* listArg = &presets;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc)
                    throw std::runtime_error("missing value for " + a);
                return argv[++i];
            };
            if (a == "--grid")
                grid = next();
            else if (a == "--base")
                base = next();
            else if (a == "--character")
                character = next();
            else if (a == "--only")
                only = next();
            else if (a == "--over")
                over = std::stod(next());
            else if (a == "--iso")
                iso = true;
            else if (a == "--render")
                renderN = std::stoi(next());
            else if (a == "--out")
                out = next();
            else if (a == "--fixtures")
                fixtures = next();
            else if (a == "--no-fixtures")
                noFixtures = true;
            else if (a == "--corpus")
                listArg = &corpus;
            else if (a == "--stems")
                listArg = &stems;
            else if (a.rfind("--", 0) == 0)
                throw std::runtime_error("unknown option " + a);
            else
                listArg->push_back(a);
        }
        if (mode == "list") {
            std::string cur;
            for (auto& c : registry()) {
                if (c.slot != cur) {
                    cur = c.slot;
                    std::printf("[%s]\n", c.slot);
                }
                std::printf("  %-16s %s\n", c.name, c.doc);
            }
            return 0;
        }
        if (mode != "ofat" && mode != "grid" && mode != "preset")
            throw std::runtime_error("unknown mode " + mode);

        Config baseCfg;
        if (!base.empty())
            mergeJson(baseCfg, Json::load(base));
        std::vector<double> chars;
        const bool explicitCharacter = !character.empty();  // --character overrides a preset's own
        if (!explicitCharacter)
            character = "0.5";
        {
            std::stringstream ss(character);
            std::string t;
            while (std::getline(ss, t, ','))
                chars.push_back(std::stod(t));
        }
        std::vector<std::pair<std::string, Config>> cfgs;
        for (double ch : chars) {
            std::string tag = chars.size() > 1 ? " @c" + std::to_string(static_cast<int>(ch * 100)) : "";
            Config b = baseCfg;
            b.character = ch;
            std::vector<std::pair<std::string, Config>> cs;
            if (mode == "ofat") {
                cs.push_back({"BASE", b});
                for (auto* slot : kSlots)
                    for (auto& c : registry()) {
                        if (std::string(c.slot) != slot || b.slot(slot)->type == c.name)
                            continue;
                        Config v = b;
                        SlotConfig* s = v.slot(slot);
                        s->type = c.name;
                        s->v.clear();
                        cs.push_back({std::string(slot) + "=" + c.name, v});
                    }
            } else if (mode == "grid") {
                Json g = Json::load(grid);
                for (auto& entry : g.obj)
                    if (entry.first.rfind("_", 0) != 0)
                        b.slot(entry.first);  // throws on an unknown slot
                std::vector<std::pair<std::string, const Json*>> slots;
                for (auto* slot : kSlots)
                    if (g.has(slot))
                        slots.push_back({slot, &g[slot]});
                std::vector<size_t> ix(slots.size(), 0);
                while (!slots.empty()) {
                    Config v = b;
                    std::string label;
                    for (size_t s = 0; s < slots.size(); ++s) {
                        const Json& o = slots[s].second->arr[ix[s]];
                        Json over_;
                        over_.type = Json::Object;
                        if (o.type == Json::String) {
                            Json t;
                            t.type = Json::String;
                            t.str = o.str;
                            over_.obj.push_back({"type", t});
                        } else
                            over_ = o;
                        Json wrap;
                        wrap.type = Json::Object;
                        wrap.obj.push_back({slots[s].first, over_});
                        mergeJson(v, wrap);
                        if (!label.empty())
                            label += " ";
                        label += slots[s].first.substr(0, 3) + "=" + over_["type"].str;
                        if (over_.obj.size() > 1) {
                            label += "(";
                            bool first = true;
                            for (auto& [k, pv] : over_.obj)
                                if (k != "type") {
                                    label += (first ? "" : ",") + k + "=" + labelValue(pv);
                                    first = false;
                                }
                            label += ")";
                        }
                    }
                    cs.push_back({label, v});
                    size_t s = slots.size();  // odometer, last slot fastest (itertools.product)
                    while (s > 0) {
                        --s;
                        if (++ix[s] < slots[s].second->arr.size())
                            break;
                        ix[s] = 0;
                        if (s == 0) {
                            s = SIZE_MAX;
                            break;
                        }
                    }
                    if (s == SIZE_MAX)
                        break;
                }
            } else {
                for (auto& p : presets) {
                    Config v = b;
                    mergeJson(v, Json::load(p));
                    if (explicitCharacter)
                        v.character = ch;
                    cs.push_back({fsys::path(p).stem().string(), v});
                }
            }
            for (auto& [l, c] : cs)
                cfgs.push_back({l + tag, c});
        }

        fsys::create_directories(out);
        std::vector<Item> items;
        if (!noFixtures)
            items = loadFixtures(fixtures);
        for (auto& it : loadFiles(corpus, "mix"))
            items.push_back(it);
        for (auto& it : loadFiles(stems, "stem"))
            items.push_back(it);
        if (!only.empty()) {
            std::vector<std::string> keys;
            std::stringstream ss(only);
            std::string t;
            while (std::getline(ss, t, ','))
                keys.push_back(t);
            items.erase(std::remove_if(items.begin(), items.end(),
                                       [&](const Item& it) {
                                           for (auto& k : keys)
                                               if (it.name.find(k) != std::string::npos)
                                                   return false;
                                           return true;
                                       }),
                        items.end());
        }
        normalise(items, -0.6, over);
        std::printf("%zu combos x %zu signals\n", cfgs.size(), items.size());
        std::map<std::string, double> isoT;
        if (iso) {
            Config ref = cfgs[0].second;
            ref.character = 0.5;
            for (auto& it : items)
                isoT[it.name] = analysis::lufsI(render(ref, it.x, kFs).out, kFs);
            std::printf("iso-loudness targets from %s\n", cfgs[0].first.c_str());
        }
        auto rows = run(cfgs, items, "", iso ? &isoT : nullptr);
        writeCsv(out + "/results_" + mode + ".csv", rows);
        std::vector<std::string> cols;
        auto agg = leaderboard(rows, cols);
        std::cout << table(agg, cols);
        {
            std::ofstream md(out + "/leaderboard_" + mode + ".md");
            md << mdTable(agg, cols) << "\n\nPareto front (lufs_out, punch, sub_h3, gmod_lf):\n\n"
               << mdTable(pareto(agg), cols);
        }
        std::printf("\nPareto:");
        for (auto& a : pareto(agg))
            std::printf(" '%s'", a.combo.c_str());
        std::printf("\n");
        if (renderN) {
            std::string refDir = out + "/renders/_reference", inDir = out + "/inputs";
            fsys::create_directories(refDir);
            fsys::create_directories(inDir);
            for (auto& it : items)
                writeStereo(inDir + "/" + it.name + ".wav", it.x);
            for (auto& it : items) {  // unlimited input at the outputs' loudness
                double tgt = iso && it.kind != "probe" ? isoT[it.name]
                                                       : analysis::lufsI(render(cfgs[0].second, it.x, kFs).out, kFs);
                double g = std::pow(10.0, (tgt - analysis::lufsI(it.x, kFs)) / 20);
                Stereo s = it.x;
                for (auto& v : s.l)
                    v *= g;
                for (auto& v : s.r)
                    v *= g;
                writeStereo(refDir + "/" + it.name + ".wav", s);
            }
            std::vector<std::pair<std::string, Config>> top;
            for (size_t i = 0; i < agg.size() && static_cast<int>(i) < renderN; ++i)
                for (auto& c : cfgs)
                    if (c.first == agg[i].combo)
                        top.push_back(c);
            run(top, items, out + "/renders", iso ? &isoT : nullptr);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }
    return 0;
}
