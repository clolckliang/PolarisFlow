"""Evaluate only held-out times. Optional MVUtensils and Vulkan checks, no player needed."""
import argparse
from fractions import Fraction
import hashlib
import math
from pathlib import Path
import subprocess
import tempfile

import numpy as np

import metrics


def reference(frames, source, target, pel, overlap, extra):
    import vapoursynth as vs

    core = vs.core
    clip = core.std.BlankClip(width=320, height=180, format=vs.YUV420P8,
                              length=len(frames), fpsnum=source.numerator, fpsden=source.denominator)

    def fill(n, f):
        dst = f.copy()
        np.copyto(np.asarray(dst[0]), frames[n, :180])
        for plane in (1, 2):
            np.copyto(np.asarray(dst[plane]), frames[n, 180:, plane - 1::2])
        return dst

    clip = core.std.ModifyFrame(clip, clips=clip, selector=fill)
    pyramid = core.mvu.Super(clip, blksize=8, overlap=overlap, pel=pel)
    vectors = core.mvu.AnalyseMany(pyramid, radius=1)
    out = core.mvu.FlowFPS(clip, pyramid, vectors, num=target, den=1, extramask=extra, blend=True)
    if out.num_frames < 61 or (out.fps_num, out.fps_den) != (target, 1):
        raise RuntimeError("Unexpected MVUtensils output timing")
    result = np.empty((61, 270, 320), dtype=np.uint8)
    for i in range(61):
        with out.get_frame(i) as frame:
            result[i, :180] = np.asarray(frame[0])
            for plane in (1, 2):
                result[i, 180:, plane - 1::2] = np.asarray(frame[plane])
    return result


def psnr(pred, truth):
    mse = np.mean((truth.astype(np.float64) - pred)**2)
    return 10 * math.log10(255**2 / mse) if mse else math.inf


def evaluate(args, name, inputs, source, target, truth):
    # Output 60 is the final original. No tail padding contributes to the score.
    ratio = Fraction(target) / source
    held = np.arange(61) % ratio.numerator != 0
    masks = [
        metrics.motion_mask(inputs, t * ratio.denominator // ratio.numerator, 180)
        for t in np.arange(61)
    ]
    print(f"\n{name} {source}->{target} held={held.sum()}")
    print("truth", hashlib.sha256(truth.tobytes()).hexdigest())
    print("input", hashlib.sha256(inputs.tobytes()).hexdigest())

    def report(label, frames):
        if not np.array_equal(frames[:61][~held], truth[~held]):
            raise RuntimeError(f"{label} changed an original frame")
        test = frames[:61][held]
        ref = truth[held]
        y = psnr(test[:, :180], ref[:, :180])
        uv = psnr(test[:, 180:], ref[:, 180:])
        occluded = metrics.masked_psnr(test[:, :180], ref[:, :180],
                                       [masks[t] for t in np.arange(61)[held]])
        flicker = metrics.temporal_ratio(truth, frames, np.arange(61)[held])
        print(f"{label:24} Y={y:.3f} UV={uv:.3f} occ={occluded:.3f} flicker={flicker:.3f}")

    report("hold", inputs[np.arange(61) * ratio.denominator // ratio.numerator])
    with tempfile.TemporaryDirectory() as root:
        src = Path(root) / "in.nv12"
        src.write_bytes(inputs.tobytes())
        modes = (args.mode,) if args.mode else ("reference", "blend", "balanced", "overlap",
                                                "dense", "pyramid")
        for mode in modes:
            def convert(vk):
                dst = Path(root) / f"{mode}-{vk}.nv12"
                radius = args.radius if args.radius is not None else (16 if mode == "pyramid" else 4)
                cmd = [str(args.converter.resolve()), "320", "180", str(source), str(target),
                       str(src), str(dst), str(radius), "--mode=" + mode]
                if vk:
                    cmd.append("--vulkan")
                subprocess.run(cmd, check=True)
                n = math.ceil(len(inputs) * ratio)
                data = np.fromfile(dst, dtype=np.uint8).reshape(n, 270, 320)
                if not np.all(data[60:] == inputs[-1]):
                    raise RuntimeError("Tail mismatch")
                return data

            frames = convert(False)
            if args.vulkan and mode != "blend" and not np.array_equal(frames, convert(True)):
                raise RuntimeError(f"{name} {mode} CPU / Vulkan mismatch")
            report(mode, frames)

    if not args.no_mvu:
        for pel, overlap, extra in ((1, 0, True), (1, 4, True), (2, 0, True),
                                    (2, 4, True), (2, 4, False)):
            report(f"MVU {pel}/{overlap} extra={extra}",
                   reference(inputs, source, target, pel, overlap, extra))


def read(options, count):
    raw = subprocess.check_output(["ffmpeg", "-v", "error", *options,
                                   "-frames:v", str(count), "-pix_fmt", "nv12",
                                   "-f", "rawvideo", "pipe:1"])
    return np.frombuffer(raw, dtype=np.uint8).reshape(count, 270, 320)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("converter", type=Path)
    parser.add_argument("--vulkan", action="store_true", help="also require byte parity")
    parser.add_argument("--no-mvu", action="store_true", help="skip VapourSynth")
    parser.add_argument("--samples", type=Path, help="scikit-video datasets/data directory")
    parser.add_argument("--radius", type=int, help="override the search radius (experiments)")
    parser.add_argument("--mode", choices=("reference", "blend", "balanced", "overlap", "dense",
                                           "pyramid"), help="only run this mode (experiments)")
    parser.add_argument("--clip", help="only this sample clip (experiments)")
    parser.add_argument("--no-testsrc", action="store_true", help="skip the synthetic testsrc2")
    args = parser.parse_args()
    if not args.no_mvu:
        import vapoursynth as vs
        print("VS", vs.__version__, "MVUtensils", vs.core.mvu.version)
    if not args.no_testsrc:
        for fps in (60, 120):
            frames = read(["-f", "lavfi", "-i", f"testsrc2=size=320x180:rate={fps}"], fps + 1)
            source = 30 if fps == 60 else 24
            evaluate(args, "testsrc2", frames[::fps // source], source, 60, frames[::fps // 60])
    if args.samples:
        scale = ("scale=320:180:force_original_aspect_ratio=decrease:force_divisible_by=2,"
                 "pad=320:180:(ow-iw)/2:(oh-ih)/2")
        for clip in ("bigbuckbunny", "bikes"):
            if args.clip and clip != args.clip:
                continue
            frames = read(["-i", str(args.samples / (clip + ".mp4")), "-vf", scale], 61)
            evaluate(args, clip, frames[::2], Fraction(25, 2), 25, frames)


if __name__ == "__main__":
    main()
