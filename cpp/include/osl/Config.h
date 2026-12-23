// osl::Config - which component sits in each slot of the chain, and its settings. Keys are the same in
// presets, on the command line and in tests: "character", "input_gain_db", "smoother.type", "smoother.order".
#pragma once
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace osl {

// The slots, in the order of the chain.
constexpr const char* kSlots[] = {"detector", "linker", "window", "release", "smoother", "tp"};

// One slot: the component's name plus explicit overrides of its parameters.
struct SlotConfig {
    std::string type;
    std::map<std::string, double> params;
    // Set only while Limiter::prepare runs: collects the names the component asks for, so an override it
    // never reads (a typo) can be reported. Null on the audio thread.
    std::set<std::string>* namesRead = nullptr;

    double get(const std::string& name, double fallback) const {
        if (namesRead)
            namesRead->insert(name);
        const auto it = params.find(name);
        return it == params.end() ? fallback : it->second;
    }
    bool flag(const std::string& name, bool fallback) const { return get(name, fallback ? 1.0 : 0.0) != 0.0; }

    // Switching to another component drops the old one's parameters.
    void setType(const std::string& name) {
        if (name == type)
            return;
        type = name;
        params.clear();
    }
};

// The whole of `text` as a number; "12abc" and "" are errors, unlike with std::stod.
inline double parseNumber(const std::string& name, const std::string& text) {
    size_t used = 0;
    double value = 0;
    try {
        value = std::stod(text, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    if (used == 0 || used != text.size())
        throw std::runtime_error(name + ": not a number: '" + text + "'");
    return value;
}

struct Config {
    double inputGainDb = 0;
    double ceilingDb = -0.6;
    double headroomDb = 0.3;
    double character = 0.5;
    SlotConfig detector{"peak", {}};
    SlotConfig linker{"correlation", {}};
    SlotConfig window{"lf_tracked", {}};
    SlotConfig release{"dual", {}};
    SlotConfig smoother{"cascade", {}};
    SlotConfig tp{"lookahead_hann", {}};

    // One "key=value" setting: `character=0.7`, `smoother.type=cascade`, `detector.align=false`.
    void set(const std::string& setting) {
        const size_t equals = setting.find('=');
        if (equals == std::string::npos)
            throw std::runtime_error("expected key=value: " + setting);
        const std::string key = setting.substr(0, equals);
        const std::string value = setting.substr(equals + 1);

        const size_t dot = key.find('.');
        if (dot == std::string::npos) {
            setGlobal(key, parseNumber(key, value));
            return;
        }
        SlotConfig* target = slot(key.substr(0, dot));
        const std::string param = key.substr(dot + 1);
        if (param == "type")
            target->setType(value);
        else if (value == "true" || value == "false")
            target->params[param] = value == "true" ? 1.0 : 0.0;
        else
            target->params[param] = parseNumber(key, value);
    }

    // A setting of the whole chain, as opposed to one slot's parameter.
    void setGlobal(const std::string& name, double value) {
        if (name == "input_gain_db")
            inputGainDb = value;
        else if (name == "ceiling_db")
            ceilingDb = value;
        else if (name == "headroom_db")
            headroomDb = value;
        else if (name == "character")
            character = value;
        else
            throw std::runtime_error("unknown key " + name);
    }

    SlotConfig* slot(const std::string& name) {
        if (name == "detector")
            return &detector;
        if (name == "linker")
            return &linker;
        if (name == "window")
            return &window;
        if (name == "release")
            return &release;
        if (name == "smoother")
            return &smoother;
        if (name == "tp")
            return &tp;
        throw std::runtime_error("unknown slot " + name);
    }
};

}  // namespace osl
