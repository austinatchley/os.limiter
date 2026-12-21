# Zero-Lookahead Mastering Limiter — DSP Research, Prototype Notes & JUCE Plan

> **Status (component rewrite):** this document is the original research write-up. Since then:
> - The prototype became a component framework, first in Python and now C++ only: a header-only engine (`cpp/`) and a JUCE plugin (`plugin/`). The Python prototype and reference are in git history. See README.md.
> - The strict TP stage now uses a **96-tap equiripple** 4x detector (flat to 21.5 kHz; the 48/64-tap designs under-read near-Nyquist peaks) plus an **HF-adaptive guard** (up to 2.5 dB extra margin in proportion to energy above 19 kHz; 1.5 dB before issue #1). Total latency is 35 samples (0.73 ms) at 48 kHz.
> - The benchmark picked a **one-pole release + 3-pole cascade** as the recommended default (§1.1 and §1.2 still describe the alternatives).
> - TESTING.md holds the full agentic and human test plan.


Companion to `os_limiter.py`. Scope: 1.5–2 dB GR, -7 to -12 LUFS, -0.6 dBTP ceiling.

---

## 0. Signal flow

```
in ─► InputGain ─┬─────────────────────────────────────────► × g1(n) ─► y ─┬─► Delay(D+La−1) ─► × g2 ─► out
                 │                                                          │
                 └► |peak| → dB over T → StereoLink → SlidingMax(W) →       └► 4× TP detector (sidechain only)
                    DualRelease → CriticallyDamped N-pole → g1(n)              → g_req → SlidingMin(La) → Hann(La) → g2
                                    ▲                                                   (TP stage)
                    LF half-period estimator (LP 150 Hz, zero crossings) → W
```

* **Stage 1 (primary, "musical")**: zero lookahead. Its gain is a function of past and present samples only. It does the 1.5–2 dB of loudness work and sets the punch and sub behaviour.
* **Stage 2 (true-peak, "policing")**: removes only what stage 1 physically cannot catch without lookahead (the first ~0.1–1 ms of each transient) and inter-sample peaks. On the test material it is active **0.01–1 % of the time**.
* T = ceiling − 0.3 dB (`--tp-headroom`). Stage 1 aims slightly under the ceiling, so stage 2 touches only overshoots.
  Since the December 2026 listening test the default detector (`bass_aware`) raises T by 1.3 dB, to 1 dB over the ceiling, on normal material. The TP stage then takes the last dB, which needs less drive and disturbs the midrange less, at some cost in punch. When content below 150 Hz holds 70–90 % of the power, T glides back to ceiling − 0.3 dB: the TP stage is too fast for sub and would distort it (41 Hz H3 −28 dB instead of −50 dB).
  Evidence: one listener, two songs, blind, equal LUFS. Overall score 74 for this tuning, 65 with the threshold raised everywhere, 54 for the old tuning (63 ms release, T = ceiling − 0.3 dB). It scored lowest of the three on low end (51 / 59 / 62).

---

## 1. Research: formulations

### 1.1 Zero-lookahead smooth gain trajectory (C¹/C²)

**Key constraint.** A raised-cosine or smoothstep transition can be run causally (AL-1 Engine 1 does this; see §5), but only if you accept that the gain arrives *after* the peak. The curve starts at the peak and spans the window, so the main stage overshoots by design. With a strict ceiling, that overshoot then has to go to a separate TP stage. The alternative causal route is a **low-pass on the gain signal itself**. The cleanest causal family is the **critically damped N-th order smoother**: N identical one-poles in cascade.

```
s_k[n] = s_{k-1}[n] + a · (s_k[n−1] − s_{k-1}[n]),   a = exp(−1/(τ·fs)),   s_0 = e[n]
```

* Continuous-time impulse response h(t) = tᴺ⁻¹ e^(−t/τ) / (τᴺ (N−1)!). It never overshoots (all poles real and equal = critical damping), so it cannot create gain *rise* artefacts.
* A step in e (the instant attack) gives a gain trajectory that is C⁰ for N=1, **C¹ for N=2** (zero initial slope) and **C² for N=3** (zero initial slope and curvature). The modulation spectrum falls at 6·N dB/oct above 1/(2πτ), and that is what stops the gain change from spreading sidebands into the HF.
* The cost is lag. The 90 % rise time is about 2.3τ (N=1), 3.9τ (N=2) and 5.3τ (N=3). With zero lookahead, the lag is exactly the overshoot that stage 2 must remove. The default is N=2, τ = 0.15 → 1.2 ms (mapped from Character). `--order 3` gives C² for A/B tests.
* **Why not slew or jerk limiting?** A slew limiter (|Δg| ≤ r) is C⁰ with corners at the moment the limit engages and disengages, so it produces the HF modulation sidebands you're trying to avoid. A jerk limiter (bounded 3rd derivative) is C² but nonlinear, and its rise time depends on the step size. That sounds program-dependent, but it is unpredictable at the 1.5–2 dB scale. A linear cascade gives the same smoothness with a fixed, analysable spectrum.
* Run the smoother in the **dB (log) domain**. Equal smoothing on attack and release is then perceptually symmetric, and the gain is always > 0. This follows Giannoulis, Massberg & Reiss, *Digital Dynamic Range Compressor Design — A Tutorial and Analysis*, JAES 60(6), 2012: log-domain, smooth/branching detectors, and the decoupled vs. branching discussion.

### 1.2 Program-dependent release that is safe on sub-bass

There are two mechanisms, and they are separated on purpose:

1. **Sub-bass window (causal sliding max / hold).**
   `h[n] = max(r[n−W+1 … n])`, computed in O(1) amortised with a monotonic deque in a fixed ring buffer. This is the "retroactive buffer": it looks only backwards, so it adds no lookahead.
   *Why it works:* |sin(2πf t)| peaks every half-period 1/(2f). If W < 1/(2f), the release recovers between bass half-cycles, so the gain is modulated at 2f. Gain modulation at 2f on a tone at f produces energy at f ± 2f, which is 3rd-harmonic distortion. Against every other component f_x it produces IMD sidebands at f_x ± 2f. Holding for ≥ one half-period flattens the detector across the cycle and removes the 2f ripple.
   *Wavelength-aware W:* a 4th-order Butterworth LP at 150 Hz on the mono sum feeds a zero-crossing interval tracker (accepted range 2.5–40 ms, i.e. 12.5–200 Hz). `W_target = clamp(1.15 · half_period, 5, 20 ms)`, falling back to 5 ms when LF energy is more than ~13 dB below broadband. Character then morphs `W = lerp(0.5 ms, W_target, c)`, and W glides with a 30 ms one-pole so the window length never steps.
2. **Dual-envelope release.**
   `f` = instant attack with fast release (15 → 80 ms). `s` = 60 ms attack with slow release (250 → 900 ms). `e = max(f, s)`.
   Isolated transients only charge `f` and release quickly, so the punch recovers. Dense, sustained limiting charges `s`, which then sets a slow floor so the release doesn't pump. This is the classic two-time-constant (program-dependent) release, written in the decoupled max() form so that each branch stays individually smooth.

**Measured result** (prototype, 41 Hz sine 2 dB over threshold plus a -30 dB 1 kHz tone; levels are relative to the 41 Hz fundamental):

| Character | 3rd harmonic (123 Hz) | IMD sideband (1000 − 82 Hz) |
|---|---|---|
| 0 % | −31.5 dB | −67.2 dB |
| 25 % | −39.0 dB | −69.2 dB |
| 50 % | −52.9 dB | −82.9 dB |
| 100 % | **−94.7 dB** | **−126.3 dB** |

The cost of high Character is loudness: on the test mix at about 2.8 dB peak GR, LUFS was about 0.3 LU lower at 100 % than at 0 %, because the gain is held longer.

### 1.3 Zero-lookahead micro-overshoots at −0.6 dBTP

This is the one place the brief's goals conflict physically: **a strict true-peak ceiling cannot be guaranteed with zero total latency.** With zero lookahead, the first samples of an instant-onset transient always pass at full level. The prototype showed this directly: after stage 1 the test mix still had +2.15 dBTP peaks. Your options:

| Option | Latency | Ceiling result (measured) | Notes |
|---|---|---|---|
| A. Soft clip at 4× in the audio path (`--tp-mode clip`) | OS filter latency only | **−0.1 dBTP** (misses by ~0.5 dB) | The clip is hard on onsets. Band-limiting back to 1× rebuilds overshoot, and the up/down filters' transition band alters content near Nyquist (round-trip error measured at −20 dB on full-band noise). |
| B. **TP-only micro-lookahead gain (`--tp-mode strict`, default)** | La − 1 + D_det ≈ 24 + ~6 samples at 48 kHz (≈ 0.6 ms) | **−0.65 dBTP**, held from 0.8 to 5 dB GR | The audio path never passes through OS filters. Stage 1 stays zero-lookahead. |
| C. Option A + raise `--tp-guard` to ~0.6 dB | as A | meets the ceiling | Costs ~0.5 dB of loudness, and the clipper does more audible work. |

**Option B formulation** (gain guaranteed ≤ required, no iteration needed):

```
tp[n]    = max over 4× polyphase points between samples n−1 and n of |y|, max(L, R)   (BS.1770-4 Annex 2 style)
g_req[n] = min(1, c / tp[n]),               c = 10^((ceiling − guard)/20)
gmin[m]  = min(g_req[m−La+1 … m])           (sliding min, monotonic deque)
g2[n]    = Σ_k w_k · gmin[n+k],  k = 0…La−1,  w = Hann, Σw = 1  → apply to y delayed by La−1
```

Every `gmin[n+k]` in that sum covers sample n, so the convex combination is ≤ g_req[n]. Raised-cosine smoothing is legitimate here because this stage has (micro-)lookahead. A Hann window makes the gain dip C¹ (C∞ inside the window).

Aliasing note, for when you prototype a clipper variant later: use antiderivative anti-aliasing (Parker, Zavalishin & Le Bivic, *Reducing the Aliasing of Nonlinear Waveshaping Using Continuous-Time Convolution*, DAFx-16) or polyBLAMP (Esqueda, Bilbao & Välimäki, IEEE TSP 2016) rather than more oversampling.

### 1.4 Stereo link

`r'_ch = (1−λ)·r_ch + λ·max(r_L, r_R)` is applied in dB before the window.
Auto (AL-1-style Threshold/Min/Max/Slope): `λ = min + (max − min) · clamp((ρ − thr)/(1 − thr), 0, 1)^slope`, defaults min 0.5, max 1, thr 0, slope 1 (CLI `--link-min/--link-max/--link-thr/--link-slope`). With the defaults, `λ = 0.5 + 0.5 · max(0, ρ)`, where ρ is a 100 ms running correlation `⟨LR⟩/√(⟨L²⟩⟨R²⟩)`. Mono-ish material gets a full link (no image wander). Wide or decorrelated material is at most half unlinked, so a hard-panned hit doesn't duck the opposite side. Clamping λ ≥ 0.5 limits image shift to half the GR difference, which is ≤ ~1 dB at your GR levels. Fixed mode uses λ = Link%.

### 1.5 Macro → internal mapping

| UI control | Internal |
|---|---|
| Input Gain (dB) | multiplicative, smoothed |
| Ceiling (−0.6 default) | T = ceiling − 0.3, c = ceiling − 0.05 |
| Character 0–100 % | Values at 0 / 50 / 100 %, each half with its own range. W: 25 / 50 / 100 % of the way from 0.5 ms to wavelength-tracked (5–20 ms). One-pole release 20 / 35 / 45 ms. Dual: fast 15 / 35 / 45 ms, slow 250 / 474 / 550 ms. Smoother τ 0.25 / 0.42 / 1.2 ms. `bass_aware` threshold raise 2.5 / 1.3 / 1.3 dB. All geometric except W and the raise. |
| Stereo Link | Auto (correlation) or fixed 0–100 % |
| (optional 5th) TP Mode | Strict (≈0.6 ms latency) / Zero-latency clip |

---

## 2. Prototype usage (historical: the single-file prototype is in git history; `osl_process` replaces it)

```bash
pip install numpy scipy soundfile numba     # numba optional, ~50x faster
python os_limiter.py mix.wav out.wav --gain 2.0 --ceiling -0.6 --character 50 --link auto \
       --null-out removed.wav --gr-out gr.wav
python os_limiter.py --compare out.wav prol2_render.wav --null-out diff.wav
```

* Prints BS.1770 LUFS-I, sample peak, true peak (4×), GR statistics, median window and mean auto-link.
* `removed.wav` = output − gained input: what the limiter did, for listening to distortion directly.
* `gr.wav` = 3 channels: stage-1 GR L, R, and stage-2 GR (dB, negative). Load it in a DAW under the mix to see the trajectory.
* `--compare` aligns two renders by cross-correlation (so Pro-L 2's lookahead latency is removed), least-squares gain-matches them, and reports null depth. Render Pro-L 2 at the same input gain, with matching ceiling and oversampling and TP on.
* The prototype time-aligns the TP stage offline. The real plugin reports it as latency.

---

## 3. JUCE architecture (real-time safe, zero allocation in `processBlock`)

### 3.1 Classes

```
OsLimiterProcessor : juce::AudioProcessor
 ├─ APVTS params: inGain, ceiling, character, linkMode, linkAmt, tpMode
 ├─ PrimaryLimiter         // stage 1, per-sample, no lookahead
 │    ├─ LfWavelengthTracker   (IIR LP + zero-crossing state)
 │    ├─ SlidingMax[2]         (fixed ring deques, cap = 20 ms @ max fs)
 │    ├─ DualRelease[2], CriticallyDampedSmoother<N>[2]
 │    └─ CorrelationTracker
 ├─ TruePeakDetector       // 4× polyphase FIR, BS.1770 Annex 2 (48 taps, 12/phase)
 ├─ SlidingMin + HannFIR   // stage 2 gain, La taps
 └─ DelayLine (stereo, D_det + La − 1 samples)
```

### 3.2 `prepareToPlay(fs, maxBlock)`: all allocation happens here

* Size every ring buffer for the **maximum** fs you support (or resize here only): window cap = ceil(0.020·fs)+2, La = round(0.5 ms·fs), delay = D_det + La − 1.
* Compute every `exp()` coefficient. Character changes at runtime, so precompute coefficients either via a small LUT over Character (e.g. 129 entries) or per 32-sample sub-block from the smoothed Character.
* Call `setLatencySamples(tpMode == Strict ? D_det + La − 1 : 0)`. Changing TP mode changes latency, so call `updateHostDisplay()` and preferably make TP mode non-automatable.
* Init the `SmoothedValue`s with `reset(fs, rampSeconds)`.
* **Oversampling choice:** in strict mode the 4× signal is only a detector, so a hand-written 48-tap polyphase interpolator is better than `juce::dsp::Oversampling`: no block-size coupling, D_det ≈ 6 samples, no down-filter. If you add a zero-latency clip mode, use `juce::dsp::Oversampling<float>(2, 2, filterHalfBandPolyphaseIIR, /*maxQuality*/ true)` with `initProcessing(maxBlock)` here, and fold `getLatencyInSamples()` into the reported latency. Use FIR equiripple if you want linear phase at the cost of more latency.

### 3.3 `processBlock`

```cpp
void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override
{
    juce::ScopedNoDenormals nd;
    const int n = buf.getNumSamples();
    auto* L = buf.getWritePointer (0);
    auto* R = buf.getNumChannels() > 1 ? buf.getWritePointer (1) : L;

    inGain.setTargetValue  (dbToGain (*pInGain));       // SmoothedValue<float, Multiplicative>, 30 ms
    ceiling.setTargetValue (*pCeiling);                  // Linear, 50 ms (in dB)
    character.setTargetValue (*pCharacter * 0.01f);      // Linear, 80 ms

    for (int i = 0; i < n; ++i)
    {
        if ((i & 31) == 0) primary.updateCoefficients (character.getCurrentValue()); // LUT lerp, no exp()
        const float gi = inGain.getNextValue();
        const float cdB = ceiling.getNextValue(); character.getNextValue();
        float l = L[i] * gi, r = R[i] * gi;

        // ---- stage 1 (zero lookahead) ----
        float g1l, g1r;
        primary.process (l, r, cdB - 0.3f, g1l, g1r);   // detector→link→window→release→smoother
        l *= g1l;  r *= g1r;

        // ---- stage 2 (TP, strict) ----
        if (strict)
        {
            const float tp   = tpDetector.push (l, r);              // max |4× points|, both ch
            const float greq = std::min (1.0f, dbToGain (cdB - 0.05f) / std::max (tp, 1e-9f));
            const float g2   = hann.push (slidingMin.push (greq));  // ≤ greq, aligned to delayed audio
            delay.push (l, r);
            l = delay.readL() * g2;  r = delay.readR() * g2;
        }
        L[i] = l;  if (R != L) R[i] = r;
        grMeter.accumulate (g1l, g1r);                  // atomics read by the GUI timer, no locks
    }
}
```

The real-time rules: no `new`/`vector::push_back`/`std::deque`, no locks, no logging. Parameters are read through `getRawParameterValue` atomics. Meters write to `std::atomic<float>` (max-hold) and the editor's 30 Hz timer reads and resets them. Use `std::log10` per sample as-is first (it is cheap at 2 ch × 48 kHz). Only swap in a fast log2 approximation if profiling demands it.

### 3.4 Parameter smoothing summary

| Param | Smoother | Ramp |
|---|---|---|
| Input gain | `SmoothedValue<float, Multiplicative>` | 30 ms |
| Ceiling | Linear in dB | 50 ms (feeds T and c every sample) |
| Character | Linear 0–1, coefficients via LUT every 32 samples | 80 ms. W additionally glides 30 ms inside the DSP |
| Link amt / auto λ | Linear | 50 ms |
| TP mode | none: switching changes latency, so crossfade 10 ms or make it non-automatable | — |

### 3.5 Verification plan

1. Render the same file through the plugin (float32) and the prototype (float64). The null should sit below −90 dBFS; that is a port-correctness check.
2. Run pluginval at strictness 10 across sample rates 44.1–192 kHz and block sizes 1–4096 (this exercises the per-32-sample coefficient updates at block edges).
3. Check the true peak with an independent meter (e.g. a BS.1770 meter) on a 4× and 8× measurement. The guard of 0.05 dB covers 4× detection vs. true continuous peak. Raise it to 0.1 if your QC meter oversamples 8× or more.
4. A/B against Pro-L 2 using `--compare`, plus sine sweeps 20–200 Hz at +2 dB over the threshold to chart the H3 and IMD numbers across Character.

---

## 4. Caveats

* §5 summarises what the AL-1 sources state. Everything else here is my independent formulation, not AL-1's code.
* The test material is synthetic (sub + synthetic kick + full-band noise snare). Expect stage 2 to work less on real masters, because real transients aren't zero-rise-time white noise.

---

## 5. What the AL-1 sources actually say (manual v1.1.0, Production Expert v1.1 article, BigFreq guide, developer interview)

Stated by the sources:

* **Main limiter:** zero lookahead, with *no clipping or waveshaping stage*. It "does not force a hard ceiling", so it cannot guarantee true-peak compliance on its own (Production Expert). This matches the prototype's measurement: zero lookahead + smooth gain ⇒ onset overshoot.
* **True peak (v1.1):** a dedicated second limiter after the main stage, whose sole job is catching TP overs while leaving the main stage's character untouched. When TP is on, Ceiling sets both the sample-peak and TP ceiling. Ceiling range is −24 to 0 dBFS, default −0.1. This is the same decoupling as stage 2 here.
* **Engine 1 modes:** Mode 1 is a dB-domain slew/jerk-limited controller (asymmetric: fast down, slower up). The manual calls it the most transparent but the most prone to distortion. Mode 2 is a dB-domain *critically damped second-order* controller with separate attack/release rates and "slope detection to anticipate peaks". Mode 3 uses Mode 2's law with Mode 1's timing; BigFreq says it has the best aliasing profile. Stage 1 here is the Mode 2/3 family.
* **Envelope:** raised-cosine (tighter) or smoothstep (gentler; tends to push the centre slightly forward). This is the *shape* the mode follows.
* **Attack/release:** stepped upper bounds that adapt per sample below them. Attack is 0.5–34 ms and release 0.5–843 ms; both step series are Fibonacci-like.
* **Timing:** a quarter of the period of each octave-0 note, so B0 (30.9 Hz) ≈ 8.1 ms up to C0 (16.35 Hz) ≈ 15.3 ms. **Window** = 0–100 % of Timing, and sets the *minimum length of the GR envelope*. This is a user-chosen musical length; the prototype's window is an auto-tracked LF half-period hold over the same ~5–20 ms range.
* **Linking:** dual-mono by default. When enabled it is correlation-based, with Threshold, Min, Max and Slope controls, linking when L/R correlate and backing off on wide material. This is now mirrored in the auto-link shape (§1.4).
* **Optimizer** (not adopted here): opportunistic makeup gain injected during the release curve when safe, plus an RMS lift below a threshold.
* **Oversampling:** linear-phase filters. Engine 1 offers 2/4/8/16×, Engine 2 2×. BigFreq quotes ~1.9 ms latency (that article predates v1.1 and says there is "no ceiling parameter").
* **Engine 2 (v1.1 default):** no times. Voicing has 3 positions, Response 11, Recovery 9, Detector Fast/Slow, Bias 17. Its algorithm is not described beyond "physics-based modelled analog circuit".

My inferences, not stated anywhere:

* "Slope detection to anticipate peaks" is plausibly a derivative/extrapolation term on the detector. It is a cheap way to cut zero-lookahead onset overshoot without lookahead, and the obvious next experiment for stage 1. Try `pred = |x[n]| + k·max(0, |x[n]| − |x[n−1]|)` and measure how much it reduces stage-2 activity.
* Timing at a quarter period (rather than the half period used here) means AL-1's window alone does not fully hold across a bass half-cycle. Its smooth envelope shapes presumably cover the rest.

### 5.1 The developer's own account (re-checked December 2026)

Sources:
- The manual (v1.1.0; the current download is a September 2026 re-export with no technical changes).
- The Mixing Music Podcast episode "How Limiters Actually Work: Brick Wall, True Peak, Clipping, and the Naturl Audio AL-1 with Andrew Rynhard" (July 2026, 81 min). Transcribed locally with Whisper; times below are approximate, and quotes are short excerpts.
- Product pages and reviews (naturl.audio, SonicScoop, SonicState, WaveInformer, Sessionwire). They add no technical detail beyond the manual.
- Not read: the YouTube interviews (YouTube serves this build environment a captcha) and the Gearspace threads (bot wall). Those are the remaining places the developer may say more.

Stated by the developer:

* **How overs are avoided without lookahead or a clipper (≈8 min):** "this is where you want the attack and release to kind of generally work, but we might speed it up or slow it down … to make sure that we guarantee that you're not getting any overs." Together with the manual's "chosen setting as the upper limit of a time constant … adapt[ing] … sample by sample", the main stage's timing is adaptive, and it tightens when an over is imminent. Here the main stage's timing is fixed per Character, and the TP stage (0.5 ms) catches what the smoother's lag lets through (§6 of docs/EXPERIMENTS.md measures how much).
* **Why no lookahead (≈18 and ≈46 min):** lookahead "traded … transience and punch for harmonic distortion". Bass cycles are long, so during the lookahead time "what you're ducking … is the bass", which sounds like "radio broadcast ducking". His stated reason for AL-1's low-end retention. It matches §1.3: zero lookahead plus a smooth gain gives onset overshoot, which a separate stage then has to catch.
* **Detector (≈47 min):** don't chase every spike, which causes "audio rate distortion … AM side bands". Draw a general envelope "connecting the biggest peaks to the next big peak", and have the gain computer bring that envelope to the ceiling. This is the job of the hold window here (`lf_tracked`) and of AL-1's Window ("minimum length of the GR envelope").
* **Heuristics:** "a lot of things are based on heuristics in the AL-1": conditional rules on the signal, not one closed-form law.
* **Optimizer (≈57 min):** it is "the limiter algorithm just used inversely". The limiter also signals it ("I'm about to start limiting, you should start getting out of my way"), so the two never fight. Makeup "is just on the release curve": it gives back gain the limiter "might have overshot". His own setting: Threshold -0.5, Lift 0.25, Makeup 0.25 dB, for "depth and 3Dness".
* **True peak (≈36 min):** added for broadcast conformance, as a dedicated second limiter. He "doesn't love" TP limiting by ear.
* **Clipping:** used rarely, as an aggression tool; it removes "micro dynamic at the very tip top". A separate clipper is in development.

### 5.2 Where os.limiter stands against that

| AL-1 | os.limiter default | Status |
|---|---|---|
| Zero-lookahead main stage | Zero-lookahead main stage; lookahead only in the TP stage | Same. Main-stage lookahead was measured and rejected (docs/EXPERIMENTS.md §6) |
| No clipper or waveshaper in the main path | None (`softclip_os` is opt-in) | Same |
| Dedicated second limiter for true peak | `lookahead_hann`: 4x detector with parabolic interpolation (#44), 0.5 ms Hann | Same structure |
| Envelope that joins the big peaks; Window = minimum GR length | Sliding-max hold, auto-tracked to the LF half-period (`lf_tracked`) | Same role; AL-1's length is a user-chosen note (quarter period) |
| Attack/release adapt per sample, tighten to avoid overs | Instant attack, one-pole release, 3-pole smoother with fixed tau per Character | **Differs.** The TP stage absorbs the smoother's lag (~2 dB at transient onsets) |
| Mode 2 "slope detection to anticipate peaks" | `slope_predict` detector exists, opt-in | Available, not default |
| Correlation linking: Threshold/Min/Max/Slope | `correlation`, same four controls | Same |
| Optimizer: inverse-limiter Lift + makeup on the release curve, coordinated with the limiter | None | **Missing** |

Candidates this suggests (none sound-altering by default; each would be opt-in, measured with `--iso` per TESTING.md):

1. **Adaptive attack within the zero-lookahead rule.** Shorten the smoother's tau while its output lags the required gain by more than a set margin, and restore it once the gap closes. This is the developer's "speed it up … to make sure … no overs" without lookahead. Measure the TP stage's GR (`tp_gr_max`, `tp_active`) against `gmod_hf` and IMD; §6's lookahead runs are the reference for how much there is to win.
2. **Optimizer.** Makeup on the release curve, only where the coming peaks leave room, plus an RMS Lift below a threshold, with the limiter able to veto. A new feature with a UI cost, so Austin's call.
3. **`slope_predict` as Mode-2-style anticipation.** It exists; it has not been benchmarked against the current default since the TP stage and `bass_aware` changed.
