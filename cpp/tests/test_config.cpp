// Settings and presets: what is accepted, and that mistakes are errors.
#include "Helpers.h"
#include "osl/offline/Presets.h"

using test::configWith;

namespace {

void prepareWith(const std::vector<std::string>& settings, int blockSize = 512) {
    osl::Limiter limiter;
    limiter.prepare(48000, blockSize, configWith(settings));
}

osl::Config fromPreset(const char* json) {
    osl::Config config;
    osl::mergePreset(config, osl::Json::parse(json));
    return config;
}

}  // namespace

TEST_CASE("valid settings are accepted") {
    CHECK_NOTHROW(
        prepareWith({"tp.guard_db=0.1", "smoother.order=3", "detector.type=true_peak", "detector.align=false"}));
}

TEST_CASE("mistakes in settings are errors") {
    CHECK_THROWS_WITH(prepareWith({"tp.gaurd_db=0.1"}), "unknown parameter tp.gaurd_db (tp.type=lookahead_hann)");
    CHECK_THROWS_WITH(prepareWith({"smoother.type=cascada"}), "unknown component type cascada");
    CHECK_THROWS_WITH(prepareWith({"charcter=0.5"}), "unknown key charcter");
    CHECK_THROWS_WITH(prepareWith({"smother.type=none"}), "unknown slot smother");
    CHECK_THROWS_WITH(prepareWith({"character=0.5x"}), "character: not a number: '0.5x'");
    CHECK_THROWS_WITH(prepareWith({}, 0), "block size must be at least 1, got 0");
}

TEST_CASE("a parameter of another component is an error") {
    CHECK_THROWS(prepareWith({"linker.type=dual_mono", "linker.min=0.5"}));
}

TEST_CASE("changing a slot's type drops the old component's parameters") {
    const osl::Config config = configWith({"smoother.order=3", "smoother.type=none"});
    CHECK(config.smoother.params.empty());
}

TEST_CASE("a preset sets globals and slots, and ignores comments") {
    const osl::Config config =
        fromPreset(R"({"_doc": "x", "character": 1, "smoother": {"type": "cascade", "order": 3}})");
    CHECK(config.character == 1.0);
    CHECK(config.smoother.params.at("order") == 3.0);
}

TEST_CASE("mistakes in presets are errors") {
    CHECK_THROWS_WITH(fromPreset(R"({"charcter": 1})"), "unknown key charcter");
    CHECK_THROWS_WITH(fromPreset(R"({"smother": {"type": "none"}})"), "unknown slot smother");
    CHECK_THROWS_WITH(fromPreset(R"({"character": "1"})"), "character: expected a number");
}
