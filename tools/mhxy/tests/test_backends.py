import json
import unittest
from urllib.parse import parse_qs, urlparse

from tools.mhxy.backends import AutoFallbackBackend, DaemonBackend, Esp32HidBackend, InputError


class FakeL5:
    def __init__(self, fail: bool = False) -> None:
        self.calls: list[tuple] = []
        self.fail = fail

    def tap(self, x, y, hold_ms=40):
        if self.fail:
            raise RuntimeError("inject failed")
        self.calls.append(("tap", x, y, hold_ms))
        return {"ok": True}

    def swipe(self, x1, y1, x2, y2, duration_ms, natural=True):
        if self.fail:
            raise RuntimeError("inject failed")
        self.calls.append(("swipe", x1, y1, x2, y2, duration_ms))
        return {"ok": True}


class FakeResp:
    def __init__(self, obj: dict) -> None:
        self._data = json.dumps(obj).encode("utf-8")

    def read(self) -> bytes:
        return self._data

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False


class TestDaemonBackend(unittest.TestCase):
    def test_forwards_to_l5(self) -> None:
        l5 = FakeL5()
        b = DaemonBackend(l5)
        b.set_frame_size(1280, 720)
        b.tap(640, 360)
        b.swipe(10, 20, 30, 40, 200)
        self.assertEqual(l5.calls, [("tap", 640, 360, 40), ("swipe", 10, 20, 30, 40, 200)])


class TestEsp32HidBackend(unittest.TestCase):
    def test_normalized_tap_and_swipe_urls(self) -> None:
        urls: list[str] = []

        def opener(url: str, timeout: float = 0):
            urls.append(url)
            return FakeResp({"ok": True, "action": "tap"})

        b = Esp32HidBackend("192.168.2.121", opener=opener)
        b.set_frame_size(1281, 721)
        b.tap(640, 360, 45)
        b.swipe(0, 0, 1280, 720, 220)
        q1 = parse_qs(urlparse(urls[0]).query)
        self.assertEqual(urlparse(urls[0]).hostname, "192.168.2.121")
        self.assertEqual(q1["action"], ["tap"])
        self.assertEqual(q1["nx"], ["0.5000"])
        self.assertEqual(q1["ny"], ["0.5000"])
        self.assertEqual(q1["hold_ms"], ["45"])
        q2 = parse_qs(urlparse(urls[1]).query)
        self.assertEqual(q2["action"], ["swipe"])
        self.assertEqual(q2["nx2"], ["1.0000"])
        self.assertEqual(q2["dur_ms"], ["220"])

    def test_non_ok_response_raises(self) -> None:
        def opener(url: str, timeout: float = 0):
            return FakeResp({"ok": False, "error": "BLE HID not connected"})

        b = Esp32HidBackend("esp32-omni.local", opener=opener)
        with self.assertRaises(InputError):
            b.tap(10, 10)


class TestAutoFallback(unittest.TestCase):
    def test_fallback_on_primary_failure(self) -> None:
        primary = DaemonBackend(FakeL5(fail=True))
        esp_calls: list[tuple] = []

        class FakeEsp:
            def set_frame_size(self, cols, rows):
                pass

            def tap(self, x, y, hold_ms=40):
                esp_calls.append(("tap", x, y, hold_ms))

            def swipe(self, x1, y1, x2, y2, duration_ms):
                esp_calls.append(("swipe", x1, y1, x2, y2, duration_ms))

        b = AutoFallbackBackend(primary, FakeEsp())
        b.tap(1, 2)
        b.swipe(1, 2, 3, 4, 100)
        self.assertEqual(b.last_used, "fallback")
        self.assertEqual(esp_calls, [("tap", 1, 2, 40), ("swipe", 1, 2, 3, 4, 100)])

    def test_no_fallback_reraises(self) -> None:
        b = AutoFallbackBackend(DaemonBackend(FakeL5(fail=True)), None)
        with self.assertRaises(RuntimeError):
            b.tap(1, 2)
