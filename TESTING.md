# Testing plan

Two tracks run in parallel:

- **Agentic (automated):** proves the limiter does what the maths says.
- **Human (listening):** decides whether it sounds better.

Both run on **isolated sources** and **real mixes**. Isolated sources expose specific failure modes; mixes show what actually ships.

```
             ┌────────────── agentic ──────────────┐   ┌──────────── human ────────────┐
 L0 unit/    L1 property   L2 parity    L3 bench    │   H1 calibrate  H2 blind rate   │
 contract    invariants    C++⇄VST3,    metrics/    │   H3 ABX        H4 in-session   │
                          stored refs   Pareto      │   H5 delivery QC                │
             └──────────── gates every commit ──────┘   └── gates every release ────────┘
```

---

## A. Agentic tests (run by CI or an agent; no ears required)

### A0. Commands

```bash
python -m pytest -q                              # drives the built binaries (engine and plugin); faster: -n auto --dist worksteal
python -m pytest -q --skip-unbuilt               # the same without failing for programs you have not built
cpp/build/osl_tests                              # C++ engine: block invariance, zero-alloc, automation fuzz; -ltc lists
ctest --test-dir cpp/build                       # osl_tests + osl_bench and osl_analyze vs stored results, no Python
cpp/build/osl_bench ofat --iso                   # L3: swap one component at a time vs baseline
cpp/build/osl_bench grid --grid grids/finalists.json --character 0,0.5,1 --iso
cpp/build/osl_bench preset presets/*.json --iso --corpus '~/mixes/*.wav' --stems '~/stems/**/*.wav' --render 6
python tools/regen_fixtures.py references        # after an intended change only: rewrite the stored renders
pluginval --strictness-level 10 --validate-in-process "plugin/build/.../os-limiter.vst3"
```

CI (`.github/workflows/build.yml`) runs on every pull request and push to main. The Linux job builds
the engine and plugin, runs `osl_tests`, the whole pytest suite (a test whose program is not built
fails) and pluginval at strictness 10. The Windows job builds with
MSVC, runs `osl_tests` and the plugin self-test, and uploads the `os-limiter-windows` artifact.

### A1. L1: Property / invariant tests (`tests/test_properties.py`, on the C++ engine through `osl_process`)

| Invariant | How it's tested | Why it matters |
|---|---|---|
| **Ceiling ≤ −0.6 dBTP** on the 4× BS.1770-style meter **and** a 16× continuous-time reference | Pathological edge-case signals: DC, impulses, full-scale square, Nyquist tone, hot noise, hard-pan, antiphase | Delivery compliance. 4× meters can under-read by ~0.6 dB near Nyquist; the 16× reference catches that. |
| Ceiling holds for **every** stage-1 detector × smoother × release combination (48) | 6 dB over threshold on a mix and a kick | The TP stage must protect any future component. |
| Ceiling at 44.1, 88.2, 96 and 192 kHz | Noisy LF test signal | The TP FIR is designed per sample rate (#42); each one must hold the ceiling. |
| Below threshold ⇒ bit-transparent | Low-level noise | No hidden colouration. |
| Character is monotone on sub distortion | 41 Hz H3 at 0, 25, 50, 75 and 100 % | The macro must mean what it says. |
| Full link ⇒ identical L/R gain; mono in ⇒ mono out | Hard-panned sine, mono signal | Image correctness. |
| Gain reduction finite, ≥ 0, bounded | Whole synthetic corpus | No NaN/denormal blow-ups. |
| Leading silence of any length doesn't change the result (`window.sign_start`, #2) | 41 Hz after 10, 137, 500 samples of silence; control: `sign_start=0` moves | Transport starts and upstream delays must not change the sound. |
| NaN/inf input is silence, not poison | NaN and ±inf bursts in a hot sine | A broken upstream plugin must not kill the output. |

### A2. L2: Stored renders and plugin parity (`tests/test_parity.py`, `tests/test_cli.py`, `tests/test_shootout.py`, `tests/test_plugin.py`, `cpp/tests/`)

| Check | Pass criterion | Current |
|---|---|---|
| C++ engine vs stored renders (`fixtures/reference`), 33 component combos × 5 corpus signals + fs/4, fs/6 tones, block size 333 | null < −100 dB (estimated from 16 stored projections per channel) | exact (same compiler); the references were frozen while the engine nulled at **−151 dB** against the retired Python reference |
| `osl_process` (3 option sets) and `osl_shootout` (`self_test.json`) vs stored outputs | summary ±0.011, null < −100 dB, GR null < −120 dB; report text identical, metrics 1e-5 relative | exact |
| VST3 binary (via `osl_host_render`) vs engine, 10 parameter/engine settings | null < −120 dB | **−157 dB or better** |
| Block-size invariance (1, 7, 64, 333, 1024 vs 4096), every registered component | bit-identical | pass |
| Bad input (`tests/test_bad_input.py`, `cpp/tests/test_config.cpp`): misspelled settings and preset keys, block size 0, missing files | an error, never a silent default | pass |
| Heap allocations on the audio thread, including live knob moves, every registered component | 0 (counted via `operator new`) | 0 |
| Random automation fuzz (Character + Input every block) | finite, TP ≤ ceiling | −0.77 dBTP |
| pluginval strictness 10, including editor tests | pass | pass |

**Rule: the C++ engine is the only implementation.** A DSP change goes into `cpp/include/osl`, is benchmarked with `osl_bench --iso` and listened to; if it moves a stored render, the PR says why and regenerates with `python tools/regen_fixtures.py references`. The Python reference implementation was retired once every combination nulled at −150 dB or deeper; it is in git history (before the C++-only change).

**Meters against independent references** (`tests/test_meters_reference.py`). The meters everything is judged by are checked against references that are not ours:

| Check | Pass criterion | Current |
|---|---|---|
| Integrated loudness, C++ (plugin meter), vs libebur128 1.2.6: sines 25 Hz–16 kHz, gating sequences, noise, one channel, corpus; 44.1–192 kHz | ≤ 0.01 LU | **0.0000 LU** (pyloudnorm differs from libebur128 by up to 0.047) |
| Momentary and short-term (C++) vs libebur128 | ≤ 0.01 LU | **0.0000 LU** |
| 16x TP reference on faded sines (continuous peak = amplitude) | ≤ 0.005 dB | **0.001 dB** |
| 4x TP meter (C++) on the same sines | under-read ≤ 4x between-point loss + 0.01 dB; over-read ≤ 0.05 dB | worst −0.175 dB at fs/4 (libebur128: −0.197) |
| 4x TP meter vs an ideal 4x meter on 1 ms bursts, 10–19 kHz (to 0.39 fs from 88.2 kHz up), 44.1–192 kHz | ≤ 0.02 dB | pass. With the 48 kHz FIR at 44.1 kHz it read up to 0.29 dB low |
| EBU Tech 3341 (V4, 2023) Table 1, cases 1–5 and 9–14: M, S, I, live and file-based, synthesized from the spec | ±0.1 LU (spec) | pass; worst 0.066 LU (libebur128: the same) |
| EBU Tech 3341 cases 15–23, true peak, at 44.1 / 48 / 96 kHz: C++ 4x, 16x reference | +0.2 / −0.4 dB (spec) | pass; worst −0.195 dB (C++ 4x, case 16). libebur128 fails 21 and 23 at 96 kHz (−0.484), where it drops to 2x |

Not covered: Tech 3341 case 6 (5.0 channels; the meters are stereo), cases 7–8 (authentic programme, distributed only as files), and Tech 3342 (loudness range, which we don't compute). The plugin's momentary and short-term meters update every 10 ms; with the previous 100 ms step, cases 13–14 read short bursts up to 0.45 LU low.

### A3. L3: Objective benchmark (`osl_bench`)

Every combination is run **at equal loudness** (`--iso`: drive is adjusted per signal until LUFS-I matches the baseline). That way, quality is compared at the loudness you'd actually deliver.

| Metric | Meaning | Better |
|---|---|---|
| `drive` | Extra input gain needed to hit the target LUFS (the efficiency cost) | lower |
| `punch` | Change in the transient-to-body ratio at onsets (0 = preserved) | higher |
| `gmod_lf` | Energy of the gain signal at 20–250 Hz: sub-riding, causes IMD | lower |
| `gmod_hf` | Energy of the gain signal above 1 kHz: HF modulation sidebands | lower |
| `sub_h3`, `sub_imd` | 41 Hz probe: 3rd harmonic, and the 1 kHz−82 Hz sideband | lower |
| `smpte_imd` | 60 Hz + 7 kHz (4:1): 7 kHz−120 Hz sideband | lower |
| `image_wander` | Mean \|GR_L − GR_R\| while limiting | lower |
| `tp_worst`, `tp16_worst` | Ceiling compliance (4×, 16×) | ≤ −0.6 |
| `latency`, `rt` | Samples; realtime factor | — |

The output is a CSV of every value, a rank-weighted score (any ceiling failure means disqualification), and the Pareto front. Weights live in `kCriteria` (`cpp/tools/bench/Leaderboard.h`); change them to match your priorities.

**Corpus.**

| Group | Items | Purpose |
|---|---|---|
| Synthetic isolated | kick, bass (41–55 Hz), snare, hats (full-band), vocal (formant + vibrato), wide pad (decorrelated), piano | Each isolates one failure mode: transient shape, sub-riding, HF modulation, image |
| Synthetic mixes | EDM-style, acoustic-style | Interactions |
| Probes | 41 Hz + 1 kHz, SMPTE 60 Hz + 7 kHz | Exact distortion numbers |
| **Real stems** (`--stems`) | Your isolated kick, bass, vocal, overheads, synth bus… | Real failure modes |
| **Real mixes** (`--corpus`) | 10–20 pre-limiter mixes across genres | Ground truth |

Everything is peak-normalised so peaks sit 2 dB over the ceiling (`--over`). That reproduces your 1.5–2 dB GR workflow. Use `--over 3` to stress-test.

**Real-material set to assemble** (pre-limiter bounces, 24-bit or higher, 30–60 s excerpts of the densest section):

- **Genres:** EDM/techno (sub + kick), hip-hop (808 slides), rock (dense guitars, cymbals), acoustic/jazz (dynamic, transient piano/drums), pop vocal-forward, orchestral or cinematic (wide, low crest).
- **Known-hard cases:** a long 808 glide, sustained 30–40 Hz sine bass, hard-panned drums, mono-incompatible wide synths, sibilant vocals, bright cymbal wash, and a track you previously had trouble limiting.
- **Stems for the same songs** where you have them, so an issue heard in the mix can be isolated.
- Optional public research set: MUSDB18-HQ (mixes plus vocals/drums/bass/other stems; non-commercial research licence). It's on Hugging Face, but this cloud session's network blocks its CDN, so fetch it on your machine.

### A4. Agentic optimisation loop

An agent (or a scheduled job) can iterate safely like this:

1. Propose one change: a new component variant (opt-in, in `cpp/include/osl/stages/`) or a parameter.
2. Run L1 and L2. Any failure ⇒ reject. An opt-in variant must leave every stored render unchanged.
3. Run `osl_bench ofat` with `--iso` on the full corpus, including real material.
4. Accept only if the change is **Pareto-improving** over the current recommended preset and no metric regresses beyond a noise threshold (±0.05 LU, ±1 dB on distortion metrics).
5. Re-run `osl_tests` (zero allocations, block-size invariance) and pluginval. A rejected idea is recorded in `docs/EXPERIMENTS.md` and not kept in the engine.
6. Render the candidate plus the incumbent for human round **H2**. **No change ships on metrics alone.**

---

## B. Human-driven tests (your ears; release gate)

### B0. Setup (once per session)

- Calibrated monitoring, fixed level (e.g. 79–83 dB SPL C-weighted for pink noise at −20 dBFS RMS). Don't touch the volume during a round.
- Run `listening/listen.py`. It opens the test in the browser with every set of renders listed, plays all variants in sync, loudness-matched, shuffled behind letters, and saves the answers next to the renders. Quick mode asks for a favourite and rejects; the rating mode has sliders and a CSV export.
- Generate material: `cpp/build/osl_bench preset presets/*.json --iso --render 6 --corpus ... --stems ...`. This writes `bench_out/renders/<variant>/<clip>.wav` plus a `_reference` folder (unlimited input at the same loudness).
- **Add Pro-L 2:** render the same clips through Pro-L 2, with:
  - the same ceiling (−0.6, TP on) and the same output LUFS;
  - style Transparent/Modern, plus one Aggressive/Safe pass;
  - output saved as `renders/prol2_<style>/<clip>.wav`;
  - the bench's normalised inputs as the source (`--render` writes them to `bench_out/inputs/`; keep them out of `renders/`).

### B1. H1: Calibration and sanity (5 min)

- Listen to `_reference` vs `recommended` on 2 clips, sighted. Confirm levels sound matched and that nothing is grossly wrong.
- Listen to the `classic` preset on the sub probe. You should clearly hear sub distortion; this confirms the setup is revealing.

### B2. H2: Blind rating, MUSHRA-style (main test, ~30 min per round)

- **Variants per trial:**
  - hidden reference (`_reference`);
  - anchor (`classic`);
  - 2–4 candidates (e.g. recommended, recommended_dual, punchy, sub_safe);
  - Pro-L 2.
- **Criteria (0–100):** Overall; Punch/transients; Low-end integrity; Stereo image; Cleanliness (100 = no distortion).
- **Clips:**
  - Round A, isolated: kick, bass/808, vocal, cymbals, piano, wide pad.
  - Round B, mixes: 8–12 real mixes.
- **Rules:**
  - ≤ 25 s loops on the densest passage;
  - rate every variant before moving on;
  - post-screen: discard a session where the hidden reference scores < 90 on more than 15 % of trials.
- **Analysis:** per criterion, the median and 95 % CI per variant (bootstrap). A candidate "wins" if its CI is above the incumbent's on Overall and below it on no criterion.

### B3. H3: ABX (to confirm a difference is real)

- Use this whenever H2 shows a small preference, or before adopting any change found by the agent loop.
- Use 12–16 trials per pair. p < 0.05 (≥ 10/12 or ≥ 12/16 correct) counts as audible. The tool computes the binomial p.
- Do it on the clip where the difference was heard, and on a mix.

### B4. H4: In-session usability (the plugin, in your DAW)

Mastering 3 real projects end to end with the plugin. Checklist:

- [ ] Is Character's 0→100 sweep perceptually even? Is 50 a sensible default?
- [ ] Do Auto/Dual/Full link behave as expected on wide material? Is image wander audible?
- [ ] Is automating Input/Character click-free?
- [ ] Do the dev switches (smoother/release/window) cause only one small discontinuity when changed (an engine rebuild)?
- [ ] Is latency reported correctly (null against a bypassed duplicate track, with PDC on)?
- [ ] CPU per instance at 44.1/48/96 kHz, buffer 32–2048.
- [ ] Do state recall, bypass and offline bounce match the realtime bounce (null)?

### B5. H5: Delivery QC

Bounce 3 masters and check them with **an independent meter**, not this code:

- true peak ≤ −0.6 dBTP on a BS.1770 meter (e.g. a DAW's own meter, or iZotope Insight/RX);
- integrated LUFS within your target;
- encode to AAC 256 / MP3 320 / Opus, re-measure TP after decode, and note the margin.

---

## C. Acceptance criteria for v1.0

| Area | Gate |
|---|---|
| Ceiling | 0 overs in L1/L3 at drives of +1 to +12 dB; independent-meter QC passes on 3 masters plus codec round-trips |
| Port | Parity < −100 dB (engine) / < −120 dB (plugin); 0 audio-thread allocations; pluginval 10 passes |
| Sound | In H2 on real mixes: recommended ≥ Pro-L 2 (Transparent) on Overall, with no criterion significantly worse; low-end integrity better on sub-heavy clips |
| Usability | H4 checklist complete; Character feels even |

## D. Known open items

1. The dual release has not shown value on 6–8 s synthetic clips. Judge it on full-length real mixes (`recommended_dual`).
2. `slope_predict` costs ~2 dB of drive at equal loudness; it needs tuning before it can compete.
3. The synthetic corpus can't replace real material. **Treat the current rankings as provisional until A3 has been run with your mixes and stems.**
