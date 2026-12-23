// The helpers behind the command-line tools.
#include <filesystem>
#include <fstream>

#include "Helpers.h"
#include "osl/offline/Glob.h"
#include "osl/offline/Json.h"
#include "osl/offline/Resample.h"
#include "osl/offline/Text.h"

TEST_CASE("JSON values are read with their types") {
    const osl::Json json = osl::Json::parse(R"( {"a": [1, -2.5e1, true, null], "b": {"c": "x\n\"\u00e9"}, "d": {}} )");
    const auto& list = json["a"].arr;
    REQUIRE(list.size() == 4);
    CHECK(list[1].num == -25.0);
    CHECK(list[1].text() == "-2.5e1");
    CHECK(list[2].text() == "True");
    CHECK(list[3].type == osl::Json::Null);
    CHECK(json["b"]["c"].str == "x\n\"\xC3\xA9");
    CHECK(json["d"].obj.empty());
    CHECK_THROWS_WITH(json["e"], "missing JSON key e");
}

TEST_CASE("broken JSON is an error") {
    for (const char* text : {"", "{", "[1", "[1,]", "{\"a\" 1}", "{\"a\": 1} x", "\"open", "nul", "{1: 2}"}) {
        CAPTURE(text);
        CHECK_THROWS(osl::Json::parse(text));
    }
}

TEST_CASE("numbers print as in a pandas CSV") {
    CHECK(osl::shortestNumber(0.1) == "0.1");
    CHECK(osl::shortestNumber(-3) == "-3.0");
    CHECK(osl::shortestNumber(1.0 / 3) == "0.3333333333333333");
    CHECK(osl::shortestNumber(std::nan("")) == "");
}

TEST_CASE("markdown tables line up on the decimal point") {
    const std::string table = osl::markdownTable("name", {"x"}, {{"a", {1.5}}, {"long name", {12}}, {"c", {-0.001}}});
    CHECK(table ==
          "| name      |    x |\n"
          "|:----------|-----:|\n"
          "| a         |  1.5 |\n"
          "| long name | 12   |\n"
          "| c         |  0   |");
}

TEST_CASE("glob patterns match as in Python") {
    const auto matches = [](const char* pattern, const char* path) {
        return std::regex_match(path, osl::globToRegex(pattern));
    };
    CHECK(matches("a/*.wav", "a/b.wav"));
    CHECK_FALSE(matches("a/*.wav", "a/b/c.wav"));
    CHECK_FALSE(matches("a/*.wav", "a/bxwav"));
    CHECK(matches("a/**/*.wav", "a/c.wav"));
    CHECK(matches("a/**/*.wav", "a/b/d/c.wav"));
    CHECK(matches("a/?[0-9].wav", "a/x7.wav"));
    CHECK_FALSE(matches("a/?[0-9].wav", "a/xy.wav"));
}

TEST_CASE("glob finds files, sorted, below the last fixed folder") {
    const auto root = std::filesystem::temp_directory_path() / "osl_glob_test";
    std::filesystem::create_directories(root / "sub");
    for (const char* name : {"b.wav", "a.wav", "sub/c.wav", "notes.txt"})
        std::ofstream(root / name) << "x";
    const std::string base = root.generic_string();
    CHECK(osl::glob(base + "/*.wav") == std::vector<std::string>{base + "/a.wav", base + "/b.wav"});
    CHECK(osl::glob(base + "/**/*.wav").size() == 3);
    CHECK(osl::glob(base + "/a.wav").size() == 1);
    CHECK(osl::glob(base + "/missing/*.wav").empty());
    std::filesystem::remove_all(root);
}

TEST_CASE("resampling keeps a tone's level, pitch and position") {
    constexpr int kFrames = 44100;
    osl::Signal input(kFrames);
    for (int i = 0; i < kFrames; ++i)
        input[i] = std::sin(2 * osl::kPi * 1000 * i / 44100.0);
    const osl::Signal output = osl::resamplePoly(input, 48000, 44100);
    REQUIRE(output.size() == 48000);
    double worst = 0;
    for (int i = 1000; i < 47000; ++i)
        worst = std::max(worst, std::abs(output[i] - std::sin(2 * osl::kPi * 1000 * i / 48000.0)));
    CHECK(worst < 2e-3);
}
