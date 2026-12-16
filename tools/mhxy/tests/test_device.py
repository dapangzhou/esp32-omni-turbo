import subprocess
import unittest

import numpy as np

from tools.mhxy.device import DeviceError, PhoneDevice


class FakeL5:
    def __init__(self) -> None:
        self.calls: list[tuple] = []

    def shot_bgr(self):
        return np.arange(2 * 3 * 3, dtype=np.uint8).reshape(2, 3, 3)

    def tap(self, x, y, hold_ms=40):
        self.calls.append(("tap", x, y, hold_ms))
        return {"ok": True}

    def swipe(self, x1, y1, x2, y2, duration_ms, natural=True):
        self.calls.append(("swipe", x1, y1, x2, y2, duration_ms))
        return {"ok": True}

    def key(self, name):
        self.calls.append(("key", name))
        return {"ok": True}

    def text(self, content):
        self.calls.append(("text", content))
        return {"ok": True}


class FakeBackend:
    def __init__(self) -> None:
        self.calls: list[tuple] = []
        self.frame = None

    def set_frame_size(self, cols, rows):
        self.frame = (cols, rows)

    def tap(self, x, y, hold_ms=40):
        self.calls.append(("tap", x, y, hold_ms))

    def swipe(self, x1, y1, x2, y2, duration_ms):
        self.calls.append(("swipe", x1, y1, x2, y2, duration_ms))


class TestPhoneDevice(unittest.TestCase):
    def test_screencap_sets_frame_size_and_input_forwarded(self) -> None:
        l5, be = FakeL5(), FakeBackend()
        dev = PhoneDevice(l5, be)
        img = dev.screencap()
        self.assertEqual(img.shape, (2, 3, 3))
        self.assertEqual(be.frame, (3, 2))
        dev.click(10, 20)
        dev.swipe(1, 2, 3, 4, 5)
        self.assertEqual(be.calls, [("tap", 10, 20, 40), ("swipe", 1, 2, 3, 4, 5)])

    def test_key_and_text(self) -> None:
        l5, be = FakeL5(), FakeBackend()
        dev = PhoneDevice(l5, be)
        dev.click_key(4)
        dev.click_key(66)
        dev.input_text("abc")
        self.assertEqual(l5.calls, [("key", "back"), ("key", "enter"), ("text", "abc")])
        with self.assertRaises(DeviceError):
            dev.click_key(999)

    def test_start_stop_app_with_fallback(self) -> None:
        seen: list[list[str]] = []

        def fake_runner(args: list[str]):
            seen.append(args)
            rc = 1 if args[1] == "open" else 0
            return subprocess.CompletedProcess(args, rc, '{"ok":true}', "err")

        dev = PhoneDevice(FakeL5(), FakeBackend(), runner=fake_runner)
        dev.start_app("com.netease.my")
        dev.stop_app("com.netease.my")
        self.assertEqual(seen[0][1:3], ["open", "com.netease.my"])
        self.assertEqual(seen[1][1], "shell")
        self.assertIn("monkey -p com.netease.my", seen[1][2])
        self.assertEqual(seen[2][1:3], ["app-stop", "com.netease.my"])
        self.assertEqual(dev.uuid, "phone-turbo-l5")

    def test_start_app_failure_raises(self) -> None:
        def fail_runner(args: list[str]):
            return subprocess.CompletedProcess(args, 1, "", "no device")

        dev = PhoneDevice(FakeL5(), FakeBackend(), runner=fail_runner)
        with self.assertRaises(DeviceError):
            dev.start_app("com.netease.my")
