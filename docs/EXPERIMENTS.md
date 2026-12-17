# Experiments from the limiter comparison (issue #21)

Four ideas from `docs/LIMITER_COMPARISON.md`, each tried on the Python reference first, as TESTING.md A4 says. Only the one that earned its place was ported: the LF path, PR #35. The rest are recorded here with their numbers so they aren't re-run blind. The scripts are in `experiments/`, and the commands are at the top of each.

**Method.** All runs use the plugin default chain (`presets/recommended.json`) on the synthetic corpus in `fixtures/corpus`, at equal output loudness, as `bench --iso` does: *drive* is the extra Input a variant needs to match the default's LUFS at Character 50 (lower is better). Punch: higher is better. gmod, sub_h3, sub_imd, smpte_imd and image wander: lower is better. These are metrics only: none of this has been listened to.

## 1. Adaptive release (FFmpeg `alimiter` `asc`): not ported

**Idea.** Keep the mean of the recent over-threshold peaks. While the gain recovers towards the reduction those peaks need, recover in proportion to the remaining distance, never slower than 1/10 of the normal rate; then release normally. The variant `release=asc` is a `one_pole` release (same Character mapping) with that slowing, implemented in dB of gain reduction. In FFmpeg's own code the branch never runs (see the comparison doc), so this implements the evident intent.

| Character | variant | drive | punch | gmod_lf | sub_h3 | image_wander |
|---|---|---|---|---|---|---|
| 50 | default (`one_pole`, 35 ms) | 0.00 | -0.371 | -26.09 | -50.1 | 0.043 |
| 50 | `crest` | **2.32** | -0.167 | -25.85 | -68.8 | 0.033 |
| 50 | `asc` (avg 100 ms) | 0.39 | -0.242 | -25.91 | -60.4 | 0.057 |
| 50 | `one_pole` 70 ms | 0.24 | -0.292 | -25.97 | -56.0 | 0.043 |
| 50 | `one_pole` 100 ms | 0.48 | -0.241 | -25.86 | -59.0 | 0.043 |
| 0 | default | -0.18 | -0.381 | -27.20 | -36.2 | 0 |
| 0 | `asc` | 0.00 | -0.337 | -26.58 | -47.1 | 0 |
| 0 | `one_pole` 100 ms | 0.19 | -0.334 | -26.45 | -48.2 | 0 |
| 100 | default | 0.16 | -0.290 | -27.05 | -85.4 | 0.043 |
| 100 | `asc` | 0.90 | -0.212 | -26.90 | -91.3 | 0.062 |
| 100 | `one_pole` 100 ms | 0.87 | -0.214 | -27.01 | -91.5 | 0.043 |

**Result.** At equal drive, `asc` is close to simply a longer release: about 1–2 dB better sub_h3 than an interpolated `one_pole`, with worse image wander. That is the "mix held down after a peak" behaviour you dislike, so it doesn't earn a slot. `crest` costs 2.3 dB of drive at Character 50, roughly six times `asc`. Variants with an averaging time of 20 or 400 ms, or a target at half the mean, moved along the same line.

## 2. Two-path LF envelope (x42-dpl): ported as an opt-in, PR #35

**Idea.** A second detector path: a one-pole low-pass at 500 Hz of each channel, the linked peak over the chain threshold, held 16 ms; the gain is the min of both paths.

| Character 50 | drive | punch | gmod_lf | sub_h3 | sub_imd | smpte_imd |
|---|---|---|---|---|---|---|
| default (`bass_aware` + `lf_tracked`) | 0.00 | -0.371 | -26.09 | -50.1 | -52.9 | -61.4 |
| **default + LF path** (`window.lf_path=1`) | 0.09 | -0.297 | -26.12 | **-64.8** | **-67.0** | -61.4 |
| `peak` detector + `lf_tracked` | 0.77 | +0.040 | -21.80 | -50.1 | -52.9 | -61.4 |
| `peak` + x42 main path (1.2 ms hold) + LF path | 0.66 | -0.082 | -22.28 | -58.7 | -59.1 | -45.5 |
| `bass_aware` + x42 main path + LF path | 0.07 | -0.302 | -26.19 | -58.7 | -59.1 | **-45.5** |
| LF path held 8 ms | 0.02 | -0.341 | -26.12 | -55.3 | -58.3 | -61.4 |
| LF path at 250 Hz | 0.04 | -0.325 | -26.04 | -60.6 | -63.0 | -61.4 |
| LF path at 1 kHz | 0.16 | -0.279 | -26.00 | -69.6 | -71.6 | -61.4 |
| LF path threshold +0.5 dB | 0.03 | -0.338 | -26.10 | -55.0 | -57.6 | -61.4 |
| `lf_tracked` `mult` 1.5 (no LF path) | 0.01 | -0.364 | -26.09 | -66.2 | -70.0 | -79.1 |

At Character 0, the LF path takes sub_h3 from -36.2 to -55.4 for +0.07 dB of drive; `mult` 1.5 there only reaches -37.9. At Character 100 nothing changes sub_h3 (-85.4 already).

**Result.** Replacing `lf_tracked` with x42's short main path makes SMPTE IMD 16 dB worse, so the LF path goes *alongside* `lf_tracked`. Settings trade drive for sub_h3 along one line; 500 Hz / 16 ms (x42's values) is a reasonable middle. Also worth a listen at Character 50: `lf_tracked` `mult` 1.5. It's an existing parameter, and on these metrics it beats the LF path there.

## 3. Sample-peak backstop clip after the TP stage (FFmpeg): not ported

Across **990 renders** of the default chain, no output sample exceeded the ceiling: 6 sample rates × 11 signals × Input 0/6/12/18/24 dB × Character 0/50/100, C++ engine, `experiments/rates_grid.py`. The worst sample peak is -0.650 dBFS, which is the ceiling minus `guard_db`. Hostile input (NaN, inf, full-scale square) is already covered by `osl_tests` §4. A backstop would never engage with the default sound, so it would add nothing. It could still matter for `tp.type=none`, which has no ceiling by design.

## 4. TP oversampling by sample rate (libebur128): measured, not ported

**C++ engine, default chain, worst 16x true peak over the grid above:**

| rate | worst 16x TP | margin | realtime (mix_edm, +12 dB) | TP stage share of CPU |
|---|---|---|---|---|
| 44.1 kHz | **-0.566** | **-0.034 dB (9/165 over)** | x76 | 63 % |
| 48 kHz | -0.626 | 0.026 dB | x70 | 63 % |
| 88.2 kHz | -0.645 | 0.045 dB | x34 | 68 % |
| 96 kHz | -0.646 | 0.046 dB | x31 | 67 % |
| 176.4 kHz | -0.650 | 0.050 dB | x14 | 73 % |
| 192 kHz | -0.650 | 0.050 dB | x13 | 73 % |

**44.1 kHz goes over the ceiling** (issue #37). The TP FIR is designed at 48 kHz × 4 (flat to 20 kHz), so at 44.1 kHz it is flat only to 18.4 kHz, and the HF guard (corner 19 kHz) doesn't cover the gap. On mix_edm it misses by up to 0.034 dB, at the same hat transient as #1. Measured fixes at 44.1 kHz (165 points each):

| setting | worst 16x TP | over | loudness vs default: mixes worst / hats mean |
|---|---|---|---|
| default (`hf_hz` 19000) | -0.566 | 9 | |
| `tp.hf_guard_db` 3.0 | -0.593 | 9 | -0.001 / -0.071 LU |
| `tp.hf_hz` 18000 | -0.592 | 9 | -0.001 / -0.072 LU |
| **`tp.hf_hz` 17000** | **-0.607** | **0** | **-0.002 / -0.134 LU** |
| `hf_hz` scaled by fs / 48000 at every rate | -0.600 at 44.1 kHz, but -0.547 at 88.2 and -0.565 at 96 kHz | | rejected |

**Adopted:** the 17 kHz corner below 48 kHz is now the default (`tp.hf_hz` 0 = automatic: 19 kHz from 48 kHz up). The first table on this page was measured before that change; the 44.1 kHz row is now -0.607 dBTP, 0/165 over. A TP FIR designed per sample rate is still the principled follow-up.

**Oversampling by rate (Python, `experiments/tp_rates.py`, Input 0/12/24 × Character 0/50/100).** Each choice keeps the detector grid at ≥ 176.4 kHz. 2x at 88.2/96 kHz uses a 16-tap FIR: flat to 20 kHz within 0.002 dB, images down at least 78 dB.

| rate | detector | multiply-adds per sample | worst 16x TP | over | loudness vs 4x |
|---|---|---|---|---|---|
| 88.2 kHz | 4x, 96 taps (shipped) | 192 | -0.645 | 0/99 | |
| 88.2 kHz | 2x, 16 taps | 32 | -0.644 | 0/99 | +0.003 LU mean |
| 96 kHz | 4x, 96 taps (shipped) | 192 | -0.646 | 0/99 | |
| 96 kHz | 2x, 16 taps | 32 | -0.647 | 0/99 | +0.002 LU mean |
| 176.4 kHz | 1x (sample peak) | 2 | -0.605 | 0/99 | +0.005 LU mean |
| 192 kHz | 1x (sample peak) | 2 | **-0.562** | **2/99** | +0.004 LU mean |

**Result.** 2x at 88.2–192 kHz keeps the margin and cuts the detector's arithmetic six-fold. The detector is most of the TP stage, which is about two thirds of the chain, so at 96 kHz the chain would very roughly double in speed (estimated, not measured). No oversampling at ≥ 176.4 kHz, as libebur128 does, fails at 192 kHz. Not ported tonight: it only helps sessions at ≥ 88.2 kHz, and it needs a second generated FIR table (TESTING.md D, "TP FIR table per sample rate"). That table is also the principled fix for 44.1 kHz: a FIR designed at the session rate, flat to 20 kHz.

**Caveat.** These rates come from resampling the 48 kHz corpus, so there is no content above 24 kHz. Real 96 kHz recordings can have ultrasonic energy, which the 2x FIR would treat differently.
