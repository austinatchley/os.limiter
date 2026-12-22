// osl::Json - minimal JSON reader for the offline tools (presets, grids, fixture manifests).
// Objects keep key order; numbers keep their source text so labels print as Python would.
#pragma once
#include <cctype>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace osl {

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0;
    std::string str;  // str: string value or number text
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    bool has(const std::string& k) const {
        for (auto& kv : obj)
            if (kv.first == k)
                return true;
        return false;
    }
    const Json& operator[](const std::string& k) const {
        for (auto& kv : obj)
            if (kv.first == k)
                return kv.second;
        throw std::runtime_error("missing JSON key " + k);
    }
    // Python str() of a scalar: ints without ".0", floats as written in the source
    std::string text() const {
        switch (type) {
            case Bool: return b ? "True" : "False";
            case Number: return str;
            case String: return str;
            case Null: return "None";
            default: return "?";
        }
    }
    double asNumber() const { return type == Bool ? (b ? 1.0 : 0.0) : num; }

    static Json parse(const std::string& s) {
        size_t i = 0;
        Json v = value(s, i);
        ws(s, i);
        if (i != s.size())
            throw err(s, i);
        return v;
    }
    static Json load(const std::string& path) {
        std::ifstream f(path);
        if (!f)
            throw std::runtime_error("cannot open " + path);
        std::stringstream ss;
        ss << f.rdbuf();
        return parse(ss.str());
    }

private:
    static std::runtime_error err(const std::string&, size_t i) {
        return std::runtime_error("JSON parse error at offset " + std::to_string(i));
    }
    static void ws(const std::string& s, size_t& i) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
            ++i;
    }
    static std::string strlit(const std::string& s, size_t& i) {
        if (s[i] != '"')
            throw err(s, i);
        std::string out;
        ++i;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\') {
                char e = s[++i];
                if (e == 'n')
                    out += '\n';
                else if (e == 't')
                    out += '\t';
                else if (e == 'u') {
                    unsigned cp = static_cast<unsigned>(std::stoul(s.substr(i + 1, 4), nullptr, 16));
                    i += 4;
                    if (cp < 0x80)
                        out += static_cast<char>(cp);
                    else if (cp < 0x800) {
                        out += static_cast<char>(0xC0 | (cp >> 6));
                        out += static_cast<char>(0x80 | (cp & 0x3F));
                    } else {
                        out += static_cast<char>(0xE0 | (cp >> 12));
                        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                        out += static_cast<char>(0x80 | (cp & 0x3F));
                    }
                } else
                    out += e;  // \" \\ \/
            } else
                out += s[i];
            ++i;
        }
        ++i;
        return out;
    }
    static Json value(const std::string& s, size_t& i) {
        ws(s, i);
        if (i >= s.size())
            throw err(s, i);
        Json v;
        char c = s[i];
        if (c == '{') {
            v.type = Object;
            ++i;
            ws(s, i);
            if (s[i] == '}') {
                ++i;
                return v;
            }
            for (;;) {
                ws(s, i);
                std::string k = strlit(s, i);
                ws(s, i);
                if (s[i++] != ':')
                    throw err(s, i);
                v.obj.emplace_back(k, value(s, i));
                ws(s, i);
                if (s[i] == ',') {
                    ++i;
                    continue;
                }
                if (s[i++] != '}')
                    throw err(s, i);
                return v;
            }
        }
        if (c == '[') {
            v.type = Array;
            ++i;
            ws(s, i);
            if (s[i] == ']') {
                ++i;
                return v;
            }
            for (;;) {
                v.arr.push_back(value(s, i));
                ws(s, i);
                if (s[i] == ',') {
                    ++i;
                    continue;
                }
                if (s[i++] != ']')
                    throw err(s, i);
                return v;
            }
        }
        if (c == '"') {
            v.type = String;
            v.str = strlit(s, i);
            return v;
        }
        if (s.compare(i, 4, "true") == 0) {
            v.type = Bool;
            v.b = true;
            i += 4;
            return v;
        }
        if (s.compare(i, 5, "false") == 0) {
            v.type = Bool;
            v.b = false;
            i += 5;
            return v;
        }
        if (s.compare(i, 4, "null") == 0) {
            i += 4;
            return v;
        }
        size_t st = i;
        while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '-' || s[i] == '+' ||
                                s[i] == '.' || s[i] == 'e' || s[i] == 'E'))
            ++i;
        if (st == i)
            throw err(s, i);
        v.type = Number;
        v.str = s.substr(st, i - st);
        v.num = std::stod(v.str);
        return v;
    }
};

}  // namespace osl
