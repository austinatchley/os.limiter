// One row per combo and signal, and results_<mode>.csv as pandas writes it.
#pragma once
#include <algorithm>
#include <fstream>

#include "osl/offline/Analysis.h"
#include "osl/offline/Text.h"

namespace osl::bench {

struct Result {
    std::string combo, signal, kind;
    Metrics metrics;
    std::vector<std::string> probes;  // names of the metrics only this signal has
    bool tpOk = true;                 // true peak within 0.01 dB of the ceiling

    bool isProbe() const { return kind == "probe"; }
    double metric(const std::string& name) const {
        const auto found = metrics.find(name);
        return found == metrics.end() ? kNaN : found->second;
    }
};

inline std::string csvCell(const Result& result, const std::string& column) {
    if (column == "combo")
        return csvField(result.combo);
    if (column == "signal")
        return csvField(result.signal);
    if (column == "kind")
        return result.kind;
    if (column == "tp_ok")
        return result.tpOk ? "True" : "False";
    if (column == "latency")
        return formatted("%.0f", result.metric(column));
    return shortestNumber(result.metric(column));
}

inline void writeCsv(const std::string& path, const std::vector<Result>& results) {
    std::vector<std::string> columns = {
        "lufs_in",       "lufs_out",  "tp_out",       "tp_ref16", "sp_out",    "gr_max",     "gr_mean_active",
        "tp_active_pct", "tp_gr_max", "image_wander", "latency",  "rt_factor", "lufs_delta", "gmod_lf",
        "gmod_hf",       "punch",     "drive_db",     "combo",    "signal",    "kind",       "tp_ok"};
    for (const Result& result : results)
        for (const std::string& probe : result.probes)
            if (std::find(columns.begin(), columns.end(), probe) == columns.end())
                columns.push_back(probe);

    std::ofstream file(path);
    if (!file)
        throw std::runtime_error("cannot write " + path);
    const auto writeLine = [&](auto cell) {
        for (size_t i = 0; i < columns.size(); ++i)
            file << (i ? "," : "") << cell(columns[i]);
        file << "\n";
    };
    writeLine([](const std::string& column) { return column; });
    for (const Result& result : results)
        writeLine([&](const std::string& column) { return csvCell(result, column); });
}

}  // namespace osl::bench
