import unittest

import numpy as np

from tools.mhxy.controller import MhxyController


class FakeDevice:
    def __init__(self, fail_on: str = "") -> None:
        self.uuid = "fake-device"
        self.frame = np.arange(18, dtype=np.uint8).reshape(2, 3, 3)
        self.fail_on = fail_on
        self.calls: list[tuple] = []

    def _maybe_fail(self, name: str) -> None:
        if self.fail_on == name:
            raise RuntimeError(f"{name} failed")

    def screencap(self):
        self._maybe_fail("screencap")
        return self.frame

    def click(self, x, y):
        self._maybe_fail("click")
        self.calls.append(("click", x, y))

    def swipe(self, x1, y1, x2, y2, duration_ms):
        self._maybe_fail("swipe")
        self.calls.append(("swipe", x1, y1, x2, y2, duration_ms))

    def click_key(self, key):
        self._maybe_fail("click_key")
        self.calls.append(("click_key", key))

    def input_text(self, text):
        self._maybe_fail("input_text")
        self.calls.append(("input_text", text))

    def start_app(self, intent):
        self._maybe_fail("start_app")
        self.calls.append(("start_app", intent))

    def stop_app(self, intent):
        self._maybe_fail("stop_app")
        self.calls.append(("stop_app", intent))

    def inactive(self):
        self._maybe_fail("inactive")
        self.calls.append(("inactive",))


class TestMhxyController(unittest.TestCase):
    def test_roundtrip_through_maafw(self) -> None:
        dev = FakeDevice()
        ctrl = MhxyController(dev)
        self.assertEqual(ctrl.get_features(), 0)
        self.assertTrue(ctrl.post_connection().wait().succeeded)
        self.assertEqual(ctrl.uuid, "fake-device")
        job = ctrl.post_screencap().wait()
        self.assertTrue(job.succeeded)
        np.testing.assert_array_equal(job.get(), dev.frame)
        self.assertTrue(ctrl.post_click(2, 1).wait().succeeded)
        self.assertTrue(ctrl.post_swipe(1, 2, 3, 4, 250).wait().succeeded)
        self.assertTrue(ctrl.post_click_key(4).wait().succeeded)
        self.assertTrue(ctrl.post_input_text("你好").wait().succeeded)
        self.assertTrue(ctrl.post_start_app("com.netease.my").wait().succeeded)
        self.assertTrue(ctrl.post_stop_app("com.netease.my").wait().succeeded)
        self.assertEqual(
            dev.calls,
            [
                ("click", 2, 1),
                ("swipe", 1, 2, 3, 4, 250),
                ("click_key", 4),
                ("input_text", "你好"),
                ("start_app", "com.netease.my"),
                ("stop_app", "com.netease.my"),
            ],
        )

    def test_unsupported_touch_and_key_down_return_false(self) -> None:
        ctrl = MhxyController(FakeDevice())
        self.assertFalse(ctrl.touch_down(0, 1, 1, 1))
        self.assertFalse(ctrl.touch_move(0, 1, 1, 1))
        self.assertFalse(ctrl.touch_up(0))
        self.assertFalse(ctrl.key_down(65))
        self.assertFalse(ctrl.key_up(65))

    def test_device_exception_fails_job_without_crashing(self) -> None:
        dev = FakeDevice(fail_on="click")
        ctrl = MhxyController(dev)
        self.assertTrue(ctrl.post_connection().wait().succeeded)
        self.assertFalse(ctrl.post_click(1, 2).wait().succeeded)
        self.assertTrue(ctrl.post_click(1, 2).wait().failed)


if __name__ == "__main__":
    unittest.main()
