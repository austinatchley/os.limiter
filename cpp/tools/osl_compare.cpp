// osl_compare: check an osl_bench output directory against stored expected results, without Python.
// Same rules as tests/test_bench.py: identical columns and (combo, signal) rows; numeric columns within
// a relative tolerance (|e - g| / max(1, |e|)); text and booleans exact; empty cells only where expected;
// rt_factor (timing) ignored; leaderboard markdown identical once its rt column is dropped.
//   osl_compare expected_dir got_dir mode [--rel 1e-9]      (mode: ofat, preset, grid, ...)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using Row = std::vector<std::string>;

static std::vector<Row> readCsv(const std::string& path) {
    std::ifstream f(path);
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", path.c_str());
        std::exit(2);
    }
    std::vector<Row> rows;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        Row r;
        std::string cell;
        std::stringstream ss(line);
        while (std::getline(ss, cell, ','))
            r.push_back(cell);
        if (!line.empty() && line.back() == ',')
            r.push_back("");
        rows.push_back(r);
    }
    return rows;
}

static bool number(const std::string& s, double& v) {
    if (s.empty())
        return false;
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end && *end == '\0';
}

static std::vector<std::string> mdWithoutRt(const std::string& path) {
    std::ifstream f(path);
    if (!f) {
        std::fprintf(stderr, "cannot open %s\n", path.c_str());
        std::exit(2);
    }
    std::vector<std::string> out;
    std::string ln;
    while (std::getline(f, ln)) {
        if (!ln.empty() && ln.back() == '\r')
            ln.pop_back();
        if (!ln.empty() && ln[0] == '|') {  // drop the last cell (rt)
            const size_t end = ln.rfind('|'), cut = ln.rfind('|', end - 1);
            ln = ln.substr(0, cut) + "|";
        }
        out.push_back(ln);
    }
    while (!out.empty() && out.back().empty())
        out.pop_back();
    return out;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: osl_compare expected_dir got_dir mode [--rel 1e-9]\n");
        return 2;
    }
    const std::string exp = argv[1], got = argv[2], mode = argv[3];
    double rel = 1e-9;
    for (int i = 4; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--rel")
            rel = std::atof(argv[i + 1]);
    int fails = 0;
    auto fail = [&](const std::string& m) {
        std::fprintf(stderr, "FAIL %s\n", m.c_str());
        ++fails;
    };

    const auto E = readCsv(exp + "/results_" + mode + ".csv"), G = readCsv(got + "/results_" + mode + ".csv");
    if (E.empty() || G.empty() || E[0] != G[0]) {
        fail("columns differ");
        return 1;
    }
    if (E.size() != G.size()) {
        fail("row count " + std::to_string(G.size()) + " vs " + std::to_string(E.size()));
        return 1;
    }
    const Row& head = E[0];
    const auto col = [&](const char* n) {
        return static_cast<size_t>(std::find(head.begin(), head.end(), n) - head.begin());
    };
    const size_t cCombo = col("combo"), cSig = col("signal"), cRt = col("rt_factor");
    double worst = 0;
    std::string worstCol;
    for (size_t r = 1; r < E.size(); ++r) {
        if (E[r].size() != head.size() || G[r].size() != head.size()) {
            fail("row " + std::to_string(r) + ": cell count");
            continue;
        }
        if (E[r][cCombo] != G[r][cCombo] || E[r][cSig] != G[r][cSig]) {
            fail("row " + std::to_string(r) + ": order");
            continue;
        }
        for (size_t c = 0; c < head.size(); ++c) {
            if (c == cRt)
                continue;
            const std::string &e = E[r][c], &g = G[r][c];
            double ev, gv;
            if (e.empty() || g.empty()) {
                if (e != g)
                    fail(head[c] + " row " + std::to_string(r) + ": empty mismatch");
                continue;
            }
            if (number(e, ev) && number(g, gv)) {
                const double err = std::abs(ev - gv) / std::max(1.0, std::abs(ev));
                if (!(err <= rel))
                    fail(head[c] + " row " + std::to_string(r) + ": " + e + " vs " + g);
                if (err > worst) {
                    worst = err;
                    worstCol = head[c];
                }
            } else if (e != g)
                fail(head[c] + " row " + std::to_string(r) + ": '" + e + "' vs '" + g + "'");
        }
    }
    if (mdWithoutRt(exp + "/leaderboard_" + mode + ".md") != mdWithoutRt(got + "/leaderboard_" + mode + ".md"))
        fail("leaderboard_" + mode + ".md differs (rt column ignored)");
    std::printf("%s: %zu rows, worst relative error %.3g%s%s, %s\n", mode.c_str(), E.size() - 1, worst,
                worstCol.empty() ? "" : " in ", worstCol.c_str(), fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
