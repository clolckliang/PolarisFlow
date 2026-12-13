"""Materialize the pinned MPC-VR-Edition tree and add an opt-in input timestamp observer."""
import argparse
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
EDITION = HERE / "mpc-vr"
PIN = "240ad482f538b2ccaf4917d70d17c11f99c58f89"


def replace(path, before, after, count=1):
    data = path.read_bytes()
    old, new = before.encode(), after.encode()
    if data.count(old) != count:
        raise RuntimeError(f"{path.name}: unexpected upstream context: {before}")
    path.write_bytes(data.replace(old, new))


def prepare(dest):
    if not (EDITION / ".git").exists():
        raise RuntimeError("Run git submodule update --init renderer/mpc-vr")
    if subprocess.check_output(["git", "-C", EDITION, "rev-parse", "HEAD"], text=True).strip() != PIN:
        raise RuntimeError("Edition revision mismatch")
    dest.mkdir(parents=True, exist_ok=False)
    # A disposable clone keeps revision.h accurate and all generated files out of the submodule.
    subprocess.run(["git", "clone", "-q", "--no-checkout", "--no-hardlinks", EDITION, dest], check=True)
    subprocess.run(["git", "-C", dest, "-c", "core.autocrlf=false", "checkout", "-q", "--detach", PIN],
                   check=True)
    src = dest / "Source"
    overlay = src / "Polaris"
    overlay.mkdir()
    for header in ("cadence.hpp", "probe.hpp"):
        shutil.copyfile(HERE / header, overlay / header)
    replace(overlay / "cadence.hpp", "mpc-vr/Source/Mfg/", "../Mfg/")

    # All four classes need distinct IDs to avoid replacing the installed property pages.
    h = src / "VideoRenderer.h"
    cpp = src / "VideoRenderer.cpp"
    replace(h, "71F080AA-8661-4093-B15E-4F6903E77D0A", "CB3BA3F3-71EC-4561-8027-928008C26C5F")
    replace(src / "PropPage.h", "DA46D181-07D6-441D-B314-019AEB10148A",
            "918BF478-656B-46BA-A484-30E9DE5DC6DD")
    replace(src / "PropPage.h", "D697132B-FCA4-4401-8869-D3B39D0750DB",
            "33598C10-2C17-420E-8003-20B86B26D08C")
    replace(src / "SettingsPage/SettingsPage.h", "86A87F09-5AA7-46A7-A163-A94D006D3BF3",
            "AAE4ACBF-8D04-43F3-A3C8-FF4EC665DA03")
    replace(src / "Edition/RendererSettings.h", "MPC-VR-MFG", "PolarisFlow-Edition")
    replace(src / "SettingsPage/SettingsPage.cpp", "MPC-VR-MFG", "PolarisFlow-Edition", 2)
    replace(src / "dllmain.cpp", 'L"MPC-VR-Edition"', 'L"PolarisFlow Edition backend"')
    replace(cpp, 'L"MPC-VR-Edition"', 'L"PolarisFlow Edition backend"', 2)
    replace(dest / "build-support/edition/Edition.targets", "MPCVRMFG64", "PolarisRenderer64")
    replace(src / "res/MpcVideoRenderer.rc2", "MPCVRMFG64.ax", "PolarisRenderer64.ax")

    replace(h, "#include <optional>", '#include <optional>\n#include "Polaris/probe.hpp"')
    replace(h, ", public ISpecifyPropertyPages", ", public ISpecifyPropertyPages\n    , public pfvr::IProbe")
    replace(h, "friend class CVideoRendererInputPin;",
            "friend class CVideoRendererInputPin;\n    pfvr::Observer m_pfObserver;")
    replace(h, "DECLARE_IUNKNOWN", """DECLARE_IUNKNOWN
    HRESULT STDMETHODCALLTYPE ReadTimeline(pfvr::Snapshot* out) override {
        return m_pfObserver.read(out);
    }""")
    replace(cpp, "IFQIRETURN(ISpecifyPropertyPages)", """IFQIRETURN(ISpecifyPropertyPages)
    if (riid == pfvr::probeId)
        return GetInterface(static_cast<pfvr::IProbe*>(this), ppv);""")
    replace(cpp, "return ReceiveEditionSample(sample);",
            "m_pfObserver.observe(sample);\n    return ReceiveEditionSample(sample);")
    for hook in ("BeginEditionSegment(rate);", "BeginEditionFlush();", "BeginEditionStop();"):
        replace(cpp, hook, "m_pfObserver.reset();\n    " + hook)
    for path in (h, cpp, src / "dllmain.cpp", src / "PropPage.h", src / "SettingsPage/SettingsPage.h",
                 src / "SettingsPage/SettingsPage.cpp", src / "Edition/RendererSettings.h", src / "res/MpcVideoRenderer.rc2"):
        bom = b'\xef\xbb\xbf' if path.read_bytes().startswith(b'\xef\xbb\xbf') else b''
        path.write_bytes(bom + b'// PolarisFlow integration 2026-12-13 (see renderer/prepare.py)\n'
                         + path.read_bytes()[len(bom):])
    print("Prepared", dest, PIN)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    prepare(parser.parse_args().destination.resolve())
