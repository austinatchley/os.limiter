# Limiter philosophy

What os.limiter is trying to do, the rules it follows, and what each rule costs. Use it to judge a change: if a change breaks a rule here, the PR should say so and say why it's worth it. The maths is in [DESIGN.md](../DESIGN.md), and the measurements behind each rule are in [EXPERIMENTS.md](EXPERIMENTS.md).

## The aim

os.limiter is the last processor on a master. It should make a finished mix louder, hold a true-peak ceiling, and otherwise leave the mix as it was: the low end stays solid, hits stay hits, and nothing ducks after a peak. It's designed around 1.5–2 dB of gain reduction, at −7 to −12 LUFS with a −0.6 dBTP ceiling.

## Two stages, two jobs

A limiter has to sound good and it has to be safe, and those two goals want different timing. So they are separate stages.

| | Main stage | True-peak stage |
|---|---|---|
| Job | Loudness and feel | The ceiling |
| Lookahead | None | 0.5 ms, plus the detector filter's delay (0.73 ms in total at 48 kHz) |
| Timing | Set by Character and by the bass in the music | Fixed |
| May it miss a peak? | Yes, by design | No |

## The rules

### 1. The main stage never looks ahead

A limiter with lookahead turns the music down before the hit arrives. Bass cycles are long, so what gets ducked in that moment is mostly the bass. Our main stage reacts only to what has already happened, so the front of a hit reaches the true-peak stage before the main stage has turned down. This is the central idea we share with Naturl Audio's AL-1.

**This is a choice about feel, not a win on the meters.** We tested 1.3–2.6 ms of lookahead in the main stage. High-frequency gain modulation improved by 4–8 dB, loudness didn't change, and measured punch fell only slightly (−0.371 to −0.380). We still said no, because zero lookahead is the point of the design ([§6](EXPERIMENTS.md#6-main-stage-lookahead-gain-path-audit-measured-rejected)).

### 2. The ceiling is a promise

With no lookahead at all, a strict true-peak ceiling is impossible: the first samples of a sudden hit are already out. So the second stage gets a very short lookahead, and it holds the ceiling by construction. It finds the lowest gain needed over its window, then smooths with a filter no longer than that window. The gain is therefore always at or below what the detected peaks need.

The remaining risk is a peak the detector doesn't see. We check that against a separate, stricter 16x meter, on music, steady tones and several sample rates. An overshoot is a bug, even if nobody would hear it.

### 3. Bass sets the timing

If the gain recovers between two halves of a bass cycle, it wobbles at twice the bass frequency, and that wobble is distortion. So the main stage measures the wavelength of the low end and holds the gain long enough to cover it, up to 20 ms. Character sets how much of that hold is used. From Character 0 to 100, the third harmonic on a 41 Hz tone drops from about −33 dB to −85 dB.

The hold only looks backwards, so it adds no latency and doesn't break rule 1.

### 4. Let go quickly

After a peak, the mix should come straight back up. A mix that stays held down after each hit sounds smaller, however clean it measures. The release is 20–45 ms, and the hold is only as long as the bass needs (5 ms at most when there is none).

This also tells us how to read the numbers. Our punch metric compares each hit with what follows it, so it can go up because the music *after* the hit was pushed down. That isn't more punch, so we don't take a higher score on its own as an improvement ([§8](EXPERIMENTS.md#8-bass_aware-raise_db-sweep-measured-default-kept)).

### 5. Change the gain smoothly, and change nothing else

The default chain only multiplies the audio by a gain. It has no clipper or saturator, and the audio never passes through the oversampling filters, which feed only the peak detector. The gain itself has no corners: a three-pole smoother shapes it in the main stage and a Hann window in the true-peak stage. Corners in the gain spread distortion into the highs.

Clipping is a sound, so it's an option (`softclip_os`), never something the default does quietly.

### 6. Give each stage the work it does well

On most material, the main stage's threshold sits 1 dB *above* the ceiling at Character 50 and up, and higher towards 0. The true-peak stage then shaves the tips of short peaks, which is quicker than turning the whole mix down for them. At Character 50 this saves 0.77 dB of drive at equal loudness and cuts low-frequency gain modulation by about 4 dB.

It's a different choice from AL-1, whose true-peak limiter only catches overs. It also has a limit: the true-peak stage is too fast for sub and would distort it. When the low end dominates, the threshold drops back to 0.3 dB below the ceiling and the main stage takes over.

### 7. Keep the image still, without tying the sides together

Left and right share gain reduction in proportion to how alike they are. Centred material is fully linked, so it doesn't drift. Wide material is linked by half, so a hard-panned hit doesn't pull the other side down as far.

### 8. A few controls, each a real trade

Character is the main one, and neither end is "better":

- **Left:** louder for the same Input, with softer transients and more low-end distortion.
- **Right:** cleaner lows, but pushed hard it holds the mix down more.

The rest of the timing follows from Character and the music. Gain Match is there because louder nearly always seems better, and a limiter should be judged without that help.

## How we decide

1. **Compare at equal loudness.** Otherwise the louder version wins.
2. **Measure first, then listen, and the ear decides.** Measurements narrow the options and catch faults. The default sound changes only when Austin says so.
3. **Test on what could break it, not only on music we have.** Tones, noise, hostile input and every sample rate have all found faults that the music corpus didn't.
4. **Simple wins ties.** A new component has to earn its place in the default chain. Adaptive attack worked as described but gained almost nothing, so it isn't in.
5. **Write down what failed.** The rejected ideas are in [EXPERIMENTS.md](EXPERIMENTS.md) with their numbers, so nobody has to run them again.

## What we give up

- **Some transient tip.** The front of a hit goes to a 0.5 ms stage, so heavy drive softens it.
- **Zero latency.** The ceiling costs 0.73 ms at 48 kHz.
- **The last bit of loudness.** We don't clip by default, and a clipper can go louder.
- **Certainty about taste.** The current default rests on one listener and two songs, blind and at equal loudness (74 against 65 and 54 for the alternatives, and the lowest of the three on low end). It is a good starting point, not a proven preference. The listening plan in [TESTING.md](../TESTING.md) is how we would firm it up.
