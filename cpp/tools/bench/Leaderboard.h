// Ranks the combos of a bench run. Musical signals are averaged per combo; probes count with their worst value.
#pragma once
#include <functional>
#include <set>

#include "Results.h"

namespace osl::bench {

struct Criterion {
    const char* metric;
    int direction;  // +1: higher is better
    double weight;
};

constexpr Criterion kCriteria[] = {{"lufs_out", +1, 1.0}, {"drive", -1, 1.0},     {"punch", +1, 1.0},
                                   {"gmod_lf", -1, 1.0},  {"gmod_hf", -1, 0.5},   {"sub_h3", -1, 1.0},
                                   {"sub_imd", -1, 0.5},  {"smpte_imd", -1, 0.5}, {"image_wander", -1, 0.5},
                                   {"latency", -1, 0.25}};
constexpr const char* kProbeMetrics[] = {"sub_h3", "sub_imd", "smpte_imd"};

struct Standing {
    std::string combo;
    Metrics values;
    bool tpOk = true;

    bool has(const std::string& name) const { return values.count(name) != 0; }
    double value(const std::string& name) const { return has(name) ? values.at(name) : kNaN; }
};

// ---- statistics that skip NaN, as pandas does; NaN when nothing is left ----

inline std::vector<double> withoutNaN(std::vector<double> values) {
    values.erase(std::remove_if(values.begin(), values.end(), [](double x) { return std::isnan(x); }), values.end());
    return values;
}
inline double mean(const std::vector<double>& all) {
    const std::vector<double> values = withoutNaN(all);
    double sum = 0;
    for (const double value : values)
        sum += value;
    return values.empty() ? kNaN : sum / static_cast<double>(values.size());
}
inline double highest(const std::vector<double>& all) {
    const std::vector<double> values = withoutNaN(all);
    return values.empty() ? kNaN : *std::max_element(values.begin(), values.end());
}
inline double lowest(const std::vector<double>& all) {
    const std::vector<double> values = withoutNaN(all);
    return values.empty() ? kNaN : *std::min_element(values.begin(), values.end());
}

// pandas Series.rank(pct=True): the average rank among equals, over the number of values. NaN stays NaN.
inline std::vector<double> percentileRanks(const std::vector<double>& values) {
    const double count = static_cast<double>(withoutNaN(values).size());
    std::vector<double> ranks;
    for (const double value : values) {
        const auto below = std::count_if(values.begin(), values.end(), [&](double x) { return x < value; });
        const auto equal = std::count(values.begin(), values.end(), value);
        const double averageRank = 0.5 * static_cast<double>(2 * below + 1 + equal);  // of below+1 .. below+equal
        ranks.push_back(std::isnan(value) ? kNaN : averageRank / count);
    }
    return ranks;
}

// ---- standings ----

inline Standing summarise(const std::string& combo, const std::vector<const Result*>& musical,
                          const std::vector<const Result*>& probes, const std::set<std::string>& probeMetrics) {
    const auto column = [](const std::vector<const Result*>& results, const std::string& metric) {
        std::vector<double> values;
        for (const Result* result : results)
            values.push_back(result->metric(metric));
        return values;
    };
    Standing standing;
    standing.combo = combo;
    auto& values = standing.values;
    for (const char* metric : {"lufs_out", "punch", "gmod_lf", "gmod_hf", "image_wander"})
        values[metric] = mean(column(musical, metric));
    values["drive"] = mean(column(musical, "drive_db"));
    values["tp_active"] = mean(column(musical, "tp_active_pct"));
    values["latency"] = highest(column(musical, "latency"));
    values["tp_worst"] = highest(column(musical, "tp_out"));
    values["tp16_worst"] = highest(column(musical, "tp_ref16"));
    values["rt"] = lowest(column(musical, "rt_factor"));
    for (const std::string& metric : probeMetrics)
        values[metric] = highest(column(probes, metric));
    for (const Result* result : musical)
        standing.tpOk = standing.tpOk && result->tpOk;
    return standing;
}

// Score: the weighted mean of a combo's percentile rank in each criterion, less 1 if it breaks the ceiling.
inline void addScores(std::vector<Standing>& standings) {
    std::vector<double> scores(standings.size(), 0.0);
    double totalWeight = 0;
    for (const Criterion& criterion : kCriteria) {
        if (standings.empty() || !standings[0].has(criterion.metric))
            continue;
        totalWeight += criterion.weight;
        std::vector<double> values;
        for (const Standing& standing : standings)
            values.push_back(criterion.direction * standing.value(criterion.metric));
        if (withoutNaN(values).empty())
            continue;
        const std::vector<double> ranks = percentileRanks(values);
        for (size_t i = 0; i < standings.size(); ++i)
            scores[i] += criterion.weight * (std::isnan(ranks[i]) ? 0.5 : ranks[i]);
    }
    for (size_t i = 0; i < standings.size(); ++i)
        standings[i].values["score"] = scores[i] / totalWeight - (standings[i].tpOk ? 0.0 : 1.0);
}

// Best first. Combos without a musical signal are left out.
inline std::vector<Standing> rankCombos(const std::vector<Result>& results) {
    std::map<std::string, std::vector<const Result*>> musical, probes;  // by combo, in alphabetical order
    std::set<std::string> probeMetrics;
    for (const Result& result : results) {
        (result.isProbe() ? probes : musical)[result.combo].push_back(&result);
        for (const char* metric : kProbeMetrics)
            if (result.isProbe() && result.metrics.count(metric))
                probeMetrics.insert(metric);
    }
    std::vector<Standing> standings;
    for (const auto& [combo, comboResults] : musical)
        standings.push_back(summarise(combo, comboResults, probes[combo], probeMetrics));
    addScores(standings);
    std::stable_sort(standings.begin(), standings.end(),
                     [](const Standing& a, const Standing& b) { return a.value("score") > b.value("score"); });
    return standings;
}

// At least as good in every one of `criteria` and better in one. (NaN compares false, as in numpy.)
inline bool dominates(const Standing& a, const Standing& b, const std::vector<Criterion>& criteria) {
    bool better = false;
    for (const Criterion& criterion : criteria) {
        const double valueA = a.value(criterion.metric) * criterion.direction;
        const double valueB = b.value(criterion.metric) * criterion.direction;
        if (!(valueA >= valueB))
            return false;
        better = better || valueA > valueB;
    }
    return better;
}

// The combos that hold the ceiling and that no other combo beats in lufs_out, punch, sub_h3 and gmod_lf.
inline std::vector<Standing> paretoFront(const std::vector<Standing>& standings) {
    static const std::set<std::string> kMetrics = {"lufs_out", "punch", "sub_h3", "gmod_lf"};
    std::vector<Criterion> criteria;
    for (const Criterion& criterion : kCriteria)
        if (kMetrics.count(criterion.metric) && !standings.empty() && standings[0].has(criterion.metric))
            criteria.push_back(criterion);
    std::vector<Standing> front;
    for (const Standing& candidate : standings) {
        const bool beaten = std::any_of(standings.begin(), standings.end(),
                                        [&](const Standing& other) { return dominates(other, candidate, criteria); });
        if (candidate.tpOk && !beaten)
            front.push_back(candidate);
    }
    return front;
}

// ---- output ----

// The probe columns only appear when a probe was measured.
inline std::vector<std::string> leaderboardColumns(const std::vector<Standing>& standings) {
    std::vector<std::string> columns;
    for (const char* column : {"score", "drive", "lufs_out", "punch", "gmod_lf", "gmod_hf", "sub_h3", "sub_imd",
                               "smpte_imd", "image_wander", "tp_worst", "tp16_worst", "tp_active", "latency", "rt"}) {
        const bool isProbe = std::find(std::begin(kProbeMetrics), std::end(kProbeMetrics), std::string(column)) !=
                             std::end(kProbeMetrics);
        if (!isProbe || (!standings.empty() && standings[0].has(column)))
            columns.push_back(column);
    }
    return columns;
}

inline std::string markdownLeaderboard(const std::vector<Standing>& standings,
                                       const std::vector<std::string>& columns) {
    std::vector<TableRow> rows;
    for (const Standing& standing : standings) {
        std::vector<double> values;
        for (const std::string& column : columns)
            values.push_back(standing.value(column));
        rows.push_back({standing.combo, values});
    }
    return markdownTable("combo", columns, rows);
}

inline void writeLeaderboard(const std::string& path, const std::vector<Standing>& standings) {
    const std::vector<std::string> columns = leaderboardColumns(standings);
    std::ofstream file(path);
    if (!file)
        throw std::runtime_error("cannot write " + path);
    file << markdownLeaderboard(standings, columns) << "\n\nPareto front (lufs_out, punch, sub_h3, gmod_lf):\n\n"
         << markdownLeaderboard(paretoFront(standings), columns);
}

// The same table for the terminal.
inline void printLeaderboard(const std::vector<Standing>& standings) {
    const std::vector<std::string> columns = leaderboardColumns(standings);
    const auto cell = [](const std::string& column, const std::string& text) {
        return " " + padded(text, std::max({column.size(), size_t(7), text.size()}), false);
    };
    size_t nameWidth = 5;
    for (const Standing& standing : standings)
        nameWidth = std::max(nameWidth, standing.combo.size());

    std::string text(nameWidth, ' ');
    for (const std::string& column : columns)
        text += cell(column, column);
    text += "\n";
    for (const Standing& standing : standings) {
        text += padded(standing.combo, nameWidth, true);
        for (const std::string& column : columns) {
            const double value = standing.value(column);
            text += cell(column, std::isnan(value) ? "NaN" : formatted("%.2f", roundTo2Decimals(value)));
        }
        text += "\n";
    }
    std::printf("%s\nPareto:", text.c_str());
    for (const Standing& standing : paretoFront(standings))
        std::printf(" '%s'", standing.combo.c_str());
    std::printf("\n");
}

}  // namespace osl::bench
