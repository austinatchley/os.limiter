# Experiments from the limiter comparison (issue #21)

Four ideas from `docs/LIMITER_COMPARISON.md`, each tried on the Python reference first (the rule then). Only the one that earned its place was ported: the LF path, PR #35. The rest are recorded here with their numbers so they aren't re-run blind. The scripts were in `experiments/`, with the commands at the top of each; they ran on the Python reference, which is retired, so they are in git history only (commit bd77b84 and before).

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

Across **990 renders** of the default chain, no output sample exceeded the ceiling: 6 sample rates × 11 signals × Input 0/6/12/18/24 dB × Character 0/50/100, C++ engine, `experiments/rates_grid.py`. The worst sample peak is -0.650 dBFS, which is the ceiling minus `guard_db`. Hostile input (NaN, inf, full-scale square) is already covered by `osl_tests` (`test_ceiling.cpp`). A backstop would never engage with the default sound, so it would add nothing. It could still matter for `tp.type=none`, which has no ceiling by design.

## 4. TP oversampling by sample rate (libebur128): measured, adopted with a wider FIR (#42)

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

### #42: a TP FIR designed per sample rate (`tp.fir=1`): now the default

`tools/tpfir.py` designs a table, `TpFir.h` carries it, and `lookahead_hann` picks the design for the session rate in `prepare()`. `tp.fir=0` uses the 48 kHz design at every rate, as before; rates without their own design also use it.

| rate | design | flat to | ripple | images | multiply-adds per sample (stereo) |
|---|---|---|---|---|---|
| 44.1 kHz | 4x, 160 taps | 20 kHz | 0.0045 dB | ≤ −66 dB | 320 (was 192) |
| 48 kHz | 4x, 96 taps, unchanged | 20 kHz | 0.003 dB | ≤ −69 dB | 192 |
| 88.2–192 kHz | 2x, 48 taps | 20/48 of the rate (36.75 kHz at 88.2) | 0.0031 dB | ≤ −68 dB | 96 (was 192) |

At 44.1 kHz the 48 kHz design is 0.64 dB down at 20 kHz. With a FIR flat to 20 kHz the HF guard keeps its 19 kHz corner there (17 kHz is only needed for the 48 kHz design).

**The first 2x design went over the ceiling and was replaced.** It had 16 taps and was flat only to 20 kHz. The grid that cleared it was the 48 kHz corpus resampled, with nothing above 24 kHz (the caveat above). When it was made the default, the C++ test on full-band noise failed, and the 16x reference meter confirmed it. White noise, with and without a 50 Hz sine, 3 seeds, Input +6/+18, Character 50, worst 16x true peak:

| detector | multiply-adds | 88.2 kHz | 96 kHz | 176.4 kHz | 192 kHz | over (with 0.3–0.45 fs tones) |
|---|---|---|---|---|---|---|
| 4x 96 (`fir=0`) | 192 | −1.044 | −0.998 | −1.045 | −1.149 | 0/176 |
| 2x 16, flat to 20 kHz (first design) | 32 | **−0.280** | **−0.255** | **−0.189** | **−0.300** | 34/176 |
| 2x 32, flat to 0.375 fs | 64 | −0.747 | −0.725 | **−0.573** | −0.738 | 2/176 |
| 4x 48, flat to 0.333 fs | 96 | **−0.552** | **−0.539** | **−0.432** | **−0.506** | 8/176 |
| 4x 64, flat to 0.375 fs | 128 | −0.820 | −0.824 | −0.646 | −0.820 | 0/176 |
| **2x 48, flat to 0.417 fs (adopted)** | 96 | −0.980 | −0.892 | −0.933 | −1.060 | 0/176 |

How far the FIR is flat matters more than how many points it computes. `tests/test_ceiling_corpus.py` now runs full-band noise at every rate; four of its six rates fail with the first design.

C++ engine, plugin default chain, `python tools/rates_grid.py --variant fir48k=tp.fir=0 --variant default=` (11 signals × Input 0/6/12/18/24 × Character 0/50/100 = 165 points per row), worst 16x true peak; realtime on mix_edm at +12 dB, best of 7, single core:

| rate | `tp.fir` | worst 16x TP | over | loudness vs `fir=0`: mean / worst | realtime | latency |
|---|---|---|---|---|---|---|
| 44.1 kHz | 0 | −0.643 | 0/165 | | x44 | 33 |
| 44.1 kHz | 1 | −0.640 | 0/165 | +0.010 / +0.158 LU | x34 | 41 |
| 48 kHz | 0 = 1 | −0.643 | 0/165 | identical | x40 | 35 |
| 88.2 kHz | 0 | −0.646 | 0/165 | | x21 | 55 |
| 88.2 kHz | 1 | −0.647 | 0/165 | +0.0001 / −0.002 LU | x26 | 55 |
| 96 kHz | 0 | −0.647 | 0/165 | | x19 | 59 |
| 96 kHz | 1 | −0.648 | 0/165 | +0.0001 / −0.002 LU | x24 | 59 |
| 176.4 kHz | 0 | −0.650 | 0/165 | | x9 | 99 |
| 176.4 kHz | 1 | −0.648 | 0/165 | +0.0001 / −0.003 LU | x11 | 99 |
| 192 kHz | 0 | −0.650 | 0/165 | | x8 | 107 |
| 192 kHz | 1 | −0.648 | 0/165 | +0.0001 / −0.002 LU | x9 | 107 |

At 44.1 kHz the loudness comes from the HF corner, not the FIR, and the FIR is what makes the 19 kHz corner safe:

| 44.1 kHz | worst 16x TP | loudness vs `fir=0`: mean / worst |
|---|---|---|
| `fir=0` (corner 17 kHz) | −0.643 | |
| `fir=1` (corner 19 kHz) | −0.640 | +0.010 / +0.158 LU |
| `fir=1`, `hf_hz=17000` | −0.641 | −0.003 / −0.058 LU |
| `fir=0`, `hf_hz=19000` | −0.615 | +0.014 / +0.218 LU |

**How different it sounds at 44.1 kHz** (loudness matched, the most affected setting of each clip): the difference is −34 dB relative to the music on hats, −50 on snare, −52 on vocal, −61 on mix_edm and −63 on mix_acoustic.

**Result.** Adopted as the default by Austin, December 2026, after 44.1 kHz listening renders were made. 48 kHz is unchanged. 44.1 kHz costs about 23 % of the engine's speed and 8 samples of latency (41, 0.93 ms); from 88.2 kHz up the engine runs 1.1–1.3x faster at the same latency.

## 5. True-peak overs on pure tones at fs/4 and fs/6 (issue #44): interpolation adopted

The 4x detector reads between-point peaks low by up to 20·log10(cos(π f / 4 fs)): 0.17 dB at fs/4 and 0.075 dB at fs/6. The 0.05 dB guard doesn't cover that, so steady sines at those frequencies, at the worst phase, end up to 0.09 dB over the ceiling. Music doesn't trigger it: the corpus grid below has 0 overs at the default. `experiments/issue44.py` compares three fixes (Python; the default row matches the C++ engine exactly).

**Tone grid** (16x true peak of the output, ceiling -0.6 dBTP, 84 tones and phases per rate):

| variant | 44.1 kHz worst / over | 48 kHz worst / over | 96 kHz worst / over |
|---|---|---|---|
| default | -0.525 / 12 | -0.508 / 12 | -0.730 / 0 |
| `tp.guard_db` 0.2 | -0.675 / 0 | -0.658 / 0 | -0.880 / 0 |
| parabolic interpolation at 4x local maxima | -0.647 / 0 | -0.645 / 0 | -0.731 / 0 |
| 8x detector (192-tap FIR) | -0.631 / 0 | -0.629 / 0 | -0.730 / 0 |

**Corpus grid** (11 signals × Input 0/6/12/18/24 × Character 0/50/100 = 165 points per rate):

| variant | 48 kHz worst / over | 44.1 kHz worst / over | loudness vs default, mixes mean / worst | null vs default, mixes |
|---|---|---|---|---|
| default | -0.626 / 0 | -0.607 / 0 | | |
| `tp.guard_db` 0.2 | -0.776 / 0 | -0.756 / 0 | -0.026 / -0.067 LU | -39 dB |
| interpolation | -0.643 / 0 | -0.643 / 0 | -0.000 / -0.001 LU | -68 dB |
| 8x | -0.645 / 0 | -0.642 / 0 | -0.001 / -0.003 LU | -64 dB |

**Detector cost per input sample, both channels:** 192 multiply-adds for the default and for guard 0.2. Interpolation adds one compare per 4x point and, at local maxima (about two per cycle), roughly 6 flops and a divide. 8x needs 384 multiply-adds.

**Result.** All three fix the tones. Guard 0.2 costs up to 0.07 LU of loudness on every signal, to fix an edge case that music doesn't hit. 8x doubles the detector's cost. Interpolation fixes the tones for almost no CPU, and on music it is effectively inaudible (it nulls against the default to -68 dB). It also lifts the 44.1 kHz corpus margin from -0.607 to -0.643. It is the candidate to port, but it changes the default output slightly, so it's Austin's call. Standalone error of the detectors at 48 kHz, -6 dB sines, worst phase: 4x -0.175 dB at 12 kHz and -0.081 at 8 kHz; interpolation -0.012 and -0.009; 8x -0.047 and -0.025.

**Adopted (Austin), as `tp.interp` 1, the default.** The ported detector differs from the experiment's in one way. It takes, for every 4x point, the largest value of the parabola within half a step either side, instead of refining only local maxima. A local-maximum test flips on rounding wherever neighbouring points tie, as they do exactly on a tone at fs/4, and the estimate then jumps. The continuous form agrees at true peaks. It also lifts half-points on steep slopes slightly, so it moves the output a little more than the experiment did. C++ engine, plugin default, `tp.interp` 1 vs 0:

| grid | worst 16x TP / over (interp 0 → 1) | loudness, mixes mean / worst | loudness, all signals worst | null vs interp 0, mixes / all |
|---|---|---|---|---|
| tones, 44.1 / 48 / 96 kHz | -0.525 / 12 → -0.647 / 0; -0.508 / 12 → -0.645 / 0; -0.730 / 0 → -0.732 / 0 | | | |
| corpus, 48 kHz | -0.626 → -0.643, 0/165 both | -0.0015 / -0.0039 LU | -0.056 LU (src_hats; hats mean -0.034) | -56 / -39 dB |
| corpus, 44.1 kHz | -0.607 → -0.643, 0/165 both | -0.0016 / -0.0042 LU | -0.058 LU (src_hats) | -56 / -39 dB |

## 6. Main-stage lookahead (gain-path audit): measured, rejected

The main stage has no lookahead. Attack is instant in the release stage, but the order-3 smoother lags by about order × tau (1.3 ms at Character 50), so the onset of each transient is left to the TP stage's 0.5 ms Hann window. `experiments/gain_path.py` adds an opt-in smoother `cascade_lookahead` that advances the smoother's output by `lead_ms`, and compares it with removing the smoother. Equal output loudness, `--iso`. Punch: higher is better. gmod, sub_h3 and IMD: lower is better.

Character 50:

| variant | drive | punch | gmod_lf | gmod_hf | sub_h3 | smpte_imd | TP stage active % | worst 16x TP |
|---|---|---|---|---|---|---|---|---|
| default | 0 | -0.371 | -26.1 | -40.2 | -50.1 | -61.4 | 2.48 | -0.633 |
| lookahead = smoother delay (1.3 ms) | 0 | -0.374 | -25.4 | -44.1 | -50.7 | -61.4 | 2.11 | -0.632 |
| lookahead 2x (2.6 ms) | +0.001 | -0.380 | -25.1 | -48.4 | -52.4 | -61.4 | 2.03 | -0.633 |
| no smoother (instant attack) | 0 | -0.390 | -25.5 | -39.8 | -49.4 | -59.9 | 2.04 | -0.637 |

Largest TP-stage gain reduction (dB), Character 50: src_kick 1.79 → 0.37 (1.3 ms) → 0 (2.6 ms); mix_edm 2.17 → 1.51 → 1.14; src_snare 2.37 → 1.77 → 1.47. src_hats stays at 3.1–3.6 dB in every variant: that is the detector's `raise_db` on HF-dominant material (by design), not attack timing. At Character 0 the lookahead only changes kick and bass; every other signal is identical.

**Result.** Lookahead moves transient work from the 0.5 ms TP window back to the main stage. HF gain modulation drops by 4–8 dB and the kick no longer needs the TP stage at all, at no cost in loudness. Punch drops slightly (-0.371 → -0.380 at 2.6 ms), because the gain now starts falling before the transient. **Rejected (Austin): a zero-lookahead main stage is the point of the AL-1 strategy**, so the only lookahead stays in the TP stage. The numbers are kept as a measure of how much transient work that stage does by design. Removing the smoother is worse on IMD and HF modulation and is rejected too.

## 7. Adaptive attack (AL-1 "speed it up ... no overs", DESIGN.md §5.1): measured, not ported

The AL-1 developer describes attack and release times that adapt, tightening to avoid overs, with no lookahead. `experiments/adaptive_attack.py` tests that idea inside the zero-lookahead rule. `cascade_adaptive` keeps the default 3-pole cascade, but shortens its time constant while its output lags the GR it is following: tau' = tau / (1 + max(0, lag - margin) / scale), with lag in dB. It is continuous in the lag, causal, and adds no latency. With a lag below the margin, and on every release, it is exactly the default (bit-identical with an infinite margin). Equal output loudness (`--iso`). Punch: higher is better. gmod, sub_h3 and IMD: lower is better.

Character 50:

| variant | drive | punch | gmod_lf | gmod_hf | smpte_imd | TP stage active % | kick TP GR max |
|---|---|---|---|---|---|---|---|
| default | 0 | -0.371 | -26.1 | -40.2 | -61.4 | 2.48 | 1.79 dB |
| adaptive, margin 1, scale 1 dB | 0 | -0.371 | -26.1 | -40.2 | -61.4 | 2.48 | 1.61 |
| adaptive, margin 0.5, scale 0.5 | 0 | -0.372 | -25.9 | -40.7 | -61.4 | 2.47 | 1.49 |
| adaptive, margin 0.25, scale 0.25 | 0 | -0.373 | -25.6 | -40.6 | -61.4 | 2.44 | 1.21 |
| adaptive, margin 0, scale 2 | 0 | -0.372 | -25.9 | -40.4 | -61.4 | 2.46 | 1.55 |
| no smoother (instant attack) | 0 | -0.390 | -25.5 | -39.8 | -59.9 | 2.04 | 0 |

- **Character 0:** the adaptive variants are within 0.35 dB of the default on every column; only kick and bass change in the TP stage.
- **Character 100:** they are slightly worse than the default across the board: drive +0.01 to +0.03 dB, punch down to -0.309 from -0.290, gmod_lf up to +0.7 dB.

**Where the TP stage's work comes from.** With instant attack (no smoother at all), mixes, piano, pad and snare still take 1–2 dB in the TP stage, and hats 3.1 dB. So most of that work isn't smoother lag. The `bass_aware` detector raises the main stage's threshold by `raise_db` (2.5 dB at Character 0, 1.3 dB from Character 50 up) whenever bass doesn't dominate, which deliberately hands the top of non-bass peaks to the 0.5 ms TP stage. Character 50:

| variant | drive | punch | gmod_lf | gmod_hf | image_wander | TP stage active % |
|---|---|---|---|---|---|---|
| default | 0 | -0.371 | -26.1 | -40.2 | 0.043 | 2.48 |
| `detector.raise_db` 0 | +0.77 | +0.040 | -21.8 | -42.7 | 0.084 | 0.68 |
| `raise_db` 0 + adaptive 0.25 | +0.78 | +0.034 | -21.2 | -44.0 | 0.086 | 0.63 |
| `raise_db` 0 + instant attack | +0.78 | 0.000 | -20.9 | -39.4 | 0.085 | 0.10 |

**Result.** Adaptive attack does what it says: the kick needs 0.6 dB less of the TP stage, and HF modulation improves by up to 0.5 dB. But LF modulation worsens by as much, and at Character 100 it is a small net loss, so it's not ported. Its effect is small because smoother lag only drives the TP stage on kick and bass. The rest of the TP stage's work is `raise_db`, a deliberate trade for +0.77 dB of loudness and 4.3 dB less LF gain modulation; §8 shows what it costs in punch. (The +0.41 mean punch for `raise_db` 0 in the table above is almost all `src_vocal`; the mixes barely move.) AL-1 describes its TP limiter as having the single job of catching TP overs. Here it does more than that, by this design choice. Revisiting `raise_db` is a sound decision for Austin, not a bug.

## 8. `bass_aware` `raise_db` sweep: measured, default kept

§7 found that most of the TP stage's work comes from `raise_db`. `experiments/raise_db.py` sweeps it at Character 0, 50 and 100, at equal output loudness. Drive is the dB of extra input needed for the same loudness (higher = quieter for the same input).

| Character | `raise_db` | drive | punch, all signals | punch, mix_acoustic / mix_edm | gmod_lf | gmod_hf | image_wander | TP stage active % |
|---|---|---|---|---|---|---|---|---|
| 50 | **1.3 (default)** | 0 | -0.371 | -0.306 / -0.263 | -26.1 | -40.2 | 0.043 | 2.48 |
| 50 | 1.0 | +0.07 | -0.367 | -0.325 / -0.253 | -25.5 | -40.5 | 0.052 | 2.47 |
| 50 | 0.5 | +0.30 | -0.338 | -0.358 / -0.242 | -24.6 | -41.6 | 0.067 | 2.39 |
| 50 | 0.25 | +0.46 | -0.232 | -0.371 / -0.235 | -24.0 | -42.8 | 0.076 | 1.76 |
| 50 | 0 | +0.77 | +0.040 | -0.383 / -0.225 | -21.8 | -42.7 | 0.084 | 0.68 |
| 0 | **2.5 (default)** | -0.18 | -0.381 | -0.229 / -0.272 | -27.2 | -40.1 | 0 | 2.42 |
| 0 | 1.5 | -0.14 | -0.399 | -0.336 / -0.276 | -26.3 | -40.3 | 0.036 | 2.42 |
| 0 | 0.5 | +0.14 | -0.408 | -0.481 / -0.271 | -24.3 | -41.5 | 0.064 | 2.50 |
| 0 | 0 | +0.41 | -0.246 | -0.556 / -0.268 | -21.2 | -43.0 | 0.079 | 1.91 |
| 100 | **1.3 (default)** | +0.16 | -0.290 | -0.169 / -0.251 | -27.1 | -40.3 | 0.043 | 2.59 |
| 100 | 1.0 | +0.28 | -0.273 | -0.141 / -0.239 | -26.6 | -40.7 | 0.054 | 2.54 |
| 100 | 0.5 | +0.63 | -0.122 | -0.089 / -0.212 | -26.0 | -41.8 | 0.071 | 2.06 |
| 100 | 0 | +1.70 | +0.211 | -0.016 / -0.182 | -23.4 | -42.3 | 0.088 | 0.85 |

**What lower `raise_db` buys.**

- **Mean punch** rises mostly on `src_vocal`: +3.26 at Character 50 with raise 0, +3.62 at Character 100. A vocal's punch rises when its body (30–120 ms after each onset) falls relative to the onset. Most likely the main stage is now ducking the vocal after each peak and holding it down through the 35 ms release: the "mix held down after a peak" Austin dislikes, not added articulation (inferred from the metric, not listened to).
- **On the mixes, it depends on Character.**
  - At Character 0 and 50, mix_acoustic loses punch (-0.31 → -0.38 at 50; -0.23 → -0.56 at 0), and mix_edm gains only 0.04.
  - At Character 100 both mixes gain (acoustic -0.17 → -0.09 at 0.5, edm -0.25 → -0.21). That costs 0.47 dB of loudness and 1.1 dB more LF gain modulation.
- **Costs at every Character:** loudness (up to 1.7 dB), LF gain modulation (up to 6 dB worse), and image wander (up to doubled).
- **Gains at every Character:** HF gain modulation improves by 1.5–2.9 dB, and the TP stage works less.

**Result.** `raise_db` isn't a useful punch knob on mixes: it mostly trades loudness and LF stability for HF stability. The default is kept. The one setting with a case is Character 100 at `raise_db` 0.5–1.0, a small punch gain on mixes for 0.1–0.5 dB of loudness. Austin listened to it (loudness-matched renders of the corpus at Character 100, 1.3 vs 0.75) and **kept 1.3**. Settled: `raise_db` stays as it is at every Character.
