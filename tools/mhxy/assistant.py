from __future__ import annotations

import threading
import time
from pathlib import Path

import cv2
import numpy as np

ASSETS_DIR = Path(__file__).resolve().parent / "assets"
VIRTUAL_SIZE = (1280, 720)


class AutoAssistant:
    """低开销旁路助手：复用 MaaFramework 最近一帧缓存截图，自动处理战斗攻击/召唤灵技能/跳过剧情确认。"""

    def __init__(self, controller, device, *, interval: float = 0.25, logger=None) -> None:
        self.controller = controller
        self.device = device
        self.interval = interval
        self._logger = logger or (lambda msg: None)
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._last_action: dict[str, float] = {}
        self._templates: dict[str, np.ndarray] = {}
        for name in ("attack_btn_full", "pet_attack", "pet_title", "skip_confirm"):
            tpl = cv2.imread(str(ASSETS_DIR / f"{name}.png"), cv2.IMREAD_GRAYSCALE)
            if tpl is not None:
                self._templates[name] = tpl
        self.shots = 0

    def _match(self, gray: np.ndarray, name: str, roi: tuple[int, int, int, int]) -> float:
        tpl = self._templates.get(name)
        if tpl is None:
            return 0.0
        x, y, w, h = roi
        sub = gray[y : y + h, x : x + w]
        if sub.shape[0] < tpl.shape[0] or sub.shape[1] < tpl.shape[1]:
            return 0.0
        res = cv2.matchTemplate(sub, tpl, cv2.TM_CCOEFF_NORMED)
        return float(res.max())

    def _click(self, key: str, x: int, y: int, label: str, cooldown: float) -> bool:
        now = time.monotonic()
        if now - self._last_action.get(key, 0.0) < cooldown:
            return False
        self._last_action[key] = now
        try:
            self.device.click(x, y)
        except Exception as e:
            self._logger(f"[assistant] {label} click failed: {e}")
            return False
        self._logger(f"[assistant] {label} clicked at ({x},{y})")
        return True

    def poll_once(self, img: np.ndarray) -> str:
        if img is None or getattr(img, "shape", None) is None:
            return ""
        h, w = img.shape[:2]
        if (w, h) != VIRTUAL_SIZE:
            return ""
        gray = cv2.cvtColor(img, cv2.COLOR_BGR2GRAY)
        pet_score = self._match(gray, "pet_title", (900, 250, 350, 120))
        if pet_score >= 0.85:
            if self._click("pet", 992, 516, "pet_auto_attack", 1.2):
                return "pet_auto_attack"
            return ""
        attack_score = self._match(gray, "attack_btn_full", (1040, 600, 200, 120))
        if attack_score >= 0.85:
            if self._click("attack", 1122, 684, "battle_attack", 1.0):
                return "battle_attack"
            return ""
        skip_score = self._match(gray, "skip_confirm", (650, 440, 300, 120))
        if skip_score >= 0.85:
            if self._click("skip", 776, 507, "skip_story", 1.0):
                return "skip_story"
        return ""

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                img = self.controller.cached_image
            except Exception:
                img = None
            if img is not None and getattr(img, "shape", None) is not None:
                self.shots += 1
                try:
                    self.poll_once(img)
                except Exception as e:
                    self._logger(f"[assistant] poll error: {e}")
            self._stop.wait(self.interval)

    def start(self) -> None:
        if self._thread is not None and self._thread.is_alive():
            return
        self._stop.clear()
        self._thread = threading.Thread(target=self._run, daemon=True, name="mhxy-auto-assistant")
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=1.0)
            self._thread = None
