# Known issues and bugs found

Bugs found in the engine, the (retired) Python reference and the tooling. Each links to its GitHub issue, which has the full measurements and options. Last checked against the issue tracker on 2026-12-19.

## Open

| # | Issue | Status |
|---|---|---|
| — | none | |

Not a bug, but still open: #14 (tracking).

## Closed

### Offline end of file: C++ and Python differed over the last samples (#47)
A file that stops at full level differed between the two implementations over its last samples (the TP stage tail). Closed by retiring the Python implementation (#8): there is no second implementation left to disagree with, and C++ streaming, which is what the plugin runs, is the reference. Stored renders fade their inputs, as before.

| # | Issue | How it was closed |
|---|---|---|
| [#42](https://github.com/austinatchley/os.limiter/issues/42) | TP FIR designed for 48 kHz at every rate | Designed per sample rate, now the default. The first 88.2–192 kHz design went up to 0.42 dB over on full-band noise and was replaced before it became the default (`docs/EXPERIMENTS.md` §4) |
| [#1](https://github.com/austinatchley/os.limiter/issues/1) | True peak over the ceiling at heavy drive | `tp.hf_guard_db` 1.5 -> 2.5 (PR #23); details below |
| [#3](https://github.com/austinatchley/os.limiter/issues/3) | `bench --iso` reported a `drive_db` that was never rendered | The bench now reports the gain the output was rendered with (PR #15) |
| [#4](https://github.com/austinatchley/os.limiter/issues/4) | Character 100 could not reach -9 LUFS on the EDM mix | Answered: the retuned default reaches -9 LUFS at every Character; a plateau at very high drive is inherent to peak limiting |
| [#5](https://github.com/austinatchley/os.limiter/issues/5) | Leaderboard order of exact ties depended on numpy's sort | Stable sort (PR #15) |
| [#37](https://github.com/austinatchley/os.limiter/issues/37) | Default over the ceiling at 44.1 kHz (-0.566 dBTP): the TP FIR is designed for 48 kHz | Below 48 kHz the HF guard's corner is 17 kHz instead of 19 kHz (`tp.hf_hz` 0 = automatic). Worst now -0.607, 0/165 over; 48 kHz and up unchanged. A TP FIR per sample rate is the follow-up |
| [#2](https://github.com/austinatchley/os.limiter/issues/2) | `lf_tracked` measured its first half-period from stream start, not a zero crossing | `window.sign_start` is now on by default: the first half-period is measured crossing to crossing. Changes at most the first ~0.6 s, by -93 dBFS or less; `window.sign_start=0` restores the old start-up |
| [#44](https://github.com/austinatchley/os.limiter/issues/44) | Steady tones at fs/4 and fs/6 up to 0.09 dB over the ceiling: the 4x detector reads between-point peaks low (0.17 dB at fs/4) | `tp.interp` 1 (default): the detector adds the parabolic peak around each 4x point. Tone grid 0/84 over at 44.1, 48 and 96 kHz (was 12/84 at 44.1 and 48); corpus worst -0.643 at 48 and 44.1 kHz. `tp.interp=0` restores the plain detector. Details in EXPERIMENTS.md §5 |
| [#25](https://github.com/austinatchley/os.limiter/issues/25) | `softclip_os` over the ceiling at sample peak | The clip is followed by the `lookahead_hann` stage (PR #28); details below |

## Fixed (details)

### #1: true peak over the ceiling at heavy drive
With the plugin's default sound, the synthetic EDM mix reached -0.547 dBTP on the 16x reference at +12 to +24 dB of Input (7 of 165 points on the corpus grid over -0.6).

**Cause.** The worst peak (6.05 s into mix_edm, a hat transient) gets about 0.7 dB of its height from content above 20 kHz. The 4x detector FIR is flat only to 20 kHz, so it read the peak 0.24 dB low. The HF-adaptive guard exists for exactly this, but it scales with the *RMS* share of energy above 19 kHz over 2 ms. Under heavy bass that share is small, so the guard added too little. Parabolic interpolation between 4x points (tried at the time as `tp.interp`) barely helped (-0.555), which confirms the under-read is not between-point error. (A continuous version is now the default for #44, where the error *is* between points.)

**Fix.** `tp.hf_guard_db` default 1.5 -> 2.5 dB. Measured with the plugin's default chain on the 11 normalised fixture signals x Character 0/50/100. Grid A is Input 0/6/12/18/24 dB (165 points); grid B is Input 3/9/13.22/15/21 dB (165 more).

| setting | points | worst 16x TP | over -0.6 | loudness vs old default: mean / worst | worst on the mixes | src_hats mean |
|---|---|---|---|---|---|---|
| old default | A+B | -0.547 | 13 | | | |
| `tp.interp` (parabolic, not kept) | A | -0.555 | 6 | -0.003 / -0.048 LU | -0.001 | -0.026 |
| `guard_db` 0.10 | A | -0.597 | 6 | -0.010 / -0.030 | -0.024 | -0.016 |
| `guard_db` 0.15 | A | -0.647 | 0 | -0.022 / -0.102 | -0.048 | -0.032 |
| `hf_hz` 16000 | A | -0.563 | 6 | -0.008 / -0.126 | -0.002 | -0.069 |
| `hf_ms` 0.5 | A | -0.571 | 19 | -0.000 / -0.010 | -0.000 | -0.005 |
| `hf_guard_db` 2.0 | A | -0.594 | 6 | -0.009 / -0.166 | -0.002 | -0.090 |
| **`hf_guard_db` 2.5** | **A+B** | **-0.624** | **0** | **-0.019 / -0.334** | **-0.004** | **-0.199** |
| `hf_guard_db` 3.0 | A+B | -0.631 | 0 | -0.029 / -0.501 | -0.006 | -0.304 |

The cost of 2.5 lands almost entirely on the isolated hi-hat stem. On the two full mixes it is at most 0.004 LU, while a flat `guard_db` of 0.15 costs up to 0.048 LU there. `tests/test_ceiling_corpus.py` now checks 16x TP <= ceiling over this grid.


### `true_peak` detector: start-up mismatch between the Python reference and a streaming engine
With `align=True` a streaming engine must delay the audio by the interpolator's lookahead (10 samples), so every stage after the detector sees 10 leading zeros. The Python chain processed the input in place. For stages with start-up state this differs: `lf_tracked` counts time from the first sample (issue #2), so on signals with low end from the start the C++ output differed from Python at about -78 dB for the first half second.

Fix: components can declare `input_delay()`, and `Chain.process` pads the input, lets the stage shift `ctx.x`, and trims outputs and traces back to the input timeline. `align=True` always uses the filter's lookahead; `filter_latency` applies to `align=False` only. `probe_sub41` is now a parity signal and fails both aligned `true_peak` combos without the fix.

### `true_peak` detector: reported latency was 6 samples, the filter reads 10 ahead
scipy's default `resample_poly` filter spans ±10 input samples for any oversampling factor. The detector reported 6 samples of latency, so with `align=False` it still read 4 samples of the future. Default `filter_latency` is now 10.

### `softclip_os` TP stage: edges and latency
The stage resampled the whole file without padding, so its first and last samples were filtered against nothing, unlike a streaming engine, and it reported 12 samples of latency against a true 20 (10 up, 10 down). It now zero-pads 10 samples on each side and reports 20. Its `filter_latency` parameter was removed.

### `softclip_os` TP stage: over the ceiling, and a false GR readout (#25)
Filtering the clipped signal back to 1x rebuilt overshoot: up to +3.9 dBTP on the corpus grid (hats, +24 dB), about +1 dBTP on mixes. The clip is now followed by the `lookahead_hann` stage, which holds the ceiling on the whole grid (worst -0.64 dBTP on the 16x reference) and brings latency to 55 samples at 48 kHz. The TP reduction readout compared |in| with |out| per sample, so it read several dB wherever the filters moved a zero crossing. It now reports what the clip takes off the oversampled peak plus the second stage's gain.

### README claims
- The component table listed `true_peak`, `note`, `softclip_os` and `hard_clip` as Python only; all are in the C++ engine now.
- "All 6 presets hold -0.6 dBTP on the 16x reference" predated the true-peak FIR fix. Re-measured with `osl_bench` it holds at the bench's drive, but not at heavy drive (#1).

## Measurement notes
- The C++ engine runs in float32 audio I/O, like the plugin. The retired Python bench modelled that with `--f32`, so its results in `fixtures/expected` matched `osl_bench` to 1e-9 relative; they are regenerated from `osl_bench` now (`python tools/regen_fixtures.py expected`).
