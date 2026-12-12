"""Black-box CFR, scene cut and file safety checks."""
import subprocess
import sys
import tempfile
from pathlib import Path


def run(source, target, rate="24", success=True):
    result = subprocess.run(
        [sys.argv[1], "4", "4", rate, "60", source, target],
        capture_output=True,
    )
    if (result.returncode == 0) != success:
        raise AssertionError(result.stderr)


with tempfile.TemporaryDirectory() as directory:
    src = Path(directory) / "in.nv12"
    dst = Path(directory) / "out.nv12"
    a = bytes([16] * 16 + [128] * 8)
    b = bytes([235] * 16 + [128] * 8)
    src.write_bytes(a + b)
    run(src, dst)
    assert dst.read_bytes() == a * 3 + b * 2
    run(src, dst, success=False)
    run(src, src, success=False)
    assert src.read_bytes() == a + b
    dst.unlink()
    src.write_bytes(a * 3)
    run(src, dst, "30000/1001")
    assert dst.read_bytes() == a * 7
    dst.unlink()
    src.write_bytes(a[:-1])
    run(src, dst, success=False)
    assert not dst.exists()
