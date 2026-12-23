// osl::Json - minimal JSON reader for the offline tools (presets, grids, fixture manifests).
// Objects keep key order; numbers keep their source text so labels print as Python would.
#pragma once
#include <cctype>
#include <cstring>
#include <fstream>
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
    std::string str;  // the string, or a number's source text
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    const Json* find(const std::string& key) const {
        for (const auto& [name, value] : obj)
            if (name == key)
                return &value;
        return nullptr;
    }
    bool has(const std::string& key) const { return find(key) != nullptr; }
    const Json& operator[](const std::string& key) const {
        if (const Json* value = find(key))
            return *value;
        throw std::runtime_error("missing JSON key " + key);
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

    static Json parse(const std::string& text);
    static Json load(const std::string& path);
};

namespace detail {

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    Json parseDocument() {
        Json document = parseValue();
        skipSpace();
        if (position_ != text_.size())
            fail();
        return document;
    }

private:
    [[noreturn]] void fail() const {
        throw std::runtime_error("JSON parse error at offset " + std::to_string(position_));
    }
    char peek() const {
        if (position_ >= text_.size())
            fail();
        return text_[position_];
    }
    char take() {
        const char c = peek();
        ++position_;
        return c;
    }
    void skipSpace() {
        while (position_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[position_])))
            ++position_;
    }
    // Skips `token` if it comes next.
    bool accept(const char* token) {
        skipSpace();
        if (text_.compare(position_, std::strlen(token), token) != 0)
            return false;
        position_ += std::strlen(token);
        return true;
    }
    void expect(const char* token) {
        if (!accept(token))
            fail();
    }

    Json parseValue() {
        skipSpace();
        Json value;
        if (accept("{")) {
            value.type = Json::Object;
            if (accept("}"))
                return value;
            do {
                skipSpace();
                const std::string key = parseString();
                expect(":");
                value.obj.emplace_back(key, parseValue());
            } while (accept(","));
            expect("}");
        } else if (accept("[")) {
            value.type = Json::Array;
            if (accept("]"))
                return value;
            do {
                value.arr.push_back(parseValue());
            } while (accept(","));
            expect("]");
        } else if (peek() == '"') {
            value.type = Json::String;
            value.str = parseString();
        } else if (accept("true")) {
            value.type = Json::Bool;
            value.b = true;
        } else if (accept("false")) {
            value.type = Json::Bool;
        } else if (!accept("null")) {
            value.type = Json::Number;
            value.str = parseNumberText();
            value.num = std::stod(value.str);
        }
        return value;
    }

    std::string parseNumberText() {
        const size_t end = std::min(text_.find_first_not_of("+-.0123456789eE", position_), text_.size());
        if (end == position_)
            fail();
        const std::string number = text_.substr(position_, end - position_);
        position_ = end;
        return number;
    }

    std::string parseString() {
        if (take() != '"')
            fail();
        std::string out;
        for (char c = take(); c != '"'; c = take()) {
            if (c != '\\') {
                out += c;
                continue;
            }
            const char escaped = take();
            if (escaped == 'n')
                out += '\n';
            else if (escaped == 't')
                out += '\t';
            else if (escaped == 'u')
                appendUtf8(out, parseCodePoint());
            else
                out += escaped;  // \" \\ \/
        }
        return out;
    }

    unsigned parseCodePoint() {
        std::string digits;
        for (int i = 0; i < 4; ++i)
            digits += take();
        return static_cast<unsigned>(std::stoul(digits, nullptr, 16));
    }

    static void appendUtf8(std::string& out, unsigned codePoint) {
        const auto append = [&out](unsigned byte) {
            out += static_cast<char>(byte);
        };
        if (codePoint < 0x80) {
            append(codePoint);
        } else if (codePoint < 0x800) {
            append(0xC0 | (codePoint >> 6));
            append(0x80 | (codePoint & 0x3F));
        } else {
            append(0xE0 | (codePoint >> 12));
            append(0x80 | ((codePoint >> 6) & 0x3F));
            append(0x80 | (codePoint & 0x3F));
        }
    }

    const std::string& text_;
    size_t position_ = 0;
};

}  // namespace detail

inline Json Json::parse(const std::string& text) {
    return detail::JsonParser(text).parseDocument();
}

inline Json Json::load(const std::string& path) {
    std::ifstream file(path);
    if (!file)
        throw std::runtime_error("cannot open " + path);
    std::stringstream text;
    text << file.rdbuf();
    return parse(text.str());
}

}  // namespace osl
