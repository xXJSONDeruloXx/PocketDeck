# SPDX-License-Identifier: GPL-3.0-only
"""Check packaging with inert fixtures. No downloads, signing or device."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile


class Manifest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        app = self.root / "app"
        app.mkdir()
        for name in ("Info.plist", "pack.py", "windows-pack.json"):
            shutil.copyfile(Path(__file__).resolve().parents[1] / "app" / name, app / name)
        for name in ("LICENSE", "NOTICE.md", "build/DroidDeck", "build/app.dylib",
                     "build/libMacShim.dylib", "build/pieces.dylib", "build/UnlockHelper"):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"fixture")
        (self.root / "unlock").mkdir()
        shutil.copyfile(app / "Info.plist", self.root / "unlock/Info.plist")
        (self.root / "stage").mkdir()
        (self.root / "steam.json").write_text('{"version":"1"}')
        self.classic = (app / "windows-pack.json").read_bytes()
        self.archive = self.root / "test.zip"
        self.config = dict(STANDALONE="stage", STEAM_PACKAGES="steam.json")

    def pack(self, **options):
        return subprocess.run([sys.executable, "app/pack.py", "test.zip", "1.0"],
                              cwd=self.root, env=options, capture_output=True, text=True)

    def manifest(self):
        name = "Payload/DroidDeck.app/windows-pack.json"
        with zipfile.ZipFile(self.archive) as z:
            self.assertEqual(z.namelist().count(name), 1)
            return z.read(name)

    def test_missing(self):
        result = self.pack(**self.config)
        if not result.returncode:
            self.assertEqual(self.manifest(), self.classic)
            self.fail("standalone silently used the classic manifest")
        self.assertIn("WINDOWS_PACK", result.stderr)
        self.assertFalse(self.archive.exists())

    def test_classic(self):
        result = self.pack()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.manifest(), self.classic)

    def test_explicit(self):
        data = json.dumps(dict(size=1, sha256="1" * 64, urls=["https://example.invalid/test.zip"])).encode()
        (self.root / "special.json").write_bytes(data)
        result = self.pack(**self.config, WINDOWS_PACK="special.json")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.manifest(), data)


if __name__ == "__main__":
    unittest.main()
