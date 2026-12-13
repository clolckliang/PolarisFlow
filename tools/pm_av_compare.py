"""Compare a PresentMon CSV and an audio probe against the wrapper's present trace.

The wrapper records one `present` event per delivered frame (QPC in ms and a
coarse Y mean) when POLARISFLOW_FRC_DEBUG=1. White frames are matched to the
nearest PresentMon row, whose CPUStartQPCTime + DisplayLatency estimates when
the frame reached the screen. Audio beeps come from tools/sync_probe.py, which
shares the same QPC clock.

This is an experimental pipeline: PresentMon can contain more presents than the
wrapper delivered (player UI or composition), so the numbers need a swap-chain
and frame-identity check before they are used as evidence.
"""
import argparse
import csv
import json

import numpy as np


def last_session(path):
    sessions, current = [], None
    for line in open(path, encoding="utf-8", errors="ignore"):
        if line.startswith("# session"):
            current = []
            sessions.append(current)
        elif line.strip() and current is not None:
            current.append(line.split())
    return sessions[-1] if sessions else []


def white_runs(presents):
    runs, current = [], []
    for qpc, luma, _ in presents:
        if luma > 150:
            if current and qpc - current[-1][0] > 200:
                runs.append(current)
                current = []
            current.append((qpc, luma))
        elif current:
            runs.append(current)
            current = []
    if current:
        runs.append(current)
    return [run[0][0] for run in runs]


def pm_rows(path):
    rows = {}
    with open(path, newline="") as handle:
        for row in csv.DictReader(handle):
            try:
                cpu = float(row["CPUStartQPCTime"])
            except (TypeError, ValueError):
                continue
            latency = row.get("DisplayLatency", "NA")
            key = row.get("SwapChainAddress", "")
            rows.setdefault(key, []).append(
                (cpu, float(latency) if latency not in ("NA", "", None) else None))
    return rows


def beeps(path):
    data = json.load(open(path))
    rms = np.array(data["audio"]["rms"])
    at = np.arange(len(rms)) * 0.01 + (data["audio"]["t0"] - data["probe_start"])
    threshold = max(0.02, rms.max() * 0.3)
    out, inside = [], False
    for i, value in enumerate(rms):
        if value > threshold and not inside:
            out.append((data["probe_start"] + at[i]) * 1000)
        inside = value > threshold * 0.5
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace")
    parser.add_argument("pm_csv")
    parser.add_argument("probe_json")
    args = parser.parse_args()
    presents = [(int(p[2]), int(p[3]), 0) for p in last_session(args.trace) if p and p[0] == "present"]
    flashes = white_runs(presents)
    groups = pm_rows(args.pm_csv)
    counts = {key: len(value) for key, value in groups.items()}
    key = min(counts, key=lambda k: abs(counts[k] - len(presents)))
    rows = sorted(groups[key])
    tones = beeps(args.probe_json)
    print(f"wrapper presents={len(presents)} flashes={len(flashes)} "
          f"pm groups={counts} chosen={key} rows={len(rows)} beeps={len(tones)}")
    matched = []
    for qpc in flashes:
        candidates = [(abs(cpu - qpc), cpu + (lat or 0.0))
                      for cpu, lat in rows if abs(cpu - qpc) <= 100]
        if candidates:
            matched.append(min(candidates)[1])
    used, offsets = set(), []
    for display in matched:
        best = None
        for i, tone in enumerate(tones):
            if i in used:
                continue
            distance = abs(tone - display)
            if distance <= 1200 and (best is None or distance < best[0]):
                best = (distance, i, tone)
        if best:
            used.add(best[1])
            offsets.append(display - best[2])
    offsets = np.array(offsets)
    if len(offsets):
        print(f"offsets n={len(offsets)} mean={offsets.mean():.1f} median={np.median(offsets):.1f} "
              f"p95_abs={np.percentile(np.abs(offsets), 95):.1f} max={np.abs(offsets).max():.1f}")
    else:
        print("no paired events")


if __name__ == "__main__":
    main()
