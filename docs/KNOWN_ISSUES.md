# Known issues and bugs found

Found while porting the rest of the Python reference to C++ (branch `port-python-to-cpp`). Open items link to their GitHub issue, which has the full measurements and options.

## Open

| # | Issue | Severity | Changes the sound to fix? |
|---|---|---|---|
| [#1](https://github.com/austinatchley/os.limiter/issues/1) | True peak exceeds the -0.6 dBTP ceiling on the 16x meter at heavy drive (-0.547 dBTP) | High: delivery compliance | Yes |
| [#2](https://github.com/austinatchley/os.limiter/issues/2) | `lf_tracked`: first half-period measured from stream start, not a zero crossing | Low: first ~0.5 s only | Yes, slightly |
| [#3](https://github.com/austinatchley/os.limiter/issues/3) | `bench --iso` reports a `drive_db` that was never rendered when the search does not converge | Low: tooling | No |
| [#4](https://github.com/austinatchley/os.limiter/issues/4) | Character 100 cannot reach -9 LUFS on the EDM mix even at +24 dB of Input | Question | Maybe |
| [#5](https://github.com/austinatchley/os.limiter/issues/5) | Bench leaderboard order of exactly tied scores depends on numpy's sort | Low: tooling | No |

### #1 in short
With the plugin's default sound, the synthetic EDM mix (`fixtures/corpus/mix_edm.wav`) reaches -0.547 dBTP on the 16x reference meter at +12 to +18 dB of Input. A 4x BS.1770 meter reads -0.63 for the same render. The TP stage detects at 4x, which can under-read inter-sample peaks of 10-19 kHz content; `hf_guard_db` only covers content above 19 kHz.

| `tp.guard_db` | 16x TP on mix_edm at +13.22 dB |
|---|---|
| 0.05 (default) | -0.547 |
| 0.08 | -0.577 |
| 0.10 | -0.597 |
| 0.15 | -0.647 |

At the bench's drive (2 dB over the ceiling) every preset holds -0.6 dBTP: worst -0.62 on 4x and -0.63 on 16x. The defaults are unchanged; the fix is the owner's decision.

## Fixed in this branch

### `true_peak` detector: start-up mismatch between the Python reference and a streaming engine
With `align=True` a streaming engine must delay the audio by the interpolator's lookahead (10 samples), so every stage after the detector sees 10 leading zeros. The Python chain processed the input in place. For stages with start-up state this differs: `lf_tracked` counts time from the first sample (issue #2), so on signals with low end from the start the C++ output differed from Python at about -78 dB for the first half second.

Fix: components can declare `input_delay()`, and `Chain.process` pads the input, lets the stage shift `ctx.x`, and trims outputs and traces back to the input timeline. `align=True` always uses the filter's lookahead; `filter_latency` applies to `align=False` only. `probe_sub41` is now a parity signal and fails both aligned `true_peak` combos without the fix.

### `true_peak` detector: reported latency was 6 samples, the filter reads 10 ahead
scipy's default `resample_poly` filter spans ±10 input samples for any oversampling factor. The detector reported 6 samples of latency, so with `align=False` it still read 4 samples of the future. Default `filter_latency` is now 10.

### `softclip_os` TP stage: edges and latency
The stage resampled the whole file without padding, so its first and last samples were filtered against nothing, unlike a streaming engine, and it reported 12 samples of latency against a true 20 (10 up, 10 down). It now zero-pads 10 samples on each side and reports 20. Its `filter_latency` parameter was removed.

### README claims
- The component table listed `true_peak`, `note`, `softclip_os` and `hard_clip` as Python only; all are in the C++ engine now.
- "All 6 presets hold -0.6 dBTP on the 16x reference" predated the true-peak FIR fix. Re-measured with `osl_bench` it holds at the bench's drive, but not at heavy drive (#1).

## Measurement notes
- The C++ engine runs in float32 audio I/O, like the plugin. `python -m oslimiter.bench --f32` models that, so the stored Python results in `fixtures/expected` can be compared with `osl_bench` to 1e-9 relative instead of a float32-sized tolerance.
