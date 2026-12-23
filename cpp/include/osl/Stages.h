// The components available in each slot of the chain. These lists are the only place a component is
// registered: presets, osl_bench, osl_cpubench and the tests all read them.
#pragma once
#include <variant>
#include <vector>

#include "stages/Detectors.h"
#include "stages/Linkers.h"
#include "stages/Releases.h"
#include "stages/Smoothers.h"
#include "stages/TruePeakStages.h"
#include "stages/Windows.h"

namespace osl {

using Detector = std::variant<PeakDetector, TruePeakDetector, SlopePredictDetector, BassAwareDetector>;
using Linker = std::variant<DualMonoLink, FixedLink, CorrelationLink, MidWeightedLink>;
using Window = std::variant<NoWindow, FixedWindow, NoteWindow, LowFrequencyTrackedWindow>;
using Release = std::variant<OnePoleRelease, DualRelease, CrestRelease>;
using Smoother = std::variant<NoSmoother, CascadeSmoother, SlewJerkSmoother, RaisedCosineSmoother, SmoothstepSmoother>;
using TruePeakStage = std::variant<NoTruePeakStage, HardClipStage, LookaheadHannStage, SoftClipStage>;

// Puts the component called `name` into `stage`. Throws if the slot has none by that name.
template <class... Components>
void selectComponent(std::variant<Components...>& stage, const std::string& name) {
    const bool found = ((name == Components::kName && (stage.template emplace<Components>(), true)) || ...);
    if (!found)
        throw std::runtime_error("unknown component type " + name);
}

struct ComponentInfo {
    std::string slot, name, doc;

    // The setting that selects it: "smoother.type=cascade".
    std::string setting() const { return slot + ".type=" + name; }
};

namespace detail {
template <class... Components>
void listComponents(const char* slot, const std::variant<Components...>*, std::vector<ComponentInfo>& out) {
    (out.push_back({slot, Components::kName, Components::kDoc}), ...);
}
}  // namespace detail

// Every component, slot by slot in the order of the chain.
inline std::vector<ComponentInfo> allComponents() {
    std::vector<ComponentInfo> all;
    detail::listComponents("detector", static_cast<const Detector*>(nullptr), all);
    detail::listComponents("linker", static_cast<const Linker*>(nullptr), all);
    detail::listComponents("window", static_cast<const Window*>(nullptr), all);
    detail::listComponents("release", static_cast<const Release*>(nullptr), all);
    detail::listComponents("smoother", static_cast<const Smoother*>(nullptr), all);
    detail::listComponents("tp", static_cast<const TruePeakStage*>(nullptr), all);
    return all;
}

}  // namespace osl
