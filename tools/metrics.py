"""Held-out quality metrics shared by the comparison tools.

Two numbers the PSNR table cannot show:
- occlusion-local PSNR: score only pixels whose neighbourhood moves, where motion
  compensation actually decides the result. The mask is a proxy built from the
  source pair, not a ground-truth segmentation.
- temporal ratio: how much the generated sequence changes between consecutive
  frames compared with the reference. Above 1 means extra flicker, below 1 means
  over-smoothing.
"""
import math

try:
    import numpy as np
except ImportError:  # the self-test can still report that it was skipped
    np = None


def psnr(pred, truth):
    """Brightness PSNR in dB over every element of the two arrays."""
    error = truth.astype(np.float64) - pred.astype(np.float64)
    mse = float(np.mean(error * error))
    return 10 * math.log10(255.0 ** 2 / mse) if mse else math.inf


def temporal_mad(first, second):
    """Mean absolute luma difference between two frames."""
    return float(np.mean(np.abs(first.astype(np.int16) - second.astype(np.int16))))


def temporal_ratio(truth, generated, held):
    """Generated frame-to-frame change divided by the reference change."""
    reference = float(np.mean([temporal_mad(truth[t], truth[t - 1]) for t in held]))
    if reference == 0.0:
        return 1.0
    produced = float(np.mean([temporal_mad(generated[t], generated[t - 1]) for t in held]))
    return produced / reference


def motion_mask(inputs, frame, height, threshold=16):
    """Pixels that move between the two source frames bracketing `frame`."""
    left = max(0, min(int(frame), len(inputs) - 2))
    a = inputs[left, :height].astype(np.int16)
    b = inputs[left + 1, :height].astype(np.int16)
    return np.abs(b - a) > threshold


def masked_psnr(predicted, truth, masks):
    """PSNR over the union of the given boolean masks. NaNs mark empty masks."""
    if len(predicted) != len(masks):
        raise ValueError("one mask per frame is required")
    total = 0.0
    count = 0
    for pred, ref, mask in zip(predicted, truth, masks):
        if mask is None or not mask.any():
            continue
        error = ref[mask].astype(np.float64) - pred[mask].astype(np.float64)
        total += float(np.sum(error * error))
        count += int(mask.sum())
    if count == 0:
        return math.nan
    mse = total / count
    return 10 * math.log10(255.0 ** 2 / mse) if mse else math.inf


def _self_test():
    if np is None:
        print("skip: numpy is not installed")
        return
    rng = np.random.default_rng(7)
    truth = rng.integers(0, 256, size=(6, 8, 8), dtype=np.uint8)
    held = np.array([1, 2, 4])

    assert psnr(truth, truth) == math.inf
    darker = truth.copy().astype(np.int16)
    darker[0, 0, 0] += 1
    # One changed sample out of 384 leaves a high but finite PSNR.
    assert 40.0 < psnr(darker.astype(np.uint8), truth) < 120.0

    assert abs(temporal_ratio(truth, truth, held) - 1.0) < 1e-12

    quiet = truth.copy()
    quiet[1:] = truth[0]
    assert temporal_ratio(truth, quiet, held) < 0.2

    moving = np.zeros((2, 8, 8), dtype=np.uint8)
    moving[1, :, 4:] = 200
    mask = motion_mask(moving, 0, 8, threshold=16)
    assert mask.shape == (8, 8)
    assert mask.sum() == 32, mask.sum()

    frames = np.stack([mask] * 3)
    predicted = truth[:3].copy()
    score = masked_psnr(predicted, truth[:3], frames)
    assert score == math.inf
    wrong = predicted.copy()
    wrong[frames] = (wrong[frames].astype(np.int16) + 10).astype(np.uint8)
    assert masked_psnr(wrong, truth[:3], frames) < score
    assert math.isnan(masked_psnr(predicted, truth[:3], np.zeros_like(frames)))
    print("pass")


if __name__ == "__main__":
    _self_test()
