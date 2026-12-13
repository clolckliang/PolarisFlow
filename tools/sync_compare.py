"""Compare two sync_probe captures: per-event video-minus-audio offsets.

Both captures must use the same probe build (one process clock for window luma
and loopback audio). Onsets are estimated at the threshold crossing between
samples, which removes the half-sample lag of a plain "first sample above
threshold" detector.

Use --seeks to drop events around the seek schedule.
"""
import argparse
import json

import numpy as np


def crossing_onsets(times, values, threshold, minimum, maximum):
    onsets = []
    i = 0
    while i < len(values):
        if values[i] <= threshold:
            i += 1
            continue
        j = i
        while j + 1 < len(values) and values[j + 1] > threshold:
            j += 1
        if minimum <= times[j] - times[i] <= maximum:
            if i > 0 and values[i - 1] <= threshold:
                frac = (threshold - values[i - 1]) / max(1e-9, values[i] - values[i - 1])
                onsets.append(times[i - 1] + frac * (times[i] - times[i - 1]))
            else:
                onsets.append(times[i])
        i = j + 1
    return onsets


def events(path):
    data = json.load(open(path))
    luma = np.array(data["luma"])
    times, values = luma[:, 0], luma[:, 1]
    base = np.median(values)
    flashes = crossing_onsets(times, values, base + 0.4 * (values.max() - base), 0.08, 1.0)

    audio = data["audio"]
    rms = np.array(audio["rms"])
    at = np.arange(len(rms)) * 0.01 + (audio["t0"] - data.get("probe_start", audio["t0"]))
    beeps = crossing_onsets(at, rms, max(0.02, rms.max() * 0.3), 0.03, 0.5)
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
