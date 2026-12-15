// C++ engine tests: block-size invariance, zero allocation on the audio path, live-parameter
// safety, ceiling under automation. Build+run: see cpp/CMakeLists.txt (target osl_tests).
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <random>

#include "osl/Limiter.h"

static std::atomic<long> gAllocs{0};
static std::atomic<bool> gCount{false};
void* operator new(std::size_t n) { if (gCount) ++gAllocs; if (void* p = std::malloc(n)) return p; throw std::bad_alloc(); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

static int failures = 0;
#define CHECK(c, msg) do { if (!(c)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } } while (0)

static std::vector<float> testSignal(int n, unsigned seed) {
    std::mt19937 rng(seed); std::normal_distribution<float> nd(0, 0.35f);
    std::vector<float> x(2 * n);
    for (int i = 0; i < n; ++i) {
        float kick = (i % 24000 < 2000) ? 1.6f * std::sin(2 * 3.14159f * 50 * i / 48000.f) : 0.f;
        float s = 0.9f * std::sin(2 * 3.14159f * 41 * i / 48000.f) + kick;
        x[2 * i] = s + nd(rng); x[2 * i + 1] = 0.9f * s + nd(rng);
    }
    return x;
}

static void render(osl::Limiter& lim, std::vector<float> x, int block, std::vector<float>& outL, std::vector<float>& outR) {
    int n = static_cast<int>(x.size() / 2);
    outL.resize(n); outR.resize(n);
    for (int i = 0; i < n; ++i) { outL[i] = x[2 * i]; outR[i] = x[2 * i + 1]; }
    for (int s = 0; s < n; s += block) lim.process(&outL[s], &outR[s], std::min(block, n - s));
}

static double tpEstimate(const std::vector<float>& L, const std::vector<float>& R) {
    // conservative check using the engine's own interpolator (independent meter lives in Python tests)
    double m = 0; const int P = osl::tpfir::kTaps / osl::tpfir::kOS;
    for (size_t n = P; n < L.size(); ++n)
        for (int k = 0; k < osl::tpfir::kOS; ++k) {
            double a = 0, b = 0;
            for (int j = 0; j < P; ++j) { a += osl::tpfir::kH[k + 4 * j] * L[n - j]; b += osl::tpfir::kH[k + 4 * j] * R[n - j]; }
            m = std::max({m, std::abs(a), std::abs(b)});
        }
    return 20 * std::log10(m);
}

int main() {
    const int N = 48000 * 3;
    auto x = testSignal(N, 1);
    const char* combos[][2] = {{"smoother.type", "cascade"}, {"smoother.type", "slew_jerk"}, {"smoother.type", "smoothstep"},
                               {"release.type", "crest"}, {"release.type", "one_pole"}, {"detector.type", "slope_predict"},
                               {"window.type", "fixed"}, {"linker.type", "dual_mono"}, {"window.type", "note"},
                               {"detector.type", "bass_aware"}, {"detector.type", "true_peak"}, {"detector.align", "false"},
                               {"tp.type", "hard_clip"}, {"tp.type", "softclip_os"}};
    for (auto& kv : combos) {
        osl::Config cfg;
        if (std::string(kv[0]) == "detector.align") cfg.set("detector.type=true_peak");   // align=false variant
        cfg.set(std::string(kv[0]) + "=" + kv[1]); cfg.linker.v["min"] = 0.5;
        // 1) block-size invariance
        std::vector<float> refL, refR;
        { osl::Limiter lim; lim.prepare(48000, 4096, cfg); render(lim, x, 4096, refL, refR); }
        for (int bs : {1, 7, 64, 333, 1024}) {
            osl::Limiter lim; lim.prepare(48000, 4096, cfg);
            std::vector<float> L, R; render(lim, x, bs, L, R);
            double md = 0; for (int i = 0; i < N; ++i) md = std::max<double>(md, std::abs(L[i] - refL[i]) + std::abs(R[i] - refR[i]));
            CHECK(md == 0.0, (std::string("block-size invariance ") + kv[1] + " bs=" + std::to_string(bs)).c_str());
        }
        // 2) zero allocations on the audio path, incl. live parameter changes
        osl::Limiter lim; lim.prepare(48000, 512, cfg);
        std::vector<float> L(512), R(512);
        gAllocs = 0; gCount = true;
        for (int b = 0; b < 200; ++b) {
            for (int i = 0; i < 512; ++i) { L[i] = x[2 * ((b * 512 + i) % N)]; R[i] = x[2 * ((b * 512 + i) % N) + 1]; }
            if (b % 10 == 0) { lim.setCharacter((b % 30) / 30.0); lim.setInputGainDb(b % 7); lim.setCeilingDb(-0.6 - 0.1 * (b % 3)); lim.setSlotParam("linker", "min", (b % 20) / 20.0); }
            lim.process(L.data(), R.data(), 512);
        }
        gCount = false;
        CHECK(gAllocs == 0, (std::string("allocations on audio thread: ") + std::to_string(gAllocs.load()) + " " + kv[1]).c_str());
    }
    // 3) ceiling + finiteness under heavy random automation
    {
        osl::Config cfg; osl::Limiter lim; lim.prepare(48000, 256, cfg);
        std::mt19937 rng(3); std::uniform_real_distribution<double> u(0, 1);
        std::vector<float> L(N), R(N);
        for (int i = 0; i < N; ++i) { L[i] = x[2 * i]; R[i] = x[2 * i + 1]; }
        for (int s = 0; s < N; s += 256) {
            lim.setCharacter(u(rng)); lim.setInputGainDb(12 * u(rng));
            lim.process(&L[s], &R[s], std::min(256, N - s));
        }
        bool finite = true; for (int i = 0; i < N; ++i) finite &= std::isfinite(L[i]) && std::isfinite(R[i]);
        CHECK(finite, "non-finite output under automation");
        double tp = tpEstimate(L, R);
        std::printf("automation fuzz: TP estimate %.3f dBTP\n", tp);
        CHECK(tp <= -0.6 + 0.01, "ceiling under automation");
    }
    std::printf(failures ? "%d FAILURES\n" : "all C++ tests passed\n", failures);
    return failures ? 1 : 0;
}
