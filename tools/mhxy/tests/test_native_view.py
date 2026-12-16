import unittest

import numpy as np

from tools.mhxy.native_view import NativeViewAdapter


class FakeDevice:
    def __init__(self) -> None:
        self.uuid = "fake-phone"
        self.shape = (1216, 2640, 3)  # native landscape 2640x1216
        self.calls: list[tuple] = []

    def screencap(self):
        return np.zeros(self.shape, dtype=np.uint8)

    def click(self, x, y):
        self.calls.append(("click", x, y))

    def swipe(self, x1, y1, x2, y2, duration):
        self.calls.append(("swipe", x1, y1, x2, y2, duration))

    def click_key(self, key):
        self.calls.append(("key", key))

    def input_text(self, text):
        self.calls.append(("text", text))

    def start_app(self, intent):
        self.calls.append(("start", intent))

    def stop_app(self, intent):
        self.calls.append(("stop", intent))

    def inactive(self):
        self.calls.append(("inactive",))


class TestNativeViewAdapter(unittest.TestCase):
    def test_screencap_virtual_1280x720_and_back_mapping(self) -> None:
        dev = FakeDevice()
        view = NativeViewAdapter(dev)
        img = view.screencap()
        self.assertEqual(img.shape, (720, 1280, 3))
        self.assertEqual(view.uuid, "fake-phone")

        view.click(640, 360)
        view.swipe(0, 0, 1280, 720, 200)
        view.click_key(4)
        view.input_text("abc")
        view.start_app("com.netease.my")
        view.stop_app("com.netease.my")
        view.inactive()
        self.assertEqual(
            dev.calls,
            [
                ("click", 1320, 608),
                ("swipe", 0, 0, 2639, 1215, 200),
                ("key", 4),
                ("text", "abc"),
                ("start", "com.netease.my"),
                ("stop", "com.netease.my"),
                ("inactive",),
            ],
        )

    def test_clamps_out_of_range_coordinates(self) -> None:
        dev = FakeDevice()
        view = NativeViewAdapter(dev)
        view.screencap()
        view.click(-10, 9999)
        self.assertEqual(dev.calls[-1], ("click", 0, 1215))

    def test_same_size_passthrough(self) -> None:
        dev = FakeDevice()
        dev.shape = (720, 1280, 3)
        view = NativeViewAdapter(dev)
        img = view.screencap()
        self.assertEqual(img.shape, (720, 1280, 3))
        view.click(10, 20)
        self.assertEqual(dev.calls[-1], ("click", 10, 20))


if __name__ == "__main__":
    unittest.main()
