// Python's glob.glob(pattern, recursive=True), sorted.
#pragma once
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <regex>
#include <string>
#include <vector>

#include "Text.h"

namespace osl {

// An environment variable, or "" (MSVC deprecates getenv under /W4: C4996).
inline std::string environmentVariable(const char* name) {
#ifdef _MSC_VER
    char* value = nullptr;
    size_t size = 0;
    std::string out;
    if (_dupenv_s(&value, &size, name) == 0 && value)
        out = value;
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}

inline std::string expandHome(const std::string& path) {
    if (path.empty() || path[0] != '~')
        return path;
    std::string home = environmentVariable("HOME");
    if (home.empty())
        home = environmentVariable("USERPROFILE");
    return home.empty() ? path : home + path.substr(1);
}

// "**/" matches any number of folders, "*" and "?" stay within one, "[...]" is a character set.
inline std::regex globToRegex(const std::string& pattern) {
    static const std::string kSpecial = ".+()^$|{}\\";
    std::string text;
    for (size_t i = 0; i < pattern.size(); ++i) {
        const char c = pattern[i];
        if (pattern.compare(i, 3, "**/") == 0) {
            text += "(.*/)?";
            i += 2;
        } else if (pattern.compare(i, 2, "**") == 0) {
            text += ".*";
            i += 1;
        } else if (c == '*') {
            text += "[^/]*";
        } else if (c == '?') {
            text += "[^/]";
        } else {
            if (kSpecial.find(c) != std::string::npos)
                text += '\\';
            text += c;
        }
    }
    return std::regex(text);
}

inline std::vector<std::string> glob(std::string pattern) {
    namespace fs = std::filesystem;
    pattern = expandHome(pattern);
    std::replace(pattern.begin(), pattern.end(), '\\', '/');
    const size_t wildcard = pattern.find_first_of("*?[");
    if (wildcard == std::string::npos)
        return fs::exists(pattern) ? std::vector<std::string>{pattern} : std::vector<std::string>{};

    // Search from the last folder before the first wildcard.
    const size_t slash = pattern.rfind('/', wildcard);
    std::string root = ".";
    if (slash != std::string::npos)
        root = pattern.substr(0, std::max<size_t>(slash, 1));
    std::error_code error;
    std::vector<std::string> matches;
    if (!fs::exists(root, error))
        return matches;
    const std::regex regex = globToRegex(pattern);
    const bool stripDot = root == "." && !startsWith(pattern, "./");
    const fs::recursive_directory_iterator end;
    for (fs::recursive_directory_iterator entry(root, error); entry != end; entry.increment(error)) {
        std::string path = entry->path().generic_string();
        if (stripDot && startsWith(path, "./"))
            path = path.substr(2);
        if (std::regex_match(path, regex))
            matches.push_back(path);
    }
    std::sort(matches.begin(), matches.end());
    return matches;
}

}  // namespace osl
