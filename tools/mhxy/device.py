from __future__ import annotations

import subprocess
from typing import Callable

import numpy as np

from tools.mhxy.config import phone_turbo_bin
from tools.mhxy.l5 import L5Client


class DeviceError(RuntimeError):
    pass


class PhoneDevice:
    KEY_NAMES = {3: "home", 4: "back", 66: "enter", 67: "del", 24: "vol_up", 25: "vol_down"}

    def __init__(
        self,
        l5: L5Client,
        backend,
        phone_bin: str | None = None,
        runner: Callable[[list[str]], subprocess.CompletedProcess[str]] | None = None,
        uuid: str = "phone-turbo-l5",
    ) -> None:
        self.l5 = l5
        self.backend = backend
        self.phone_bin = phone_bin or phone_turbo_bin()
        self._runner = runner or (
            lambda args: subprocess.run(args, capture_output=True, text=True, timeout=20.0)
        )
        self.uuid = uuid

    def screencap(self) -> np.ndarray:
        img = self.l5.shot_bgr()
        self.backend.set_frame_size(int(img.shape[1]), int(img.shape[0]))
        return img

    def click(self, x: int, y: int) -> None:
        self.backend.tap(int(x), int(y), 40)

    def swipe(self, x1: int, y1: int, x2: int, y2: int, duration_ms: int) -> None:
        self.backend.swipe(int(x1), int(y1), int(x2), int(y2), int(duration_ms))

    def click_key(self, key: int) -> None:
        name = self.KEY_NAMES.get(int(key))
        if not name:
            raise DeviceError(f"不支持的按键键码: {key}")
        self.l5.key(name)

    def input_text(self, text: str) -> None:
        self.l5.text(str(text))

    def start_app(self, intent: str) -> None:
        res = self._runner([self.phone_bin, "open", intent])
        if res.returncode != 0:
            res = self._runner(
                [self.phone_bin, "shell", f"monkey -p {intent} -c android.intent.category.LAUNCHER 1"]
            )
        if res.returncode != 0:
            raise DeviceError(f"启动应用失败: {intent}: {res.stderr.strip()[:200]}")

    def stop_app(self, intent: str) -> None:
        res = self._runner([self.phone_bin, "app-stop", intent])
        if res.returncode != 0:
            raise DeviceError(f"停止应用失败: {intent}: {res.stderr.strip()[:200]}")

    def inactive(self) -> None:
        return None
