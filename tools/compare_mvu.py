"""Reproduce docs/validation.md with an optional VapourSynth MVUtensils reference."""
import argparse
import hashlib
import math
from pathlib import Path
import subprocess
import tempfile

import numpy as np
import vapoursynth as vs


def video(frames):
    core = vs.core
    base = core.std.BlankClip(width=320, height=180, format=vs.YUV420P8,
                              length=len(frames), fpsnum=30, fpsden=1)

    def fill(n, f):
        dst = f.copy()
        dst_y = frames[n, :180]
        np.copyto(np.asarray(dst[0]), dst_y)
        for plane in (1, 2):
            np.copyto(np.asarray(dst[plane]), frames[n, 180:, plane-1::2])
        return dst

    return core.std.ModifyFrame(base, clips=base, selector=fill)


def interpolate(frames, pel, overlap, extra):
    core = vs.core
    clip = video(frames)
    pyramid = core.mvu.Super(clip, blksize=8, overlap=overlap, pel=pel)
    vectors = core.mvu.AnalyseMany(pyramid, radius=1)
    out = core.mvu.FlowFPS(clip, pyramid, vectors, num=60, den=1,
                           extramask=extra, blend=True)
    if (out.num_frames, out.fps_num, out.fps_den) != (62, 60, 1):
        raise RuntimeError("Unexpected MVUtensils output timing")
    odd = []
    for i in range(61):
        with out.get_frame(i) as frame:
            y = np.asarray(frame[0])
            if i % 2:
                odd.append(y.copy())
            else:
                for plane in range(3):
                    src = frames[i//2]
                    expected = src[:180] if plane == 0 else src[180:, plane-1::2]
                    if not np.array_equal(np.asarray(frame[plane]), expected):
                        raise RuntimeError(f"Frame {i} plane {plane} changed")
    return np.stack(odd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("converter", type=Path)
    args = parser.parse_args()
    raw = subprocess.check_output([
        "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=60",
        "-frames:v", "61", "-pix_fmt", "nv12", "-f", "rawvideo", "pipe:1"
    ])
    print("source", hashlib.sha256(raw).hexdigest())
    print("VS", vs.__version__, "MVUtensils", vs.core.mvu.version)
    frames = np.frombuffer(raw, dtype=np.uint8).reshape(61, 270, 320)
    with tempfile.TemporaryDirectory() as root:
        src, dst = Path(root)/"in.nv12", Path(root)/"out.nv12"
        src.write_bytes(frames[::2].tobytes())
        subprocess.run([str(args.converter.resolve()), "320", "180", "30", "60",
                        str(src), str(dst), "4"], check=True)
        pf = np.fromfile(dst, dtype=np.uint8).reshape(62, 270, 320)
    if not np.array_equal(pf[::2], frames[::2]) or not np.array_equal(pf[-1], frames[-1]):
        raise RuntimeError("PolarisFlow source or tail mismatch")
    ref = frames[1::2, :180].astype(np.float64)

    def report(name, predicted):
        mse = np.mean((ref - predicted)**2)
        score = 10*math.log10(255**2/mse) if mse else math.inf
        print(f"{name:24} {score:.2f} dB")

    a = frames[:-1:2, :180].astype(np.int32)
    report("hold", a)
    report("average", (a + frames[2::2, :180] + 1)//2)
    report("PolarisFlow CPU", pf[1:60:2, :180])
    for pel in (1, 2):
        for overlap in (0, 4):
            report(f"MVU pel={pel} overlap={overlap}", interpolate(frames[::2], pel, overlap, True))
    report("MVU 2/4 extramask=False", interpolate(frames[::2], 2, 4, False))


if __name__ == "__main__":
    main()
