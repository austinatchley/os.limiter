"""Ceiling and loudness of the plugin default chain at every sample rate, on the C++ engine (osl_render).

The normalised corpus is resampled to each rate and rendered over Input x Character for each variant;
reports the worst 16x true peak, points over the ceiling, loudness against the first variant, and the
realtime factor on mix_edm at +12 dB.
  python tools/rates_grid.py [--rates 44100,48000] [--variant name=k=v,k=v ...]
  e.g. python tools/rates_grid.py --variant fir48k=tp.fir=0 --variant default=
"""
import argparse
import itertools
import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tests"))
import measure as M  # noqa: E402


def parse_variant(text):
    """"name=k=v,k=v" -> (name, [settings])"""
    name, _, settings = text.partition("=")
    return name, [setting for setting in settings.split(",") if setting]


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rates", default="44100,48000,88200,96000,176400,192000")
    parser.add_argument("--gains", default="0,6,12,18,24")
    parser.add_argument("--chars", default="0,0.5,1")
    parser.add_argument("--variant", action="append", type=parse_variant)
    return parser.parse_args()


def measure_grid(signals, grid, settings, fs):
    """(16x true peaks, loudness) of every (name, input gain, character) in `grid`."""
    def measure(point):
        name, gain, character = point
        y = M.render(signals[name], [*settings, f"input_gain_db={gain}", f"character={character}"], fs)
        return M.true_peak_ref_db(y), M.lufs_i(y, fs)

    return np.array(M.in_parallel(measure, grid)).T


def loudness_change(loudness, first):
    change = loudness - first
    return f"{change.mean():+.4f} / {change[np.argmax(np.abs(change))]:+.4f} LU"


def main():
    args = parse_args()
    items = M.normalise(M.load_fixtures())
    print("| rate | variant | worst 16x TP | over | loudness vs first: mean / worst | realtime (mix_edm +12) |")
    print("|---|---|---|---|---|---|")
    for fs in map(int, args.rates.split(",")):
        signals = {name: M.resampled(x, fs) for name, (x, _) in items.items()}
        grid = list(itertools.product(signals, args.gains.split(","), args.chars.split(",")))
        first = None
        for name, extra in args.variant or [("default", [])]:
            settings = M.PLUGIN_DEFAULT + extra
            peaks, loudness = measure_grid(signals, grid, settings, fs)
            change = "" if first is None else loudness_change(loudness, first)
            first = loudness if first is None else first
            speed = max(M.realtime_factor(signals["mix_edm"], [*settings, "input_gain_db=12"], fs) for _ in range(3))
            over = int((peaks > M.CEILING_DB).sum())
            print(f"| {fs} | {name} | {peaks.max():+.3f} | {over}/{len(peaks)} | {change} | x{speed:.0f} |", flush=True)


if __name__ == "__main__":
    main()
