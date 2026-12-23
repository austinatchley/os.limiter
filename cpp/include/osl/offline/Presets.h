// Presets: nested JSON -> Config.
#pragma once
#include "../Config.h"
#include "Json.h"

namespace osl {

inline double presetNumber(const std::string& name, const Json& value) {
    if (value.type != Json::Number && value.type != Json::Bool)
        throw std::runtime_error(name + ": expected a number");
    return value.asNumber();
}

inline void mergeSlot(const std::string& name, SlotConfig& slot, const Json& settings) {
    if (settings.has("type")) {
        const Json& type = settings["type"];
        if (type.type != Json::String)
            throw std::runtime_error(name + ".type: expected a component name");
        slot.setType(type.str);
    }
    for (const auto& [param, value] : settings.obj)
        if (param != "type")
            slot.params[param] = presetNumber(name + "." + param, value);
}

// Merges a preset into `config`. "_" keys are comments. A slot whose type changes starts from the preset's
// parameters only; otherwise they update in place. Unknown keys and wrong value types throw (a parameter the
// component does not have is reported later, by Limiter::prepare).
inline void mergePreset(Config& config, const Json& preset) {
    for (const auto& [key, value] : preset.obj) {
        if (!key.empty() && key[0] == '_')
            continue;
        if (value.type == Json::Object)
            mergeSlot(key, *config.slot(key), value);
        else
            config.setGlobal(key, presetNumber(key, value));
    }
}

inline void mergePresetFile(Config& config, const std::string& path) {
    mergePreset(config, Json::load(path));
}

}  // namespace osl
