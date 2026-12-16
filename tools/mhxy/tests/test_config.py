import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tools.mhxy import config


class TestConfig(unittest.TestCase):
    def test_defaults(self) -> None:
        self.assertEqual(config.DEFAULT_L5_PORT, 19800)
        self.assertEqual(config.DEFAULT_CONTROL_PORT, 19850)
        self.assertEqual(config.DEFAULT_SCREEN, (720, 1280, 240))
        self.assertTrue((config.REPO_ROOT / "Makefile").exists())
        self.assertTrue((config.REPO_ROOT / "tools").is_dir())

    def test_mhxy_repo_env(self) -> None:
        with mock.patch.dict(os.environ, {"MHXY_REPO": "/tmp/mhxy"}):
            self.assertEqual(config.mhxy_repo_dir(), Path("/tmp/mhxy"))

    def test_default_omni_host_priority(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            cache = Path(td) / ".cache" / "phone-turbo" / "omni_host.txt"
            cache.parent.mkdir(parents=True)
            cache.write_text("192.168.2.121\n", encoding="utf-8")
            with mock.patch.dict(os.environ, {"HOME": td, "ESP32_OMNI_HOST": ""}, clear=False):
                self.assertEqual(config.default_omni_host(), "192.168.2.121")
            with mock.patch.dict(os.environ, {"HOME": td, "ESP32_OMNI_HOST": "http://10.0.0.5/"}):
                self.assertEqual(config.default_omni_host(), "10.0.0.5")
