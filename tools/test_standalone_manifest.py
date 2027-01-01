# SPDX-License-Identifier: GPL-3.0-only
"""Check packaging with inert fixtures. No downloads, signing or device."""
import hashlib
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
        for name in ("LICENSE", "NOTICE.md", "build/PocketDeck", "build/app.dylib",
                     "build/libMacShim.dylib", "build/pieces.dylib", "build/UnlockHelper"):
            path = self.root / name
            path.parent.mkdir(exist_ok=True)
            path.write_bytes(b"fixture")
        (self.root / "unlock").mkdir()
        shutil.copyfile(app / "Info.plist", self.root / "unlock/Info.plist")
        self.stage = self.root / "stage"
        (self.stage / "Frameworks").mkdir(parents=True)
        for name in ("marks.json", "windows.state"):
            (self.stage / name).write_bytes(b"fixture")
        for name in ("arm64", "arm64ec", "proton", "direct3d12", "libwindows", "libvulkan_kosmickrisp"):
            (self.stage / "Frameworks" / (name + ".dylib")).write_bytes(b"fixture")
        (self.root / "steam.json").write_text('{"version":"1"}')
        self.classic = (app / "windows-pack.json").read_bytes()
        self.archive = self.root / "test.zip"
        self.config = dict(STANDALONE="stage", STEAM_PACKAGES="steam.json")

    def pack(self, **options):
        return subprocess.run([sys.executable, "app/pack.py", "test.zip", "1.0"],
                              cwd=self.root, env=options, capture_output=True, text=True)

    def manifest(self):
        name = "Payload/PocketDeck.app/windows-pack.json"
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

    def assert_rejected(self, missing):
        self.archive.write_bytes(b"previous output")
        result = self.pack(**self.config, WINDOWS_PACK="app/windows-pack.json")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(missing, result.stderr)
        self.assertEqual(self.archive.read_bytes(), b"previous output")

    def test_empty_stage(self):
        shutil.rmtree(self.stage)
        self.stage.mkdir()
        self.assert_rejected("marks.json")

    def test_missing_framework(self):
        (self.stage / "Frameworks/arm64ec.dylib").unlink()
        self.assert_rejected("arm64ec.dylib")

    def test_empty_state(self):
        (self.stage / "windows.state").write_bytes(b"")
        self.assert_rejected("windows.state")

    def test_linked_frameworks(self):
        folder = self.stage / "Frameworks"
        folder.rename(self.root / "libs")
        folder.symlink_to(self.root / "libs", target_is_directory=True)
        self.assert_rejected("Frameworks")

    def test_missing_packages(self):
        (self.root / "steam.json").unlink()
        self.assert_rejected("steam.json")

    def test_classic(self):
        result = self.pack()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.manifest(), self.classic)

    def special(self, sha):
        data = json.dumps(dict(size=4, sha256=sha, urls=["https://example.invalid/test-part.zip"])).encode()
        (self.root / "special.json").write_bytes(data)
        return data

    def test_explicit(self):
        data = self.special(hashlib.sha256(b"part").hexdigest())
        (self.root / "test-part.zip").write_bytes(b"part")
        result = self.pack(**self.config, WINDOWS_PACK="special.json")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.manifest(), data)
        with zipfile.ZipFile(self.archive) as z:
            root = "Payload/PocketDeck.app/"
            self.assertEqual(z.read(root + "windows.zip"), b"part")
            self.assertEqual(z.read(root + "steam-build.txt"), b"1")
            self.assertEqual(z.read(root + "Frameworks/arm64ec.framework/arm64ec"), b"fixture")

    def test_windows_files(self):
        self.special("1" * 64)
        self.assertIn("missing", self.pack(**self.config, WINDOWS_PACK="special.json").stderr)
        result = self.pack(**self.config, WINDOWS_PACK="special.json", DEVELOPMENT="1")
        self.assertEqual(result.returncode, 0, result.stderr)
        (self.root / "test-part.zip").write_bytes(b"another")
        self.assertIn("Not the zip", self.pack(**self.config, WINDOWS_PACK="special.json").stderr)


if __name__ == "__main__":
    unittest.main()
