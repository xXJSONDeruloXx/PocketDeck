import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import AsyncMock, patch

from pin_steam import packages, pin


class SteamPackagesTest(unittest.TestCase):
    def setUp(self):
        self.raw = b'"osx" { "version" "123" "bins_osx" { "file" "bins_osx.zip.abc" "size" "42" "sha2" "' + b"a" * 64 + b'" } }'

    def test_matching_build(self):
        self.assertEqual(packages(self.raw, b"123"), {"bins_osx": ["bins_osx.zip.abc", "a" * 64, 42]})

    def test_wrong_build(self):
        for raw in (b"", self.raw):
            with self.assertRaises(ValueError):
                packages(raw, b"124")

    def test_invalid_package(self):
        for bad in (b"../bins_osx.zip.abc", b"https://example.com", b"other.zip.abc"):
            self.assertFalse(packages(self.raw.replace(b"bins_osx.zip.abc", bad), b"123"))
        self.assertFalse(packages(self.raw.replace(b"a" * 64, b"bad"), b"123"))


class PinTest(unittest.IsolatedAsyncioTestCase):
    async def test_shared_receipts(self):
        shared = "resources_all"
        names = ["bins_osx", "bins_client_osx", "webhelpers_osx", "webkit_osx",
                 "steamui_websrc_all", "bins_misc_linuxarm64", shared]
        digest = "a" * 64
        raw = '"version" "123"' + "".join(
            f'"{name}" {{ "file" "{name}.zip.a" "size" "1" "sha2" "{digest}" }}'
            for name in names + ["bins_unused_all", "unused_osx"])
        files = AsyncMock()
        files.get_file_contents.return_value = digest.encode()
        with tempfile.TemporaryDirectory() as tmp, patch(
                "pin_steam.urlopen", side_effect=lambda *a, **kw: io.BytesIO(raw.encode())):
            root = Path(tmp)
            (root / "steam-build.txt").write_bytes(b"123")
            manifest = root / "steam-packages.json"
            files.listdir.return_value = names
            await pin(root, files)
            saved = manifest.read_bytes()
            self.assertEqual(set(json.loads(saved)["packages"]), set(names))
            for bad in [names[:-1], names + ["unused_osx"], names + ["../other"]]:
                files.listdir.return_value = bad
                with self.assertRaises(ValueError):
                    await pin(root, files)
                self.assertEqual(manifest.read_bytes(), saved)


if __name__ == "__main__":
    unittest.main()
