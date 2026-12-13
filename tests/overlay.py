"""Verify the Edition overlay against the pinned source without editing the checkout."""
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]


class Overlay(unittest.TestCase):
    def test_prepare(self):
        with TemporaryDirectory() as tmp:
            dst = Path(tmp) / "test edition"
            cmd = [sys.executable, ROOT / "renderer/prepare.py", dst]
            subprocess.run(cmd, check=True)
            source = dst / "Source"
            header = (source / "VideoRenderer.h").read_text(encoding="utf-8")
            self.assertIn("CB3BA3F3-71EC-4561-8027-928008C26C5F", header)
            self.assertNotIn("71F080AA-8661-4093-B15E-4F6903E77D0A", header)
            self.assertIn("pfvr::IProbe", header)
            body = (source / "VideoRenderer.cpp").read_text(encoding="utf-8")
            self.assertEqual(body.count("m_pfObserver.observe(sample)"), 1)
            self.assertEqual(body.count("m_pfObserver.reset()"), 3)
            self.assertEqual(body.count("return ReceiveEditionSample(sample);"), 1)
            target = ET.parse(dst / "build-support/edition/Edition.targets")
            self.assertEqual(target.find(".//{*}TargetName").text, "PolarisRenderer64")
            self.assertIn("PolarisFlow-Edition", (source / "Edition/RendererSettings.h").read_text(encoding="utf-8"))
            settings = (source / "SettingsPage/SettingsPage.cpp").read_bytes()
            self.assertNotIn(b"MPC-VR-MFG", settings)
            self.assertEqual(settings.count(b"PolarisFlow-Edition"), 2)
            self.assertNotEqual(subprocess.run(cmd, capture_output=True).returncode, 0)
            self.assertEqual((source / "VideoRenderer.cpp").read_text(encoding="utf-8"), body)


if __name__ == "__main__":
    unittest.main()
