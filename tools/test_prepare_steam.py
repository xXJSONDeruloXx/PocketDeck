"""Run prepare_steam.main offline. Never import phone or open a real device."""
import importlib.util
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import AsyncMock, MagicMock, patch


def load():
    spec = importlib.util.spec_from_file_location("prepare_steam", Path(__file__).with_name("prepare_steam.py"))
    module = importlib.util.module_from_spec(spec)
    deps = {key: MagicMock() for key in (
        "phone", "pymobiledevice3.remote.userspace_tunnel", "pymobiledevice3.services.dvt.instruments.dvt_provider",
        "pymobiledevice3.services.dvt.instruments.process_control", "pymobiledevice3.services.house_arrest")}
    with patch.dict(sys.modules, deps):
        spec.loader.exec_module(module)
    return module


class PreparationTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.build = Path(tmp.name).resolve() / "build"
        app = self.app = load()
        app.__file__ = str(self.build.parent / "tools" / "prepare_steam.py")
        app.APP, app.UDID, app.phone = "com.droiddeck.ios.test", "offline", AsyncMock()
        app.asyncio = MagicMock(sleep=AsyncMock())
        app.ProcessControl.return_value.__aenter__.return_value.launch = AsyncMock()
        service = MagicMock()
        app.HouseArrestService.create = AsyncMock(return_value=service)
        files = self.files = service.__aenter__.return_value
        self.names = ["steam-build.txt"] + [f"test{i}.dylib" for i in range(22)]
        files.listdir = AsyncMock(side_effect=[[], ["stage.log"], self.names])
        files.get_file_contents = AsyncMock(side_effect=lambda n: b"stage complete" if n.endswith(".log") else b"1")
        files.stat = AsyncMock(return_value={"st_size": 1})
        files.rm_single = AsyncMock()
        app.pin = AsyncMock()

    async def test_pin_failure(self):
        self.app.pin.side_effect = ValueError("incomplete receipts")
        with self.assertRaisesRegex(ValueError, "incomplete receipts"):
            await self.app.main()
        self.assertEqual(self.files.rm_single.await_count, 0)
        self.assertEqual(list(self.build.iterdir()), [])

    async def test_colliding_names(self):
        self.names[-1] = self.names[1]
        with self.assertRaises(FileExistsError):
            await self.app.main()
        self.app.pin.assert_not_awaited()
        self.files.rm_single.assert_not_awaited()
        self.assertEqual(list(self.build.iterdir()), [])

    async def test_short_read(self):
        self.files.stat.return_value = {"st_size": 2}
        with self.assertRaisesRegex(SystemExit, "Incomplete transfer"):
            await self.app.main()
        self.app.pin.assert_not_awaited()
        self.files.rm_single.assert_not_awaited()
        self.assertEqual(list(self.build.iterdir()), [])

    async def test_success(self):
        async def pin(stage, files):
            files.rm_single.assert_not_awaited()
            self.assertEqual(sorted(p.name for p in stage.iterdir()), sorted(self.names))
            (stage / "steam-packages.json").write_text("{}")
        self.app.pin.side_effect = pin
        with patch("builtins.print") as output:
            await self.app.main()
        stage, = self.build.iterdir()
        self.assertTrue((stage / "steam-packages.json").is_file())
        output.assert_called_once_with(stage)
        self.assertEqual(self.files.rm_single.await_count, len(self.names))


if __name__ == "__main__":
    unittest.main()
