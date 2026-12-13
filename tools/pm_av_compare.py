"""Offline PresentMon / audio correlation for the AV sync investigation.

Matches white-flash frames from the wrapper trace to PresentMon presents and to
loopback beeps. The PresentMon semantics follow the vendor documentation:

    C = CPUStartQPCTime            (CPU frame work start)
    P = C + CPUBusy                (approximate Present call time)
    D = C + DisplayLatency         (estimated display time)

A flash is only accepted when exactly one present candidate lies in the
Receive window; otherwise it is reported as ambiguous. Frame identity is still
not proven, so the result must be treated as diagnostic, not as AV-05 evidence.
"""
import argparse
import csv
import json

import numpy as np


def read_sessions(path):
    sessions, header, current = [], None, None
    for line in open(path, encoding="utf-8", errors="ignore"):
        if line.startswith("# session"):
            pid = None
            for token in line.split():
                if token.startswith("pid="):
                    pid = int(token.split("=")[1])
            current = []
            sessions.append((pid, current))
        elif line.strip() and current is not None:
            current.append(line.split())
    return sessions


def white_runs(presents):
    """Hysteresis on luma, split on media PTS gaps rather than wall-clock gaps."""
    runs, current, state = [], [], "black"
    for qpc, luma, pts in presents:
        if state == "black" and luma >= 150:
            current = [(qpc, pts)]
            state = "white"
        elif state == "white":
            if luma <= 100:
                runs.append(current)
                current, state = [], "black"
            elif current and pts - current[-1][1] > 400_000:
                runs.append(current)
                current = [(qpc, pts)]
            else:
                current.append((qpc, pts))
    if current:
        runs.append(current)
    return runs


def pm_rows(path):
    rows = []
    with open(path, newline="") as handle:
        for row in csv.DictReader(handle):
            try:
                cpu = float(row["CPUStartQPCTime"])
                busy = float(row["CPUBusy"])
            except (KeyError, TypeError, ValueError):
                continue
            latency = row.get("DisplayLatency", "NA")
            displayed = row.get("DisplayedTime", "NA")
            if latency in ("NA", "", None) or displayed in ("NA", "", None):
                continue
            if float(displayed) <= 0:
                continue
            rows.append({
                "present": cpu + busy,
                "display": cpu + float(latency),
                "mode": row.get("PresentMode", ""),
            })
    rows.sort(key=lambda r: r["present"])
    return rows


def beeps(path):
    data = json.load(open(path))
    rms = np.array(data["audio"]["rms"])
    at = np.arange(len(rms)) * 0.01 + (data["audio"]["t0"] - data["probe_start"])
    threshold = max(0.02, rms.max() * 0.25)
    out, inside = [], False
    for i, value in enumerate(rms):
        if value > threshold and not inside:
            out.append((data["probe_start"] + at[i]) * 1000.0)
        inside = value > threshold * 0.5
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace")
    parser.add_argument("pm_csv")
    parser.add_argument("probe_json")
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--window", type=float, default=None,
                        help="override the present window (ms); default uses Receive duration + 1 ms")
    args = parser.parse_args()

    sessions = read_sessions(args.trace)
    match = [s for pid, s in sessions if pid == args.pid]
    if not match:
        print(f"no trace session for pid {args.pid}; sessions={[(p, len(s)) for p, s in sessions]}")
        return 1
    events = match[-1]
    # Each delivery logs a receive event followed by its present event; the
    # receive duration bounds the window in which the Present call happened.
    presents, last_receive_us = [], 0
    for event in events:
        if not event:
            continue
        if event[0] == "receive":
            try:
                last_receive_us = int(event[3])
            except (IndexError, ValueError):
                last_receive_us = 0
        elif event[0] == "present":
            presents.append((int(event[2]), int(event[3]), int(event[4]), last_receive_us))
    runs = white_runs([(q, luma, pts) for q, luma, pts, _ in presents])
    rows = pm_rows(args.pm_csv)
    tones = beeps(args.probe_json)
    print(f"pid={args.pid} presents={len(presents)} flashes={len(runs)} pm={len(rows)} beeps={len(tones)}")

    accepted, ambiguous, unmatched = [], 0, 0
    durations = {q: dur for q, _, _, dur in presents}
    for run in runs:
        qpc, pts = run[0]
        window = args.window if args.window is not None else 1.0 + durations.get(qpc, 0) / 1000.0
        candidates = [r for r in rows if qpc - 0.5 <= r["present"] <= qpc + window]
        if len(candidates) == 1:
            accepted.append((qpc, pts, candidates[0]["display"]))
        elif len(candidates) > 1:
            ambiguous += 1
        else:
            unmatched += 1
    print(f"accepted={len(accepted)} ambiguous={ambiguous} unmatched={unmatched}")

    used, pairs = set(), []
    for qpc, pts, display in accepted:
        best = None
        for i, tone in enumerate(tones):
            if i in used:
                continue
            distance = abs(tone - display)
            if distance <= 300 and (best is None or distance < best[0]):
                best = (distance, i, tone)
        if best:
            used.add(best[1])
            pairs.append((pts, display - best[2]))
    if pairs:
        offsets = np.array([p[1] for p in pairs])
        print(f"paired={len(pairs)} mean={offsets.mean():.1f} median={np.median(offsets):.1f} "
              f"p95_abs={np.percentile(np.abs(offsets), 95):.1f} max={np.abs(offsets).max():.1f}")
        for pts, offset in pairs:
            print(f"  pts={pts/1000:8.2f} ms offset={offset:+.1f}")
    if ambiguous:
        print("FRAME_IDENTITY_AMBIGUOUS")
    print("NOTE: PresentMon has no content identity; treat these numbers as diagnostic only.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
