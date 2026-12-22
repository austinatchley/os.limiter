// C++ engine tests: block-size invariance, zero allocation on the audio path, live-parameter
// safety, ceiling under automation. Build+run: see cpp/CMakeLists.txt (target osl_tests).
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <random>

#include "osl/Offline.h"

static std::atomic<long> gAllocs{0};
static std::atomic<bool> gCount{false};
void* operator new(std::size_t n) {
    if (gCount)
        ++gAllocs;
    if (void* p = std::malloc(n))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, std::size_t) noexcept {
    std::free(p);
}

// float buffer indexed by int (keeps the tests clean under -Wsign-conversion)
struct FV : std::vector<float> {
    FV() = default;
    explicit FV(int n, float x = 0.0f) : std::vector<float>(static_cast<size_t>(n), x) {}
    float& operator[](int i) { return std::vector<float>::operator[](static_cast<size_t>(i)); }
    const float& operator[](int i) const { return std::vector<float>::operator[](static_cast<size_t>(i)); }
    float& operator[](size_t i) { return std::vector<float>::operator[](i); }
    const float& operator[](size_t i) const { return std::vector<float>::operator[](i); }
    void resize(int n) { std::vector<float>::resize(static_cast<size_t>(n)); }
};

static int failures = 0;
#define CHECK(c, msg)                                                   \
    do {                                                                \
        if (!(c)) {                                                     \
            std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++failures;                                                 \
        }                                                               \
    } while (0)

static FV testSignal(int n, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> nd(0, 0.35f);
    FV x(2 * n);
    for (int i = 0; i < n; ++i) {
        float kick = (i % 24000 < 2000) ? 1.6f * std::sin(2 * 3.14159f * 50 * static_cast<float>(i) / 48000.f) : 0.f;
        float s = 0.9f * std::sin(2 * 3.14159f * 41 * static_cast<float>(i) / 48000.f) + kick;
        x[2 * i] = s + nd(rng);
        x[2 * i + 1] = 0.9f * s + nd(rng);
    }
    return x;
}

static void render(osl::Limiter& lim, FV x, int block, FV& outL, FV& outR) {
    int n = static_cast<int>(x.size() / 2);
    outL.resize(n);
    outR.resize(n);
    for (int i = 0; i < n; ++i) {
        outL[i] = x[2 * i];
        outR[i] = x[2 * i + 1];
    }
    for (int s = 0; s < n; s += block)
        lim.process(&outL[s], &outR[s], std::min(block, n - s));
}

static double tpEstimate(const FV& L, const FV& R) {
    // conservative check using the engine's own interpolator (independent meter lives in Python tests)
    double m = 0;
    const int P = osl::tpfir::kTaps / osl::tpfir::kOS;
    for (size_t n = P; n < L.size(); ++n)
        for (int k = 0; k < osl::tpfir::kOS; ++k) {
            double a = 0, b = 0;
            for (int j = 0; j < P; ++j) {
                a += osl::tpfir::kH[k + 4 * j] * static_cast<double>(L[n - static_cast<size_t>(j)]);
                b += osl::tpfir::kH[k + 4 * j] * static_cast<double>(R[n - static_cast<size_t>(j)]);
            }
            m = std::max({m, std::abs(a), std::abs(b)});
        }
    return 20 * std::log10(m);
}

// One engine setup to test: the default chain with these settings applied.
struct Variant {
    std::string name;
    std::vector<std::string> settings;

    osl::Config config() const {
        osl::Config cfg;
        for (const auto& s : settings)
            cfg.set(s);
        // Present before prepare(), so the live setSlotParam("linker", "min", ...) below takes effect.
        if (cfg.linker.type == "correlation" || cfg.linker.type == "mid_weighted")
            cfg.linker.v["min"] = 0.5;
        return cfg;
    }
    bool holdsCeiling() const { return name != "tp.type=none"; }
};

// Every registered component swapped into the default chain, plus the options that take another code path.
static std::vector<Variant> allVariants() {
    std::vector<Variant> out;
    for (const auto& c : osl::offline::registry()) {
        const std::string setting = std::string(c.slot) + ".type=" + c.name;
        out.push_back({setting, {setting}});
    }
    out.push_back({"detector.align=false", {"detector.type=true_peak", "detector.align=false"}});
    out.push_back({"window.lf_path=1", {"window.lf_path=1"}});
    return out;
}

// The registry drives allVariants(), so a component missing from it would go untested.
static void testRegistryListsEveryComponent() {
    std::map<std::string, size_t> listed;
    for (const auto& c : osl::offline::registry())
        ++listed[c.slot];
    CHECK(listed["detector"] == std::variant_size_v<osl::DetectorV>, "registry: detectors");
    CHECK(listed["linker"] == std::variant_size_v<osl::LinkerV>, "registry: linkers");
    CHECK(listed["window"] == std::variant_size_v<osl::WindowV>, "registry: windows");
    CHECK(listed["release"] == std::variant_size_v<osl::ReleaseV>, "registry: releases");
    CHECK(listed["smoother"] == std::variant_size_v<osl::SmootherV>, "registry: smoothers");
    CHECK(listed["tp"] == std::variant_size_v<osl::TPV>, "registry: TP stages");
}

template <class F>
static bool throws(F f) {
    try {
        f();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

static void testBadConfigIsAnError() {
    auto prepareWith = [](const std::vector<std::string>& settings, int block = 512) {
        osl::Config cfg;
        for (const auto& s : settings)
            cfg.set(s);
        osl::Limiter lim;
        lim.prepare(48000, block, cfg);
    };
    CHECK(!throws([&] { prepareWith({"tp.guard_db=0.1", "smoother.order=3"}); }), "valid settings rejected");
    CHECK(throws([&] { prepareWith({"tp.gaurd_db=0.1"}); }), "misspelled parameter accepted");
    CHECK(throws([&] { prepareWith({"linker.type=dual_mono", "linker.min=0.5"}); }),
          "another component's parameter accepted");
    CHECK(throws([&] { prepareWith({"charcter=0.5"}); }), "misspelled global accepted");
    CHECK(throws([&] { prepareWith({"smother.type=none"}); }), "misspelled slot accepted");
    CHECK(throws([&] { prepareWith({"character=0.5x"}); }), "trailing text after a number accepted");
    CHECK(throws([&] { prepareWith({}, 0); }), "block size 0 accepted");

    auto merge = [](const char* json) {
        osl::Config cfg;
        osl::offline::mergeJson(cfg, osl::Json::parse(json));
    };
    CHECK(!throws([&] { merge(R"({"_doc": "x", "character": 1, "smoother": {"type": "cascade", "order": 3}})"); }),
          "valid preset rejected");
    CHECK(throws([&] { merge(R"({"charcter": 1})"); }), "preset: misspelled global accepted");
    CHECK(throws([&] { merge(R"({"smother": {"type": "none"}})"); }), "preset: misspelled slot accepted");
    CHECK(throws([&] { merge(R"({"character": "1"})"); }), "preset: text for a number accepted");
}

int main() {
    testRegistryListsEveryComponent();
    testBadConfigIsAnError();

    const int N = 48000 * 3;
    auto x = testSignal(N, 1);
    const std::vector<Variant> variants = allVariants();
    for (const auto& variant : variants) {
        const osl::Config cfg = variant.config();
        // 1) block-size invariance
        FV refL, refR;
        {
            osl::Limiter lim;
            lim.prepare(48000, 4096, cfg);
            render(lim, x, 4096, refL, refR);
        }
        for (int bs : {1, 7, 64, 333, 1024}) {
            osl::Limiter lim;
            lim.prepare(48000, 4096, cfg);
            FV L, R;
            render(lim, x, bs, L, R);
            double md = 0;
            for (int i = 0; i < N; ++i)
                md = std::max(md, static_cast<double>(std::abs(L[i] - refL[i]) + std::abs(R[i] - refR[i])));
            CHECK(md == 0.0, ("block-size invariance " + variant.name + " bs=" + std::to_string(bs)).c_str());
        }
        // 2) zero allocations on the audio path, incl. live parameter changes
        osl::Limiter lim;
        lim.prepare(48000, 512, cfg);
        FV L(512), R(512);
        gAllocs = 0;
        gCount = true;
        for (int b = 0; b < 200; ++b) {
            for (int i = 0; i < 512; ++i) {
                L[i] = x[2 * ((b * 512 + i) % N)];
                R[i] = x[2 * ((b * 512 + i) % N) + 1];
            }
            if (b % 10 == 0) {
                lim.setCharacter((b % 30) / 30.0);
                lim.setInputGainDb(b % 7);
                lim.setCeilingDb(-0.6 - 0.1 * (b % 3));
                lim.setSlotParam("linker", "min", (b % 20) / 20.0);
            }
            lim.process(L.data(), R.data(), 512);
        }
        gCount = false;
        CHECK(gAllocs == 0,
              (std::string("allocations on audio thread: ") + std::to_string(gAllocs.load()) + " " + variant.name)
                  .c_str());
    }
    // 3) ceiling + finiteness under heavy random automation
    {
        osl::Config cfg;
        osl::Limiter lim;
        lim.prepare(48000, 256, cfg);
        std::mt19937 rng(3);
        std::uniform_real_distribution<double> u(0, 1);
        FV L(N), R(N);
        for (int i = 0; i < N; ++i) {
            L[i] = x[2 * i];
            R[i] = x[2 * i + 1];
        }
        for (int s = 0; s < N; s += 256) {
            lim.setCharacter(u(rng));
            lim.setInputGainDb(12 * u(rng));
            lim.process(&L[s], &R[s], std::min(256, N - s));
        }
        bool finite = true;
        for (int i = 0; i < N; ++i)
            finite &= std::isfinite(L[i]) && std::isfinite(R[i]);
        CHECK(finite, "non-finite output under automation");
        double tp = tpEstimate(L, R);
        std::printf("automation fuzz: TP estimate %.3f dBTP\n", tp);
        CHECK(tp <= -0.6 + 0.01, "ceiling under automation");
    }
    // 4) hostile input (#12): NaN/inf bursts, DC, an over-full-scale square, denormals, silence.
    //    Output stays finite, the sample peak stays under the ceiling, and audio recovers after a burst.
    for (const auto& variant : variants) {
        const osl::Config cfg = variant.config();
        osl::Limiter lim;
        lim.prepare(48000, 512, cfg);
        struct Seg {
            const char* name;
            int blocks;
            float (*gen)(long);
        };
        const Seg segs[] = {
            {"music", 40,
             [](long i) {
                 return float(1.8 * std::sin(2 * 3.141592653589793 * 55 * static_cast<double>(i) / 48000.0));
             }},
            {"NaN burst", 1,
             [](long i) {
                 return i < 64 ? std::numeric_limits<float>::quiet_NaN() : 0.1f;
             }},
            {"music after NaN", 40,
             [](long i) {
                 return float(1.8 * std::sin(2 * 3.141592653589793 * 55 * static_cast<double>(i) / 48000.0));
             }},
            {"inf burst", 1,
             [](long i) {
                 return i % 2 ? std::numeric_limits<float>::infinity() : -std::numeric_limits<float>::infinity();
             }},
            {"music after inf", 40,
             [](long i) {
                 return float(1.8 * std::sin(2 * 3.141592653589793 * 55 * static_cast<double>(i) / 48000.0));
             }},
            {"DC +6 dBFS", 40,
             [](long) {
                 return 2.0f;
             }},
            {"square +12 dBFS", 40,
             [](long i) {
                 return (i / 24) % 2 ? 4.0f : -4.0f;
             }},
            {"denormals", 40,
             [](long i) {
                 return (i % 2 ? 1.0f : -1.0f) * 1e-41f;
             }},
            {"silence", 40,
             [](long) {
                 return 0.0f;
             }},
        };
        FV L(512), R(512);
        for (auto& sg : segs) {
            bool finite = true;
            double pk = 0, tail = 0;
            for (int b = 0; b < sg.blocks; ++b) {
                for (int i = 0; i < 512; ++i)
                    L[i] = R[i] = sg.gen(static_cast<long>(b) * 512 + i);
                lim.process(L.data(), R.data(), 512);
                for (int i = 0; i < 512; ++i) {
                    finite &= std::isfinite(L[i]) && std::isfinite(R[i]);
                    pk = std::max(pk, static_cast<double>(std::max(std::abs(L[i]), std::abs(R[i]))));
                    if (b == sg.blocks - 1)
                        tail = std::max(tail, static_cast<double>(std::abs(L[i])));
                }
            }
            const std::string tag = variant.name + ": " + sg.name;
            CHECK(finite, ("non-finite output, " + tag).c_str());
            if (variant.holdsCeiling())
                CHECK(20 * std::log10(pk + 1e-30) <= -0.6 + 1e-4, ("sample peak over the ceiling, " + tag).c_str());
            if (std::string(sg.name).rfind("music after", 0) == 0)
                CHECK(20 * std::log10(tail + 1e-30) > -3.0, ("audio did not recover, " + tag).c_str());
        }
    }
    // 5) sample rates (#12): reported latency equals the measured delay of a sub-threshold click, and
    //    the ceiling holds on the engine's own TP estimate (designed at 48 kHz; conservative above).
    for (double fs : {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}) {
        for (const char* t : {"tp.type=lookahead_hann", "detector.type=true_peak", "tp.type=softclip_os"}) {
            osl::Config cfg;
            cfg.set(t);
            cfg.linker.v["min"] = 0.5;
            osl::Limiter lim;
            lim.prepare(fs, 1024, cfg);
            const int n = static_cast<int>(fs * 0.2);
            FV L(n, 0.0f), R(n, 0.0f);
            L[100] = R[100] = 0.25f;  // -12 dBFS: below threshold
            for (int s = 0; s < n; s += 1024)
                lim.process(&L[s], &R[s], std::min(1024, n - s));
            int at = 0;
            for (int i = 0; i < n; ++i)
                if (std::abs(L[i]) > std::abs(L[at]))
                    at = i;
            const std::string tag = std::string(t) + " @ " + std::to_string(static_cast<int>(fs));
            CHECK(at - 100 == lim.latency(), ("latency reported " + std::to_string(lim.latency()) + " measured " +
                                              std::to_string(at - 100) + ", " + tag)
                                                 .c_str());
            // ceiling on loud material at this rate
            osl::Limiter loud;
            loud.prepare(fs, 1024, cfg);
            const int m = static_cast<int>(fs * 2);
            FV A(m), B(m);
            std::mt19937 rng(5);
            std::normal_distribution<float> nd(0, 0.5f);
            for (int i = 0; i < m; ++i) {
                float v = float(1.5 * std::sin(2 * 3.141592653589793 * 50 * i / fs)) + nd(rng);
                A[i] = v;
                B[i] = 0.8f * v + nd(rng);
            }
            for (int s = 0; s < m; s += 1024)
                loud.process(&A[s], &B[s], std::min(1024, m - s));
            double sp = 0;
            for (int i = 0; i < m; ++i)
                sp = std::max(sp, static_cast<double>(std::max(std::abs(A[i]), std::abs(B[i]))));
            CHECK(20 * std::log10(sp) <= -0.6 + 1e-4, ("sample peak over the ceiling, " + tag).c_str());
            CHECK(tpEstimate(A, B) <= -0.6 + 0.01, ("TP estimate over the ceiling, " + tag).c_str());
        }
    }
    // 6) the default TP FIR is the one designed for the session rate (#42); tp.fir=0 keeps the 48 kHz one.
    for (const auto& [fs, def, old] : {std::tuple{44100.0, 41, 33}, {48000.0, 35, 35}, {96000.0, 59, 59}}) {
        for (bool perRate : {true, false}) {
            osl::Config cfg;
            if (!perRate)
                cfg.set("tp.fir=0");
            osl::Limiter lim;
            lim.prepare(fs, 1024, cfg);
            CHECK(lim.latency() == (perRate ? def : old),
                  ("TP FIR latency " + std::to_string(lim.latency()) + " @ " + std::to_string(static_cast<int>(fs)) +
                   (perRate ? ", default" : ", fir=0"))
                      .c_str());
        }
    }
    std::printf(failures ? "%d FAILURES\n" : "all C++ tests passed\n", failures);
    return failures ? 1 : 0;
}
