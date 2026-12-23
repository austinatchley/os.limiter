// osl_compare: check an osl_bench output directory against stored expected results, without Python.
// Same rules as tests/test_bench.py: identical columns and (combo, signal) rows; numeric columns within
// a relative tolerance (|e - g| / max(1, |e|)); text and booleans exact; empty cells only where expected;
// rt_factor (timing) ignored; leaderboard markdown identical once its rt column is dropped.
//   osl_compare expected_dir got_dir mode [--rel 1e-9]      (mode: ofat, preset, grid, ...)
#include <algorithm>
#include <fstream>

#include "osl/offline/CommandLine.h"
#include "osl/offline/Text.h"

namespace {

using Row = std::vector<std::string>;

std::vector<std::string> readLines(const std::string& path) {
    std::ifstream file(path);
    if (!file)
        throw std::runtime_error("cannot open " + path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(file, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

std::vector<Row> readCsv(const std::string& path) {
    std::vector<Row> rows;
    for (const std::string& line : readLines(path)) {
        rows.push_back(osl::splitList(line));
        if (!line.empty() && line.back() == ',')
            rows.back().push_back("");
    }
    return rows;
}

// The leaderboard's lines without the last table column (rt: timing) and without blank lines at the end.
std::vector<std::string> readLeaderboard(const std::string& path) {
    std::vector<std::string> lines = readLines(path);
    for (std::string& line : lines)
        if (osl::startsWith(line, "|")) {
            const size_t end = line.rfind('|');
            line = line.substr(0, line.rfind('|', end - 1)) + "|";
        }
    while (!lines.empty() && lines.back().empty())
        lines.pop_back();
    return lines;
}

bool isNumber(const std::string& text, double& value) {
    char* end = nullptr;
    value = std::strtod(text.c_str(), &end);
    return !text.empty() && *end == '\0';
}

class Comparison {
public:
    explicit Comparison(double tolerance) : tolerance_(tolerance) {}

    void compareTables(const std::vector<Row>& expected, const std::vector<Row>& got) {
        if (expected.empty() || got.empty() || expected[0] != got[0])
            return fail("columns differ");
        if (expected.size() != got.size())
            return fail("row count " + std::to_string(got.size()) + " vs " + std::to_string(expected.size()));
        const Row& columns = expected[0];
        for (size_t row = 1; row < expected.size(); ++row) {
            const std::string where = "row " + std::to_string(row);
            if (expected[row].size() != columns.size() || got[row].size() != columns.size()) {
                fail(where + ": cell count");
                continue;
            }
            for (size_t c = 0; c < columns.size(); ++c)
                if (columns[c] != "rt_factor")
                    compareCells(columns[c], where, expected[row][c], got[row][c]);
        }
    }

    void fail(const std::string& message) {
        std::fprintf(stderr, "FAIL %s\n", message.c_str());
        ++failures_;
    }
    int failures() const { return failures_; }
    std::string worstError() const {
        return osl::formatted("%.3g", worst_) + (worstColumn_.empty() ? "" : " in " + worstColumn_);
    }

private:
    void compareCells(const std::string& column, const std::string& where, const std::string& expected,
                      const std::string& got) {
        double expectedValue = 0, gotValue = 0;
        bool same = expected == got;
        if (isNumber(expected, expectedValue) && isNumber(got, gotValue)) {
            const double error = std::abs(expectedValue - gotValue) / std::max(1.0, std::abs(expectedValue));
            same = error <= tolerance_;
            if (error > worst_) {
                worst_ = error;
                worstColumn_ = column;
            }
        }
        if (!same)
            fail(column + " " + where + ": '" + expected + "' vs '" + got + "'");
    }

    double tolerance_;
    int failures_ = 0;
    double worst_ = 0;
    std::string worstColumn_;
};

int compareResults(const std::string& expectedDir, const std::string& gotDir, const std::string& mode,
                   double tolerance) {
    const std::string table = "/results_" + mode + ".csv", leaderboard = "/leaderboard_" + mode + ".md";
    const std::vector<Row> expected = readCsv(expectedDir + table);
    Comparison comparison(tolerance);
    comparison.compareTables(expected, readCsv(gotDir + table));
    if (readLeaderboard(expectedDir + leaderboard) != readLeaderboard(gotDir + leaderboard))
        comparison.fail("leaderboard_" + mode + ".md differs (rt column ignored)");
    std::printf("%s: %zu rows, worst relative error %s, %s\n", mode.c_str(), expected.empty() ? 0 : expected.size() - 1,
                comparison.worstError().c_str(), comparison.failures() ? "FAILED" : "ok");
    return comparison.failures() ? 1 : 0;
}

int run(int argc, char** argv) {
    double tolerance = 1e-9;
    osl::Arguments args(argc, argv, 4);
    while (!args.done()) {
        if (args.next() != "--rel")
            args.unknown();
        tolerance = args.number();
    }
    return compareResults(argv[1], argv[2], argv[3], tolerance);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: osl_compare expected_dir got_dir mode [--rel 1e-9]\n");
        return 2;
    }
    return osl::runTool([&] { return run(argc, argv); });
}
