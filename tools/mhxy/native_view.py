from __future__ import annotations

import cv2
import numpy as np

VIRTUAL_WIDTH = 1280
VIRTUAL_HEIGHT = 720


class NativeViewAdapter:
    """把手机原生分辨率画面软件映射到 1280x720 虚拟坐标，不改手机系统分辨率。"""

    def __init__(self, device, width: int = VIRTUAL_WIDTH, height: int = VIRTUAL_HEIGHT) -> None:
        self.device = device
        self.width = int(width)
        self.height = int(height)
        self._raw_w = self.width
        self._raw_h = self.height
        self.uuid = getattr(device, "uuid", "phone-turbo-l5")

    def screencap(self) -> np.ndarray:
        raw = self.device.screencap()
        self._raw_h, self._raw_w = raw.shape[:2]
        if (self._raw_w, self._raw_h) == (self.width, self.height):
            return raw
        return cv2.resize(raw, (self.width, self.height), interpolation=cv2.INTER_AREA)

    def _map(self, x: float, y: float) -> tuple[int, int]:
        nx = int(round(float(x) * self._raw_w / self.width))
        ny = int(round(float(y) * self._raw_h / self.height))
        nx = max(0, min(self._raw_w - 1, nx))
        ny = max(0, min(self._raw_h - 1, ny))
        return nx, ny

    def click(self, x: int, y: int) -> None:
        nx, ny = self._map(x, y)
        self.device.click(nx, ny)

    def swipe(self, x1: int, y1: int, x2: int, y2: int, duration_ms: int) -> None:
        a = self._map(x1, y1)
        b = self._map(x2, y2)
        self.device.swipe(a[0], a[1], b[0], b[1], duration_ms)

    def click_key(self, key: int) -> None:
        self.device.click_key(key)

    def input_text(self, text: str) -> None:
        self.device.input_text(text)

    def start_app(self, intent: str) -> None:
        self.device.start_app(intent)

    def stop_app(self, intent: str) -> None:
        self.device.stop_app(intent)

    def inactive(self) -> None:
        self.device.inactive()
