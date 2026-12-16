from __future__ import annotations

import sys

import numpy as np
from maa.controller import CustomController

from tools.mhxy.device import PhoneDevice


class MhxyController(CustomController):
    def __init__(self, device: PhoneDevice) -> None:
        self.device = device
        super().__init__()
        # MaaFw rescales screencaps to a default 720-short-side target unless raw
        # size is requested; keep pipeline coordinates 1:1 with the phone frame.
        self.set_screenshot_use_raw_size(True)

    def get_features(self) -> int:
        return 0

    def _guard(self, name: str, fn, *args) -> bool:
        try:
            fn(*args)
            return True
        except Exception as e:
            print(f"[mhxy-controller] {name} failed: {e}", file=sys.stderr)
            return False

    def connect(self) -> bool:
        try:
            self.device.screencap()
            return True
        except Exception as e:
            print(f"[mhxy-controller] connect failed: {e}", file=sys.stderr)
            return False

    def connected(self) -> bool:
        return True

    def request_uuid(self) -> str:
        return self.device.uuid

    def start_app(self, intent: str) -> bool:
        return self._guard("start_app", self.device.start_app, intent)

    def stop_app(self, intent: str) -> bool:
        return self._guard("stop_app", self.device.stop_app, intent)

    def screencap(self) -> np.ndarray:
        return self.device.screencap()

    def click(self, x: int, y: int) -> bool:
        return self._guard("click", self.device.click, int(x), int(y))

    def swipe(self, x1: int, y1: int, x2: int, y2: int, duration: int) -> bool:
        return self._guard("swipe", self.device.swipe, int(x1), int(y1), int(x2), int(y2), int(duration))

    def touch_down(self, contact: int, x: int, y: int, pressure: int) -> bool:
        return False

    def touch_move(self, contact: int, x: int, y: int, pressure: int) -> bool:
        return False

    def touch_up(self, contact: int) -> bool:
        return False

    def click_key(self, keycode: int) -> bool:
        return self._guard("click_key", self.device.click_key, int(keycode))

    def input_text(self, text: str) -> bool:
        return self._guard("input_text", self.device.input_text, text)

    def key_down(self, keycode: int) -> bool:
        return False

    def key_up(self, keycode: int) -> bool:
        return False

    def inactive(self) -> bool:
        return self._guard("inactive", self.device.inactive)
