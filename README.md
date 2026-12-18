# os.limiter: zero-lookahead mastering limiter by os.10 (prototype)

A component-based mastering limiter. Python is the reference used to validate the DSP; the C++ engine and the JUCE plugin are **bit-exact ports** of it (nulls of −150 dB or deeper).

![plugin](docs/plugin_ui.png)

## The idea in one diagram

```
in ─► Input ─► [detector] → [linker] → [window] → [release] → [smoother] ──► × g1 ─► [TP stage] ─► out
               stage 1: zero lookahead, smooth (C¹/C²) gain, sub-safe hold     stage 2: 0.73 ms, sidechain-only 4x,
                                                                               HF-adaptive guard, strict ceiling
```

Every `[slot]` holds a swappable component:

| Slot | Variants (★ = recommended) |
|---|---|
| detector | ★`bass_aware` (threshold drops when sub dominates), `peak`, `slope_predict`, `true_peak` (4x interpolated; adds 10 samples of latency) |
| linker | ★`correlation` (AL-1-style thr/min/max/slope), `dual_mono`, `fixed`, `mid_weighted` |
| window | ★`lf_tracked` (wavelength-aware hold; opt-in `lf_path=1` adds an x42-dpl-style 500 Hz low-passed path held 16 ms), `fixed`, `note`, `none` |
| release | ★`one_pole`, `dual` (fast + sustain), `crest` (program-dependent) |
| smoother | ★`cascade` order 3 (critically damped, C²), `cascade` 1–2, `smoothstep`, `raised_cosine`, `slew_jerk`, `none` |
| tp | ★`lookahead_hann`, `none`; plus `softclip_os` (clips at 4x, then `lookahead_hann`) and `hard_clip` (for comparison) |

`python -m oslimiter.bench list` prints them all with one-line descriptions. Every component exists in both the Python reference and the C++ engine; the plugin's dev switches expose smoother, release and window.

**Adding a variant:**

1. Write a class in `oslimiter/components.py` decorated with `@register(slot, name)`. It's then available to presets, the CLI and the benchmark.
2. Benchmark it.
3. If it earns its place, port it to `cpp/include/osl/Components.h` and add it to the slot's `std::variant` in `Limiter.h`. `tests/test_parity.py` will tell you when the port is exact.

## Layout

```
oslimiter/           Python reference: core (registry/chain), components, kernels (numba), analysis, corpus, bench
presets/             JSON presets (recommended, recommended_dual, punchy, sub_safe, al1_style, classic)
grids/               benchmark grids
cpp/include/osl/     header-only C++17 engine (no JUCE dependency); TpFir.h is generated from oslimiter/tpfir.py
cpp/tools/           osl_render: offline renderer (parity, CPU, batch renders); osl_meter: C++ loudness/TP meter CLI;
                     osl_process: C++ port of the CLI (`python -m oslimiter`); osl_bench: C++ port of the benchmark;
                     osl_analyze: the analysis metrics on an in/out pair
fixtures/            the synthetic corpus as WAV + manifest, Python bench results the C++ bench must match, and
                     analysis/: short limiter clips with Python's metric values (osl_analyze --check, no Python)
cpp/tests/           C++ tests: block-size invariance, zero allocations, automation fuzz
plugin/              JUCE 8 plugin (VST3/AU/Standalone), osl_host_render (renders through the real binary), osl_shootout,
                     osl_ui_snapshot (plays a file through the processor and renders the editor to PNG)
listening/           listen.py opens the blind listening test: favourites, MUSHRA-style rating, ABX; loudness-matched
tests/               pytest: properties (71), C++ parity (26), plugin parity (11), meters vs Python (15)
DESIGN.md            DSP research and rationale; TESTING.md: the full agentic + human test plan
legacy/              the first single-file prototype (kept for its --compare tool)
```

## Quick start (on your machine)

```bash
pip install numpy scipy soundfile numba pandas tabulate pytest pyebur128
```

```bash
python -m oslimiter mix.wav out.wav --preset presets/recommended.json --gain 2 --null removed.wav --gr gr.wav
```

```bash
python -m oslimiter mix.wav out.wav --preset presets/recommended.json --set character=0.8 --set release.type=dual
```

`cpp/build/osl_process` takes the same arguments (WAV, AIFF or FLAC in) and gives the same output from the C++ engine.

Benchmark your own material at equal loudness and render for blind listening:

```bash
python -m oslimiter.bench preset presets/*.json --iso --corpus '~/mixes/*.wav' --stems '~/stems/**/*.wav' --render 6
```

`cpp/build/osl_bench` takes the same arguments and writes the same files, several times faster. It reads WAV, AIFF and FLAC and takes the synthetic corpus from `fixtures/corpus`. `tests/test_bench.py` checks it against stored Python results.

Then run the blind listening test:

```bash
listening/listen.py            # or: listening/listen.py path/to/run
```

It opens in your browser with every set of renders listed, newest first. Versions are loudness-matched and hidden behind letters; answers are saved next to the renders in `listening_results.json`. A set is any folder in `tmp/`, `bench_out/` or `~/os.limiter-shootout*` with `renders/<version>/<song>.wav`; an optional `note.txt` beside `renders/` is shown above the test.

To compare with Pro-L 2, drop its renders into `bench_out/renders/prol2/` with the same file names; render them from the sources in `bench_out/inputs/`.

Build and test the C++ engine:

```bash
cmake -S cpp -B cpp/build -DCMAKE_BUILD_TYPE=Release && cmake --build cpp/build -j && cpp/build/osl_tests
```

```bash
python -m pytest tests -q
```

Build the plugin. JUCE is fetched automatically, or pass `-DJUCE_DIR=...`. On macOS this produces AU, VST3 and Standalone:

```bash
cmake -S plugin -B plugin/build -DCMAKE_BUILD_TYPE=Release && cmake --build plugin/build -j
```

## Windows (with WSL)

WSL is Linux, so anything built inside it is a Linux binary: your DAW, Pro-L 2 and Ozone can't load it. The rule:

- **Build the plugin and `osl_host_render` natively on Windows.** Either download them ready-built (GitHub → Actions → latest `build` run → `os-limiter-windows` artifact), or build with Visual Studio 2022 (Desktop C++ workload) and CMake:

  ```bash
  cmake -S plugin -B plugin/build
  ```

  ```bash
  cmake --build plugin/build --config Release --parallel --target OsLimiter_VST3 OsLimiter_Standalone osl_host_render osl_shootout osl_plugin_selftest
  ```

  Copy `plugin/build/OsLimiter_artefacts/Release/VST3/os-limiter.vst3` into `C:\Program Files\Common Files\VST3`.
- **Python can run in WSL or in Windows.** From WSL, the shootout calls the Windows `osl_host_render.exe` and converts every path for it. Keep the repo on the Windows drive (for example `C:\dev\os.limiter`, which is `/mnt/c/dev/os.limiter` in WSL) so both sides see the same files.
- Use `shootouts/mastering_shootout_windows.json`. Its plugin paths are the standard `C:\Program Files\Common Files\VST3\...` locations; confirm them and the parameter names with:

  ```bash
  ./plugin/build/osl_host_render_artefacts/Release/osl_host_render.exe "C:\Program Files\Common Files\VST3\FabFilter Pro-L 2.vst3" --list-params
  ```

- In WSL, the Python tests that compile C++ (`test_parity`, `test_meters`) use the Linux toolchain as usual, so `pytest` works there.

## Plugin controls

| Control | Mapping |
|---|---|
| Input | −12…+24 dB, 20 ms glide |
| Ceiling | −3…0 dBTP (default −0.6). The stage-1 threshold sits 1 dB above it, so the TP stage takes the last dB, and drops to 0.3 dB below it when content under 150 Hz dominates, which keeps sustained sub clean |
| Output | −24…0 dB after the limiter, 20 ms glide. Level only: the limiting does not change, and it cannot raise peaks over the ceiling |
| Gain Match | Turns the output down by the Input boost (Input +8 → −8 dB, on top of Output), to hear the limiting without the added loudness. It does nothing when Input is at or below 0. Switch it off for the final master |
| Character | 0–100 %. Left: loud. The stage-1 threshold rises by up to 1.2 dB, so the true-peak stage shaves short peaks and the mix stays up. Right: clean lows. The hold grows to the wavelength-tracked value (5–20 ms) with a quick release. Release 20→35→45 ms, smoother τ 0.25→0.42→1.2 ms (at 0, 50 and 100 %) |
| Stereo Link | Auto (correlation, 50–100 %), Dual Mono, Full |
| dev: smoother / release / window | Non-automatable A/B switches. Each change builds a new engine off the audio thread and swaps it in atomically |

Latency is 35 samples (0.73 ms) at 48 kHz, the same for every engine variant.

## Presets and A/B

- **Presets**: eight factory presets: Default, Transparent, Punchy, Sub-Safe, Streaming -1 dBTP, Wide Image, Locked Image and Vintage Smooth. They are also exposed to hosts as programs. Presets never touch Input, Output or Gain Match, so browsing them never jumps the level. Use **SAVE** to name a user preset inline. User presets are `.oslpreset` XML files in the user app-data folder (`~/Library/Application Support/os.10/os.limiter/Presets` on macOS); the menu can reveal it. A `*` marks edited settings.
- **A/B**: two complete snapshots, Input, Output and Gain Match included. Click the other letter to switch; `A → B` copies the active side over. Both slots and the preset name are saved with the session. Older sessions load unchanged.
- `osl_plugin_selftest` checks presets, A/B, state round-trips and the Output stage on the real processor.

## Shootout against other limiters (Pro-L 2, ...)

`oslimiter/shootout.py` renders any VST3/AU (AU on macOS) through `osl_host_render`. It drives each contender to the same integrated LUFS by bisecting that plugin's own gain parameter, then measures every render black-box (TP 4x/16x, PLR, punch, estimated gain modulation and image wander). The renders go in the layout `listening/blind_test.html` reads. A `sweep` entry turns one plugin into several contenders, for example every Pro-L 2 style:

```bash
plugin/build/osl_host_render_artefacts/Release/osl_host_render "/Library/Audio/Plug-Ins/VST3/FabFilter Pro-L 2.vst3" --list-params
```

```bash
python -m oslimiter.shootout shootouts/prol2_styles.json --corpus '~/mixes/*.wav' --target -9 --out shootout_out
```

For one mix in every version (os.limiter at three Character settings, all eight Pro-L 2 styles, Ozone 11 Maximizer IRC modes), all matched to the same loudness:

```bash
python -m oslimiter.shootout shootouts/mastering_shootout.json --corpus ~/mixes/song.wav --target -9 --out prints_song
```

`prints_song/prints/` then holds `song__<version>.wav` (24-bit by default) to drag into a session. `prints_song/renders/` feeds the blind test, and `prints_song/shootout.md` has the measurements.

Check the parameter names and values against `--list-params` first, because value-text parsing is plugin-specific. `shootouts/self_test.json` runs the pipeline with only our plugin.

`osl_shootout` is the same tool in C++ (same config files, options and outputs). It hosts the plugins in its own process, so on Windows it needs neither Python nor WSL path translation. Input files can be WAV, AIFF or FLAC, and without `--corpus` it uses the synthetic mixes in `fixtures/corpus`:

```bash
plugin/build/osl_shootout_artefacts/Release/osl_shootout shootouts/mastering_shootout_windows.json --corpus "C:/mixes/song.wav" --target -9 --out prints_song
```

`tests/test_shootout.py` checks it against the Python tool on `self_test.json`: identical renders and prints, same measurements.

## The interface

Every number on the panel is measured, not estimated:

- **LCD**: BS.1770-4 momentary, short-term and gated integrated loudness of the output. The C++ meter matches the Python reference within 0.05 LU. It also shows true-peak max (4x, same interpolator as the TP stage; read after Output and Gain Match; turns red if the limiter itself ever exceeds the ceiling) and held gain reduction. The telemetry strip shows the engine's live internal state: the current hold window (ms), the stereo link amount the correlation linker is applying, L/R correlation, and the TP stage's activity. Click the LCD to cycle the main readout; double-click to reset integrated and TP max.
- **History**: 8 s of output level (input as an outline), stage-1 GR from the top in amber, and the TP stage's extra reduction stacked in coral. Ideally the coral is rare.
- **Gain response**: the Character panel runs a private copy of the current engine on a 55 Hz burst whenever Character or an engine switch changes, and plots its gain. Low Character shows gain ripple inside each bass cycle; high Character shows one smooth movement. This is the sub-bass window, made visible.
- **Meters**: input peak (post gain), stage-1 GR, TP-stage GR, output true peak with a ceiling tick, which moves down with Output and Gain Match. The audio thread folds peaks into atomics and the UI takes and resets them, so no transient is missed between frames.
- The editor scales freely (75–200 %, fixed aspect) and is entirely vector-drawn. Every control has a tooltip explaining what it does to the signal.

Re-render the screenshot from any audio file (on Linux, run under Xvfb):

```bash
plugin/build/osl_ui_snapshot_artefacts/Release/osl_ui_snapshot mix.wav docs/plugin_ui.png 8 2 character=50
```

## Results so far (synthetic corpus; provisional until run on your mixes)

These are equal-loudness comparisons (`--iso`). Each preset's drive is adjusted per signal to hit the same LUFS. The `drive` column is the extra input gain that costs. At this drive, all 6 presets hold −0.6 dBTP on both the 4× meter and the 16× reference (re-measured after the true-peak FIR fix, with `osl_bench`: worst −0.62 on 4×, −0.63 on 16×). The default sound also holds −0.6 dBTP on the 16× reference at much heavier drive: `tests/test_ceiling_corpus.py` checks every fixture signal at Input 0 to +24 dB and Character 0/50/100 (issue #1).

| preset | drive | punch | sub H3 (41 Hz) | sub IMD | SMPTE IMD | image wander |
|---|---|---|---|---|---|---|
| **recommended** | 0.00 dB | −0.34 | −50.1 dB | −52.9 dB | −61.4 dB | 0.04 dB |
| sub_safe | +0.16 dB | −0.29 | −85.4 dB | −86.5 dB | −93.4 dB | 0.04 dB |
| al1_style | +1.78 dB | +0.28 | −59.5 dB | −49.5 dB | −87.7 dB | 0.32 dB |
| classic | +0.89 dB | 0.00 | −40.3 dB | −43.8 dB | −46.3 dB | 0.00 dB |
| recommended_dual | +0.31 dB | −0.33 | −52.9 dB | −55.6 dB | −62.8 dB | 0.04 dB |
| punchy | −0.14 dB | −0.38 | −40.0 dB | −42.2 dB | −48.0 dB | 0.02 dB |

`al1_style` and `classic` are fixed reference points: they keep the `peak` detector and a 63 ms release.

Main findings:

1. **Character is the real trade-off.** Left gives more loudness for the same Input by shaving peaks, at the cost of softer transients. Right holds the gain over each bass cycle: going from 0 to 100 drops 41 Hz H3 from about −33 dB to −85 dB. The release stays quick (45 ms), so at moderate loudness it costs little drive; pushed very loud, it holds the mix down more than the left does.
2. A **3-pole critically damped smoother** beats 2-pole, smoothstep, raised-cosine and slew/jerk on modulation and IMD.
3. **Wavelength-tracked windows** beat fixed or note-based windows by about 11–15 dB on sub H3 at the same Character.
4. A strict TP ceiling is impossible with zero total latency. The 0.73 ms TP-only stage achieves it while stage 1 stays zero-lookahead. 4× detection alone under-reads near Nyquist, which the HF-adaptive guard fixes. It costs nothing measurable on normal mixes.
