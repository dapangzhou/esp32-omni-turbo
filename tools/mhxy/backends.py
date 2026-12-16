from __future__ import annotations

import json
import urllib.parse
import urllib.request

from tools.mhxy.l5 import L5Client


class InputError(RuntimeError):
    pass


class DaemonBackend:
    def __init__(self, l5: L5Client) -> None:
        self.l5 = l5

    def set_frame_size(self, cols: int, rows: int) -> None:
        return None

    def tap(self, x: int, y: int, hold_ms: int = 40) -> None:
        self.l5.tap(int(x), int(y), int(hold_ms))

    def swipe(self, x1: int, y1: int, x2: int, y2: int, duration_ms: int) -> None:
        self.l5.swipe(int(x1), int(y1), int(x2), int(y2), int(duration_ms))


class Esp32HidBackend:
    def __init__(self, host: str, timeout: float = 4.0, opener=urllib.request.urlopen) -> None:
        self.host = host.replace("http://", "").replace("https://", "").rstrip("/")
        self.timeout = timeout
        self._open = opener
        self.cols = 1280
        self.rows = 720

    def set_frame_size(self, cols: int, rows: int) -> None:
        self.cols, self.rows = max(1, int(cols)), max(1, int(rows))

    def _nx(self, x: int) -> float:
        return max(0.0, min(1.0, float(x) / max(1, self.cols - 1)))

    def _ny(self, y: int) -> float:
        return max(0.0, min(1.0, float(y) / max(1, self.rows - 1)))

    def _get(self, **params) -> dict:
        clean = {k: (f"{v:.4f}" if isinstance(v, float) else str(v)) for k, v in params.items()}
        url = f"http://{self.host}/api/hid?{urllib.parse.urlencode(clean)}"
        try:
            with self._open(url, timeout=self.timeout) as resp:
                data = json.loads(resp.read().decode("utf-8"))
        except Exception as e:
            raise InputError(f"ESP32 HID 请求失败: {e}") from e
        if not data.get("ok"):
            raise InputError(f"ESP32 HID 返回失败: {data}")
        return data

    def tap(self, x: int, y: int, hold_ms: int = 40) -> None:
        self._get(action="tap", nx=self._nx(x), ny=self._ny(y), hold_ms=int(hold_ms))

    def swipe(self, x1: int, y1: int, x2: int, y2: int, duration_ms: int) -> None:
        self._get(
            action="swipe",
            nx1=self._nx(x1), ny1=self._ny(y1),
            nx2=self._nx(x2), ny2=self._ny(y2),
            dur_ms=int(duration_ms),
        )


class AutoFallbackBackend:
    def __init__(self, primary, fallback=None) -> None:
        self.primary = primary
        self.fallback = fallback
        self.last_used = "primary"

    def set_frame_size(self, cols: int, rows: int) -> None:
        self.primary.set_frame_size(cols, rows)
        if self.fallback is not None:
            self.fallback.set_frame_size(cols, rows)

    def _run(self, method: str, *args) -> None:
        try:
            getattr(self.primary, method)(*args)
            self.last_used = "primary"
        except Exception:
            if self.fallback is None:
                raise
            getattr(self.fallback, method)(*args)
            self.last_used = "fallback"

    def tap(self, x: int, y: int, hold_ms: int = 40) -> None:
        self._run("tap", x, y, hold_ms)

    def swipe(self, x1: int, y1: int, x2: int, y2: int, duration_ms: int) -> None:
        self._run("swipe", x1, y1, x2, y2, duration_ms)
