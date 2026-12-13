"""Offline PresentMon / audio correlation for the AV sync investigation.

Matches white-flash frames from the wrapper trace to PresentMon presents and to
loopback beeps. PresentMon semantics used here:

    C = CPUStartQPCTime            (CPU frame work start)
    P = C + CPUBusy                (approximate Present call time)
    D = C + DisplayLatency         (estimated display time)

A flash is accepted only when exactly one present candidate lies inside the
Receive window; otherwise it is reported as ambiguous. PresentMon has no
content identity, so accepted rows are still only a time candidate, not proof
that the present carried the flash. Run with --selftest for a synthetic check.
"""
import argparse
import csv
import json
import os
import tempfile

import numpy as np

FLASH_PERIOD_MS = 2002.0


def read_sessions(path):
    sessions = []
    current = None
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
            rows.append({"present": cpu + busy, "display": cpu + float(latency)})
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


def analyze(trace, pm_csv, probe_json, pid, window=None):
    sessions = read_sessions(trace)
    match = [s for sid, s in sessions if sid == pid]
    if not match:
        raise SystemExit(f"no trace session for pid {pid}")
    events = match[-1]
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
    rows = pm_rows(pm_csv)
    tones = beeps(probe_json)
    durations = {q: dur for q, _, _, dur in presents}

    accepted, ambiguous, unmatched = [], 0, 0
    for run in runs:
        qpc, pts = run[0]
        span = window if window is not None else 1.0 + durations.get(qpc, 0) / 1000.0
        candidates = [r for r in rows if qpc - 0.5 <= r["present"] <= qpc + span]
        if len(candidates) == 1:
            accepted.append((qpc, pts, candidates[0]["display"]))
        elif len(candidates) > 1:
            ambiguous += 1
        else:
            unmatched += 1

    used, pairs = set(), []
    for qpc, pts, display in accepted:
        best = None
        for index, tone in enumerate(tones):
            if index in used:
                continue
            distance = abs(tone - display)
            if distance <= 300 and (best is None or distance < best[0]):
                best = (distance, index, tone)
        if best:
            used.add(best[1])
            pairs.append((pts, display - best[2]))
    return {
        "presents": len(presents),
        "flashes": len(runs),
        "rows": len(rows),
        "beeps": len(tones),
        "accepted": len(accepted),
        "ambiguous": ambiguous,
        "unmatched": unmatched,
        "pairs": pairs,
    }


def selftest():
    with tempfile.TemporaryDirectory() as root:
        trace = os.path.join(root, "trace.log")
        pm = os.path.join(root, "pm.csv")
        probe = os.path.join(root, "probe.json")
        base = 1_000_000.0
        off = 25.0  # video displays 25 ms after the beep
        with open(trace, "w", encoding="utf-8") as handle:
            handle.write("# session 2026-01-01 00:00:00 pid=1234 events=0 dropped=0\n")
            for k in range(10):
                q = base + k * FLASH_PERIOD_MS
                pts = int(round((k + 1) * 2002 * 1000))
                handle.write(f"receive 1 0 10000 0 {k}\n")
                handle.write(f"present 1 {q:.0f} 200 {pts} {k}\n")
                for j in range(1, 18):
                    handle.write(f"present 1 {q + j * 16.683:.0f} 50 {pts + j * 16683} {k}\n")
        with open(pm, "w", newline="") as handle:
            writer = csv.writer(handle)
            writer.writerow(["CPUStartQPCTime", "CPUBusy", "DisplayLatency", "DisplayedTime",
                             "PresentMode"])
            for k in range(10):
                display = base + k * FLASH_PERIOD_MS + off
                # Two presents per frame, 8.33 ms apart; only the first carries the
                # new content. Present call = display - 20 ms latency.
                for j in range(2):
                    p = display - 20.0 + j * 8.33
                    writer.writerow([p - 1.0, 1.0, 20.0, 8.33, "Independent Flip"])
        rms = [0.0] * 2000
        for k in range(10):
            onset = base + k * FLASH_PERIOD_MS + off - 25.0
            start = int((onset - base) / 10.0)
            for i in range(start, start + 15):
                if 0 <= i < len(rms):
                    rms[i] = 0.5
        json.dump({"probe_start": base / 1000.0, "audio": {"t0": base / 1000.0, "rms": rms}},
                  open(probe, "w"))
        result = analyze(trace, pm, probe, 1234)
        means = [p[1] for p in result["pairs"]]
        print("selftest:", result, "mean", np.mean(means) if means else None)
        assert result["accepted"] >= 8, "expected most flashes to have one candidate"
        assert means and abs(np.mean(means) - off) <= 5.0, "recovered offset drifted"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", nargs="?")
    parser.add_argument("pm_csv", nargs="?")
    parser.add_argument("probe_json", nargs="?")
    parser.add_argument("--pid", type=int)
    parser.add_argument("--window", type=float, default=None,
                        help="override the present window (ms); default uses Receive duration + 1 ms")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return 0
    if not (args.trace and args.pm_csv and args.probe_json and args.pid):
        parser.error("trace, pm_csv, probe_json and --pid are required")
    result = analyze(args.trace, args.pm_csv, args.probe_json, args.pid, args.window)
    print(f"pid={args.pid} presents={result['presents']} flashes={result['flashes']} "
          f"pm={result['rows']} beeps={result['beeps']}")
    print(f"accepted={result['accepted']} ambiguous={result['ambiguous']} "
          f"unmatched={result['unmatched']}")
    pairs = result["pairs"]
    if pairs:
        offsets = np.array([p[1] for p in pairs])
        print(f"paired={len(pairs)} mean={offsets.mean():.1f} median={np.median(offsets):.1f} "
              f"p95_abs={np.percentile(np.abs(offsets), 95):.1f} max={np.abs(offsets).max():.1f}")
        for pts, offset in pairs:
            print(f"  pts={pts / 1000:8.2f} ms offset={offset:+.1f}")
    if result["ambiguous"]:
        print("FRAME_IDENTITY_AMBIGUOUS")
    print("NOTE: PresentMon has no content identity; treat these numbers as diagnostic only.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
