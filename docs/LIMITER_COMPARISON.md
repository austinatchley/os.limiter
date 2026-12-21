# How other open-source limiters are built, and how os.limiter compares

Purpose: check our design choices against working open-source limiters, and collect ideas worth testing (issue #13).

**Licences.** Most projects here are GPL. They are read for *strategy only*. No code is copied into os.limiter, and nothing below is a translation of their source.

**Sources.** Every statement below was read from the linked source file or README in December 2026 (Faust `limiter_lad_N` and LSP added on 2026-12-16, the Signalsmith library on 2026-12-21). Rows marked *not verified* could not be checked: the project's website was unreachable from the build container. They are left blank rather than filled in from memory.

## os.limiter in one paragraph

- **Stage 1: zero lookahead.** Sample-peak detector (`bass_aware`: the threshold drops when content under 150 Hz dominates), stereo link, sliding-max hold window (`lf_tracked`: about one bass half-period), one-pole release, then a 3-pole critically damped cascade smoother, so the gain is C² smooth.
- **Stage 2: true-peak stage, 35 samples total latency at 48 kHz.** A 4x polyphase detector (96-tap equiripple FIR) runs on a sidechain copy only. The required gain then goes through a sliding minimum over La = 0.5 ms and a Hann FIR of the same length, and is applied to the delayed audio. The audio never passes through oversampling filters. An HF-adaptive guard adds margin when there is energy above 19 kHz (17 kHz below 48 kHz, where the 48 kHz-designed FIR is flat only to 18.4 kHz).

## Comparison

| | os.limiter | x42-dpl | master_me | Faust compressors.lib | FFmpeg alimiter | libebur128 | Faust `limiter_lad_N` | LSP Limiter (lsp-dsp-units) |
|---|---|---|---|---|---|---|---|---|
| Licence | (ours) | GPL-3.0+ | GPL-3 | LGPL-2.1+ file; most functions GPL-3.0-only | LGPL-2.1+ | MIT | GPL-3.0-only | LGPL-3.0+ (the DSP unit) |
| Role | mastering limiter | peak limiter | broadcast/stream "auto-mastering" chain | DSP library | ffmpeg filter | loudness/TP **meter** | DSP library function | limiter unit behind the LSP Limiter plugins |
| Lookahead | 0 in stage 1; 0.5 ms TP stage (35 smp total) | ≈1.2 ms (rounded to blocks of 8/16/32) | none in the limiter or brickwall code read | `compressor_lad_mono`: `lad` seconds | = attack, default 5 ms | n/a | `LD` seconds, compile-time; the doc suggests delaying the input by the attack time | `fLookahead` ms; attack is clamped to ≤ lookahead |
| Peak detection | sample peak (stage 1); 4x TP on sidechain (stage 2) | sample peak; optional 4x TP, 48-tap cosine-windowed sinc | `abs` (sample peak), no oversampling | sample peak (`abs` then one-pole) | sample peak, no oversampling | 4x below 96 kHz, 2x at 96–192 kHz, none above; 49-tap Hann-windowed sinc | sample peak (`abs`, max over channels) | sample peak of the sidechain times the current gain (oversampling, if any, is outside this file) |
| Gain envelope | sliding max (hold) → release → C² cascade (st. 1); sliding min → Hann FIR (TP) | per-block target 1/peak → sliding **min** over the lookahead → one-pole smoothers; separate 500 Hz low-passed path with a longer min (12 entries); output gain = min of both paths | RMS FF/FB compressor (strength 80 %, knee 8 dB) then a zero-attack "brickwall" FF compressor | one-pole switching attack/release follower | linear ramps scheduled to reach the target exactly when the peak leaves the delay line | n/a | peak-holder (`hold`) → one-pole attack smoother → peak-envelope release; gain = ceiling / profile | iterative: find the block's highest remaining peak, multiply a pre-computed gain *patch* centred on it into the gain buffer, repeat until no peak is over the threshold. Patch shapes: Hermite, exponential or linear, each thin/wide/tail/duck |
| Release | one-pole, 11–110 ms by Character | user 1 ms–1 s; LF gain gets an automatically extended hold | 40 ms (limiter), 75 ms (brickwall) | = attack in `RMS_FBcompressor_peak_limiter_N_chan` | linear; optional adaptive (`asc`) | n/a | `an.peak_envelope(release)`; the doc suggests hold = the period of the lowest expected frequency | part of the patch (release ≤ 2 × lookahead); optional ALR (automatic level regulation: a slower envelope with its own knee in front) |
| Stereo | correlation-adaptive link 0.5–1 | fully linked | linked (link = 1) | parameter | fully linked | per channel | fully linked (max over N channels) | per instance (sidechain in) |
| No-overs mechanism | stage 2: gain ≤ required at every detected 4x point (min + equal-length FIR); 16x-verified on the corpus (#1) | lookahead minimum ("will not allow a single sample above this level") | README: the limiter "will not prevent ... overshoots"; the brickwall handles them, with no lookahead | none specific | ramps + final hard clip (`av_clipd`) as backstop | n/a | none guaranteed: the doc says the ceiling's effectiveness depends on the time constants and the lookahead | the patch loop runs until no sidechain sample is over the threshold (lowering the knee every few iterations) |

**Signalsmith Audio DSP library** (MIT; `envelopes.h` read from [Signalsmith-Audio/dsp](https://github.com/Signalsmith-Audio/dsp) at ca390d2, 2026-12-21). The library has the limiter's building blocks, not a limiter. How the article composes them is on signalsmith-audio.co.uk, which is still unreachable from here, so that part is not stated.
- `PeakHold`: a sliding maximum with O(1) work per sample at a fixed length, preallocated so it never allocates while running. This is our `SlidingExtreme`. Taken as a minimum of the required gain over the lookahead, it is our TP stage's first step.
- `BoxStackFilter`: a stack of box (moving-average) filters with length ratios chosen numerically to minimise the stop-band peak (about 5 − 18 × layers dB). The impulse response is non-negative, so the step response is monotonic, which is why it suits smoothing a gain envelope. Our TP stage uses a Hann FIR of the same length as the minimum for the same reason: a non-negative kernel no longer than the hold keeps the gain at or under the required gain at every point. A box stack costs one add and one subtract per layer whatever its length; our Hann FIR costs La multiply-adds (24 at 48 kHz). That is small next to the 4x detector (192 multiply-adds per sample), so it is not worth an experiment on CPU grounds.
- `PeakDecayLinear`: a peak follower that returns to the input in a fixed time along a straight line (a box filter that resets when the input exceeds it). It is a release shape with a guaranteed recovery time, close to FFmpeg alimiter's linear ramps above.

Still not verified: **zita-dpl1** (Fons Adriaensen; x42-dpl's README credits zita-jacktools as its base). Its only source is the author's site, which is unreachable from the build container (again on 2026-12-21). It is left out rather than filled in from memory.

**Two notes from reading the sources:**
- Faust `limiter_lad_N` sets its hold time from the lowest expected frequency ("the peak-to-peak period of the expected lowest frequency in the signal, which allows for minimal distortion of the low frequencies"). Our `lf_tracked` window does the same thing adaptively: about 1.15 × the measured half-period of the dominant bass.
- FFmpeg `alimiter`'s `asc` (adaptive release): in `af_alimiter.c` as read on 2026-12-16, `asc_coeff = pow(0.5, asc_level - 0.5) * 2 * -1` is negative, so the adaptive target `limit / (asc_coeff * asc) * asc_c` is negative and the branch that slows the release (`a_att > patt`) can never run. Our `asc`-style experiment implements the evident intent instead (results in #21).

Sources: [x42 dpl.lv2 README](https://github.com/x42/dpl.lv2), [peaklim.cc](https://github.com/x42/dpl.lv2/blob/master/src/peaklim.cc), [master_me README](https://github.com/trummerschlunk/master_me), [master_me.dsp](https://github.com/trummerschlunk/master_me/blob/master/master_me.dsp), [compressors.lib](https://github.com/grame-cncm/faustlibraries/blob/master/compressors.lib), [af_alimiter.c](https://github.com/FFmpeg/FFmpeg/blob/master/libavfilter/af_alimiter.c), [LSP Limiter.cpp](https://github.com/lsp-plugins/lsp-dsp-units/blob/master/src/main/dynamics/Limiter.cpp), [libebur128](https://github.com/jiixyj/libebur128) / [ebur128.c](https://github.com/jiixyj/libebur128/blob/master/ebur128/ebur128.c).

## What this says about our structure

1. **The TP stage is the standard strong design.** x42-dpl uses the same core idea: a sliding minimum of the required gain over the lookahead, then smoothing. That is the construction that makes "no sample over" provable. Ours differs in three ways:
   - the smoothing is an equal-length Hann FIR, not one-pole filters, so the gain has reached its minimum by the time the peak arrives;
   - it detects true peak on a sidechain only;
   - it does all of this in 0.5 ms, against about 1.2 ms in x42-dpl.
2. **Separate low-frequency handling has precedent.** x42-dpl runs a second, 500 Hz low-passed path with a longer hold and takes the minimum of both. That is the same problem our `bass_aware` detector and `lf_tracked` window solve, by a different route.
3. **True-peak oversampling should depend on the sample rate.** libebur128 uses 4x below 96 kHz, 2x from 96 to 192 kHz, and none above. Our TP FIR is designed at 48 kHz × 4. The sample-rate tests in #12 should check what it does at 88.2–192 kHz.
4. **Final backstop clip.** FFmpeg ends with a hard clip at the limit, which costs nothing when the envelope is right. We have none. A sample-peak clip after the TP stage would bound the sample peak, but not the inter-sample peak, so it is a safety net, not a fix for #1.
5. **Sample-peak-only limiters are common.** master_me, FFmpeg and Faust detect sample peak with no oversampling. That is a different target from ours: os.limiter is specified against a 16x true-peak reference.

## Ideas to test (filed as an issue)

- A two-path envelope like x42-dpl's: a low-passed path with a longer hold, combined by minimum. Compare it with `bass_aware` + `lf_tracked` on sub_h3 and gmod_lf in the bench.
- TP detection at 2x for 88.2/96 kHz and none at ≥176.4 kHz, as libebur128 does. Measure CPU and the 16x margin.
- An optional final sample-peak clip as a backstop.
- An adaptive release like FFmpeg's `asc`, compared with our `crest` release.
