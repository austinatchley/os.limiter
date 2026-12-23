// The setups osl_bench compares: labelled configs from its modes ofat, grid and preset.
#pragma once
#include <filesystem>

#include "osl/Stages.h"
#include "osl/offline/Presets.h"
#include "osl/offline/Text.h"

namespace osl::bench {

struct Combo {
    std::string label;
    Config config;
};

// "One factor at a time": the base, then every other component swapped into its slot.
inline std::vector<Combo> oneFactorCombos(const Config& base) {
    std::vector<Combo> combos{{"BASE", base}};
    for (const ComponentInfo& component : allComponents()) {
        Combo combo{component.slot + "=" + component.name, base};
        SlotConfig* slot = combo.config.slot(component.slot);
        if (slot->type == component.name)
            continue;
        slot->setType(component.name);
        combos.push_back(combo);
    }
    return combos;
}

// One choice of a grid slot: "component", or {"type": "component", "param": value, ...}.
// Labels it "smo=cascade(order=3)".
inline Combo withGridChoice(const Combo& combo, const std::string& slotName, const Json& choice) {
    Combo out = combo;
    SlotConfig& slot = *out.config.slot(slotName);
    std::string type = choice.str;
    std::string params;
    if (choice.type == Json::String) {
        slot.setType(type);
    } else {
        type = choice["type"].str;
        mergeSlot(slotName, slot, choice);
        for (const auto& [name, value] : choice.obj)
            if (name != "type")
                params += (params.empty() ? "" : ",") + name + "=" + value.text();
    }
    out.label += (out.label.empty() ? "" : " ") + slotName.substr(0, 3) + "=" + type;
    if (!params.empty())
        out.label += "(" + params + ")";
    return out;
}

// Every combination of the choices listed per slot; the last slot varies fastest.
inline std::vector<Combo> gridCombos(const Config& base, const Json& grid) {
    for (const auto& entry : grid.obj)
        if (!startsWith(entry.first, "_"))
            Config().slot(entry.first);  // throws on an unknown slot
    std::vector<Combo> combos{{"", base}};
    for (const char* slot : kSlots) {
        const Json* choices = grid.find(slot);
        if (!choices)
            continue;
        std::vector<Combo> extended;
        for (const Combo& combo : combos)
            for (const Json& choice : choices->arr)
                extended.push_back(withGridChoice(combo, slot, choice));
        combos = extended;
    }
    return combos;
}

inline std::vector<Combo> presetCombos(const Config& base, const std::vector<std::string>& paths) {
    std::vector<Combo> combos;
    for (const std::string& path : paths) {
        Combo combo{std::filesystem::path(path).stem().string(), base};
        mergePresetFile(combo.config, path);
        combos.push_back(combo);
    }
    return combos;
}

}  // namespace osl::bench
