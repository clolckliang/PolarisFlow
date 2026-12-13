"""Offline study for CfL chroma reconstructions before committing shader work.

Runs pf-convert once per clip, then tries three placements of a luma high-pass
CfL term and reports UV PSNR on the held-out frames:

1. after interpolation:  U' = U + s*alpha*(Y - blur(Y))
2. after interpolation:  U' = blur(U) + s*alpha*(Y - blur(Y))
3. before interpolation: the same `add` form applied to the source frames

alpha is fitted per frame on the 4:2:0 grid. Sample clips are the same ones
used by tools/compare_mvu.py. The result here decides whether a warp.inc
implementation is worth the CPU/Vulkan parity work.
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

W, H = 320, 180
FRAMES = 61


def read_clip(path, count=FRAMES):
    raw = subprocess.check_output([
        shutil.which("ffmpeg"), "-v", "error", "-i", path, "-vf",
        ("scale=320:180:force_original_aspect_ratio=decrease:force_divisible_by=2,"
         "pad=320:180:(ow-iw)/2:(oh-ih)/2"),
        "-frames:v", str(count), "-pix_fmt", "nv12", "-f", "rawvideo", "pipe:1"])
    return np.frombuffer(raw, dtype=np.uint8).reshape(count, H * 3 // 2, W)


def psnr(a, b):
    mse = np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2)
    return 10 * math.log10(255 * 255 / mse) if mse else math.inf


def box_blur(img, k=3):
    pad = k // 2
    p = np.pad(img.astype(np.float64), ((pad, pad), (pad, pad)), mode="edge")
    out = np.zeros_like(img, dtype=np.float64)
    for dy in range(k):
        for dx in range(k):
            out += p[dy:dy + img.shape[0], dx:dx + img.shape[1]]
    return out / (k * k)


def split(frame):
    y = frame[:H]
    uv = frame[H:]
    return y, uv[:, 0::2].reshape(H // 2, W // 2), uv[:, 1::2].reshape(H // 2, W // 2)


def merge(y, u, v):
    uv = np.empty((H // 2, W), dtype=np.uint8)
    uv[:, 0::2] = u
    uv[:, 1::2] = v
    return np.concatenate([y.reshape(H, W), uv], axis=0)


def fit_alpha(chroma, x):
    xm, cm = x.mean(), chroma.mean()
    var = np.mean((x - xm) ** 2)
    return 0.0 if var < 1e-6 else float(np.mean((x - xm) * (chroma - cm)) / var)


def apply_cfl(frame, scale, mode, k):
    y, u, v = split(frame)
    hp = (y.astype(np.float64) - box_blur(y, k))[0::2, 0::2]
    out_u = box_blur(u, 3) if mode == "replace" else u.astype(np.float64).copy()
    out_v = box_blur(v, 3) if mode == "replace" else v.astype(np.float64).copy()
    for chroma, out in ((u, out_u), (v, out_v)):
        out += scale * fit_alpha(chroma.astype(np.float64), hp) * hp
    return merge(y, np.clip(np.rint(out_u), 0, 255).astype(np.uint8),
                 np.clip(np.rint(out_v), 0, 255).astype(np.uint8))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("clip", choices=("bigbuckbunny", "bikes"))
    parser.add_argument("--samples", default="build-samples/skvideo/datasets/data")
    parser.add_argument("--converter", default="build-vk/Release/pf-convert.exe")
    args = parser.parse_args()
    truth = read_clip(os.path.join(args.samples, args.clip + ".mp4"))
    source = truth[::2]
    root = os.path.abspath("build-frc/.cfl")
    os.makedirs(root, exist_ok=True)
    src, dst = os.path.join(root, "in.nv12"), os.path.join(root, "out.nv12")
    held = np.arange(1, FRAMES, 2)

    def convert():
        if os.path.exists(dst):
            os.remove(dst)
        subprocess.run([os.path.abspath(args.converter), "320", "180", "25/2", "25", src, dst,
                        "6", "--mode=balanced"], check=True, stdout=subprocess.DEVNULL)
        return np.fromfile(dst, dtype=np.uint8).reshape(-1, H * 3 // 2, W)[:FRAMES]

    open(src, "wb").write(source.tobytes())
    out = convert()
    print(f"{args.clip}: baseline UV={psnr(out[held, H:], truth[held, H:]):.3f}")
    for k in (3, 5):
        for mode in ("add", "replace"):
            for scale in (0.25, 0.5, 1.0):
                frames = np.stack([apply_cfl(f, scale, mode, k) for f in out])
                print(f"  post k={k} {mode:7} s={scale:<4} "
                      f"UV={psnr(frames[held, H:], truth[held, H:]):.3f} "
                      f"flicker={metrics.temporal_ratio(truth, frames, held):.3f}")
    for scale in (0.1, 0.25, 0.5):
        modified = np.stack([apply_cfl(f, scale, "add", 3) for f in source])
        open(src, "wb").write(modified.tobytes())
        pre = convert()
        print(f"  pre  add     s={scale:<4} UV={psnr(pre[held, H:], truth[held, H:]):.3f} "
              f"flicker={metrics.temporal_ratio(truth, pre, held):.3f}")


if __name__ == "__main__":
    main()
