"""Compare two sync_probe captures: per-event video-minus-audio offsets.

Both captures must use the same probe build (one process clock for window luma
and loopback audio). Use --seeks to drop events around the seek schedule.
"""
import argparse
import json

import numpy as np


def events(path):
    data = json.load(open(path))
    luma = np.array(data["luma"])
    times, values = luma[:, 0], luma[:, 1]
    threshold = np.median(values) + 0.4 * (values.max() - np.median(values))
    runs, start = [], None
    for i, value in enumerate(values):
        if value > threshold and start is None:
            start = i
        elif value <= threshold and start is not None:
            runs.append((times[start], times[i - 1]))
            start = None
    if start is not None:
        runs.append((times[start], times[-1]))
    flashes = [a for a, b in runs if 0.08 <= b - a <= 1.0]

    audio = data["audio"]
    rms = np.array(audio["rms"])
    at = np.arange(len(rms)) * 0.01 + (audio["t0"] - data.get("probe_start", audio["t0"]))
    limit = max(0.02, rms.max() * 0.3)
    beeps, inside = [], False
    for i, value in enumerate(rms):
        if value > limit and not inside:
            beeps.append(at[i])
            inside = True
        elif value <= limit * 0.5:
            inside = False
    n = min(len(flashes), len(beeps))
    return np.array([(flashes[i] - beeps[i]) * 1000.0 for i in range(n)]), flashes[:n]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("passthrough")
    parser.add_argument("interpolated")
    parser.add_argument("--seeks", default="", help="comma separated seek times in seconds")
    args = parser.parse_args()
    pass_offset, _ = events(args.passthrough)
    frc_offset, frc_times = events(args.interpolated)
    n = min(len(pass_offset), len(frc_offset))
    diff = frc_offset[:n] - pass_offset[:n]
    seeks = [float(x) for x in args.seeks.split(",") if x]
    mask = np.array([not any(abs(t - s) < 1.0 or s <= t <= s + 2.0 for s in seeks)
                     for t in frc_times[:n]]) if seeks else np.ones(n, dtype=bool)
    for label, sample in (("all", diff), ("stable", diff[mask])):
        if not len(sample):
            continue
        print(f"{label}: n={len(sample)} mean={sample.mean():.1f} median={np.median(sample):.1f} "
              f"p95_abs={np.percentile(np.abs(sample), 95):.1f} max_abs={np.abs(sample).max():.1f}")
    print("diffs_ms:", [round(float(x), 1) for x in diff])


if __name__ == "__main__":
    main()
