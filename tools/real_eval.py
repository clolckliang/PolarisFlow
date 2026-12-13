"""Held-out-frame check on real footage: 12 -> 24 fps with every other frame held.

Decodes FRAMES frames at 24 fps, keeps the even frames as the 12 fps input and
compares the interpolated odd frames against the original 24 fps frames. Runs
once with the synthesis defaults and once with the cosine overlap window.

Requires ffmpeg and a built pf-convert. Example:
    python tools/real_eval.py movie.mkv --start 300
"""
import argparse
import math
import os
import shutil
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import metrics  # noqa: E402

WIDTH, HEIGHT = 320, 180


def psnr(a, b):
    mse = np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2)
    return 10 * math.log10(255 * 255 / mse) if mse else math.inf


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source")
    parser.add_argument("--start", default="120")
    parser.add_argument("--frames", type=int, default=61)
    parser.add_argument("--converter", default="build-vk/Release/pf-convert.exe")
    parser.add_argument("--radius", default="6")
    parser.add_argument("--reach", default="1.2")
    parser.add_argument("--vulkan", action="store_true")
    args = parser.parse_args()
    ffmpeg = shutil.which("ffmpeg")
    converter = os.path.abspath(args.converter)
    if not ffmpeg or not os.path.exists(converter):
        raise SystemExit("ffmpeg or pf-convert not found")

    raw = subprocess.check_output([
        ffmpeg, "-v", "error", "-ss", args.start, "-i", args.source, "-vf",
        f"scale={WIDTH}:{HEIGHT}:force_original_aspect_ratio=decrease:force_divisible_by=2,"
        f"pad={WIDTH}:{HEIGHT}:(ow-iw)/2:(oh-ih)/2,fps=24",
        "-frames:v", str(args.frames), "-pix_fmt", "nv12", "-f", "rawvideo", "-"])
    truth = np.frombuffer(raw, dtype=np.uint8).reshape(args.frames, HEIGHT * 3 // 2, WIDTH)
    source = truth[::2]

    root = os.path.abspath("build-frc/.real-eval")
    os.makedirs(root, exist_ok=True)
    if True:
        src = os.path.join(root, "in.nv12")
        out = os.path.join(root, "out.nv12")
        open(src, "wb").write(source.tobytes())
        variants = (
            ("baseline", {}, args.radius),
            ("window", {"POLARISFLOW_EXP_WINDOW": "1",
                        "POLARISFLOW_EXP_WINDOW_REACH": args.reach}, args.radius),
            ("hier", {"POLARISFLOW_EXP_HIER": "1",
                      "POLARISFLOW_EXP_HIER_LIMIT": "16",
                      "POLARISFLOW_EXP_HIER_SCALES": "2"}, "4"),
            ("hier-wide", {"POLARISFLOW_EXP_HIER": "1",
                           "POLARISFLOW_EXP_HIER_LIMIT": "32",
                           "POLARISFLOW_EXP_HIER_SCALES": "4",
                           "POLARISFLOW_EXP_HIER_CRADIUS": "9",
                           "POLARISFLOW_EXP_WINDOW": "1",
                           "POLARISFLOW_EXP_WINDOW_REACH": "1.2"}, "4"),
        )
        for tag, extra, radius in variants:
            env = os.environ.copy()
            env.update(extra)
            if os.path.exists(out):
                os.remove(out)
            command = [converter, str(WIDTH), str(HEIGHT), "12", "24", src, out,
                       str(radius), "--mode=balanced"]
            if args.vulkan:
                command.append("--vulkan")
            subprocess.run(command,
                           check=True, env=env, stdout=subprocess.DEVNULL)
            frames = np.fromfile(out, dtype=np.uint8).reshape(-1, HEIGHT * 3 // 2, WIDTH)
            odd = np.arange(1, min(len(frames), args.frames), 2)
            y = psnr(frames[odd, :HEIGHT], truth[odd, :HEIGHT])
            uv = psnr(frames[odd, HEIGHT:], truth[odd, HEIGHT:])
            flicker = metrics.temporal_ratio(truth, frames, odd)
            print(f"{tag}: frames={len(frames)} odd={len(odd)} Y={y:.3f} UV={uv:.3f} "
                  f"flicker={flicker:.3f}")


if __name__ == "__main__":
    main()
