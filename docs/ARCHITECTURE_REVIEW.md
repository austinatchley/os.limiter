# DSP architecture review (issue #12)

This review answers "is the DSP code well structured, and how do we know?" Each point cites the code and, where possible, the check that now guards it.

## How we know: the checks

| Check | Where | Status |
|---|---|---|
| Python reference vs C++ engine, every component | `tests/test_parity.py` | nulls below -100 dB (typically -150) |
| Block-size invariance (1 to 4096), every variant | `cpp/tests/test_core.cpp` §1 | bit-exact |
| Zero heap allocation on the audio path, including live parameter changes | `test_core.cpp` §2 | 0 allocations |
| Ceiling and finiteness under random automation | `test_core.cpp` §3 | -0.77 dBTP |
| **Hostile input**: NaN/inf bursts, DC +6 dBFS, square +12 dBFS, denormals, silence | `test_core.cpp` §4, `test_properties.py` | new; found and fixed the NaN bug below |
| **Sample rates** 44.1 to 192 kHz: reported latency = measured delay; ceiling holds | `test_core.cpp` §5 | new; passes |
| **AddressSanitizer + UBSan**: `osl_tests` and every component variant on a corpus mix | `.github/workflows/quality.yml` | new; found and fixed one UB |
| **Strict warnings as errors** (GCC `-Wall -Wextra -Wconversion -Wshadow -Wdouble-promotion`) | `-DOSL_WERROR=ON`, quality workflow | new; 18 warnings fixed, none changed output |
| 16x true peak <= ceiling on the corpus grid | `tests/test_ceiling_corpus.py` (#1) | |
| Plugin vs engine parity, pluginval strictness 10 | `tests/test_plugin.py`, CI | |

## Bugs these checks found

1. **One NaN or inf from upstream silenced the limiter for good.** All lookahead variants output NaN, and `softclip_os` output zeros, until the next reset. Every recursive state (release, smoother, filters) absorbed the NaN. Fix: `Limiter::process` and `Chain.process` treat non-finite input samples as silence. Finite input is untouched; parity is bit-identical.
2. **Undefined behaviour in the 24-bit WAV reader**: a left shift of a negative value, which UBSan reports on every corpus read. Fixed: the reader from #18 builds samples without shifting negative values.
3. **`softclip_os` (non-default) exceeds the ceiling at sample peak** on loud noisy material: +0.70 to +0.94 dBFS against a -0.6 ceiling at every rate tested. The downsampling filter rings after the clip. The default TP stage (`lookahead_hann`) was never affected. Fixed (#25): the clip is now followed by the `lookahead_hann` stage, so latency is 55 samples at 48 kHz instead of 20.
4. **C++20-only construct**: a lambda captured structured bindings (`Analysis.h`). It compiled with GCC and MSVC, but clang flags it in C++17 mode. Fixed.

## Structure

**Component interface.** Each slot (detector, linker, window, release, smoother, tp) is a set of structs with the same shape:
- `prepare(fs, maxBlock, character, SlotConfig)` allocates;
- `configure(...)` is RT-safe and recomputes coefficients only;
- `reset()`, `latency()` and `process(Block&)` complete the set.

The TP stage is per-sample: `double process(double& l, double& r, ceilingDb)`. Slots are held in `std::variant` and dispatched with `std::visit` once per block per slot. That cost is negligible next to the per-sample work, and it keeps every component monomorphic and inlinable. This shape is what makes the zero-allocation and block-invariance tests possible to state for all variants at once.

**State and reset.** Every component owns its state and resets it in `reset()`. Start-up behaviour is part of the parity tests: `probe_sub41` has LF from the first sample, and #2 / `window.sign_start` covers the one start-up dependence found so far.

**Latency.** `Limiter::latency()` is the detector's plus the TP stage's. It is fixed at `prepare`: the lookahead length is not live-configurable, by design. Section 5 of the tests measures it at six sample rates. The plugin reports it again when a dev switch rebuilds the engine (#9).

**Live parameters.**
- Input gain is smoothed per sample inside `Limiter::process`.
- Ceiling is applied per block.
- Character and link call `configure` on the existing components: no allocation, checked in §2.
- Structural changes (component type) build a new engine on the message thread. The audio thread swaps it in through an atomic pointer and never frees: a timer on the message thread deletes the retired engine.

**One source of truth for coefficients.** `TpFir.h` is generated from `oslimiter/tpfir.py`. The Python reference and the C++ engine are kept equal by the parity tests, not by sharing code.

## CPU

`osl_render` on mix_edm (8 s, stereo 48 kHz, +12 dB), best of 3, single core, including file I/O:

| variant | realtime factor |
|---|---|
| default | x52 |
| `tp.type=none` | x145 |
| `tp.type=hard_clip` | x116 |
| `tp.type=softclip_os` | x23 |
| `detector.type=true_peak` | x27 |
| other stage-1 variants | x48 to x56 |

The default TP stage is about 64 % of the engine's CPU. Per sample it runs:
- 2 x 4 polyphase FIR phases of 24 taps;
- a 24-tap Hann FIR on the gain;
- the HF-guard biquads;
- one `std::pow` per channel in `Limiter::process` to turn stage-1 GR into a gain.

That is cheap enough at about 2 % of a core. If it ever matters, the `pow` can move to the gain domain (stage 1 could output linear gain). That changes bits, so it needs a parity re-baseline.

## Recommendations (not done here)

- RealtimeSanitizer (`-fsanitize=realtime`, clang 20+): mark `Limiter::process` `[[clang::nonblocking]]`. The container has clang 18, so this needs a CI image with clang 20. The allocation-counting test already covers the main risk.
- clang's `-Wsign-conversion` (implied by its `-Wconversion`) flags every `int` container index, about 40 lines. It is worth doing only alongside a move to `size_t` loop indices.
- Sample-rate-dependent TP oversampling, as in libebur128 (see `docs/LIMITER_COMPARISON.md`, #21).
