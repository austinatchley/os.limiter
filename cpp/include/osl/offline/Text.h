// Text output shared by the tools: numbers and tables as pandas writes them.
#pragma once
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace osl {

template <class... Args>
std::string formatted(const char* format, Args... args) {
    char buffer[256];
    std::snprintf(buffer, sizeof buffer, format, args...);
    return buffer;
}

inline std::vector<std::string> splitList(const std::string& text, char separator = ',') {
    std::vector<std::string> parts;
    std::stringstream stream(text);
    for (std::string part; std::getline(stream, part, separator);)
        parts.push_back(part);
    return parts;
}

inline bool startsWith(const std::string& text, const std::string& prefix) {
    return text.rfind(prefix, 0) == 0;
}

inline bool containsAny(const std::string& text, const std::vector<std::string>& parts) {
    for (const auto& part : parts)
        if (text.find(part) != std::string::npos)
            return true;
    return false;
}

inline std::string csvField(const std::string& text) {
    return text.find_first_of(",\"") == std::string::npos ? text : "\"" + text + "\"";
}

// Shortest text that reads back as the same number, as Python's repr(float); NaN is empty, as in a pandas CSV.
inline std::string shortestNumber(double value) {
    if (std::isnan(value))
        return "";
    if (std::isinf(value))
        return value > 0 ? "inf" : "-inf";
    std::string text;
    for (int digits = 1; digits <= 17; ++digits) {
        text = formatted("%.*g", digits, value);
        if (std::stod(text) == value)
            break;
    }
    return text.find_first_of(".en") == std::string::npos ? text + ".0" : text;
}

inline double roundTo2Decimals(double value) {
    return std::round(value * 100) / 100 + 0.0;
}  // + 0.0: no "-0"

using TableRow = std::pair<std::string, std::vector<double>>;  // name, one value per column

inline std::string padded(const std::string& text, size_t width, bool alignLeft) {
    const std::string fill(width - text.size(), ' ');
    return alignLeft ? text + fill : fill + text;
}

// Pads the cells on the right so that their decimal points line up.
inline void alignDecimals(std::vector<std::string>& cells) {
    const auto decimals = [](const std::string& cell) {
        const size_t point = cell.find('.');
        return point == std::string::npos ? -1 : static_cast<int>(cell.size() - point - 1);
    };
    int most = -1;
    for (const auto& cell : cells)
        most = std::max(most, decimals(cell));
    for (auto& cell : cells)
        cell += std::string(static_cast<size_t>(most - decimals(cell)), ' ');
}

// DataFrame.round(2).to_markdown(): a pipe table, %g cells, numbers aligned on the decimal point.
inline std::string markdownTable(const std::string& nameHeader, const std::vector<std::string>& columns,
                                 const std::vector<TableRow>& rows) {
    struct Column {
        std::string header;
        std::vector<std::string> cells;
        size_t width = 0;
    };
    std::vector<Column> table{{nameHeader, {}, 0}};
    for (const auto& row : rows)
        table[0].cells.push_back(row.first);
    for (size_t j = 0; j < columns.size(); ++j) {
        Column column{columns[j], {}, 0};
        for (const auto& row : rows) {
            const double value = row.second[j];
            column.cells.push_back(std::isnan(value) ? "nan" : formatted("%g", roundTo2Decimals(value)));
        }
        alignDecimals(column.cells);
        table.push_back(column);
    }
    for (auto& column : table) {
        column.width = column.header.size() + 2;
        for (const auto& cell : column.cells)
            column.width = std::max(column.width, cell.size());
    }

    std::string text = "|";
    for (size_t j = 0; j < table.size(); ++j)
        text += " " + padded(table[j].header, table[j].width, j == 0) + " |";
    text += "\n|";
    for (size_t j = 0; j < table.size(); ++j) {
        const std::string dashes(table[j].width + 1, '-');
        text += (j == 0 ? ":" + dashes : dashes + ":") + "|";
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        text += "\n|";
        for (size_t j = 0; j < table.size(); ++j)
            text += " " + padded(table[j].cells[i], table[j].width, j == 0) + " |";
    }
    return text;
}

}  // namespace osl
