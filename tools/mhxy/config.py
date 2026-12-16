from __future__ import annotations

import os
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_L5_HOST = "127.0.0.1"
DEFAULT_L5_PORT = 19800
DEFAULT_CONTROL_PORT = 19850
DEFAULT_SCREEN = (720, 1280, 240)  # natural 竖屏 720x1280，游戏横屏后为 16:9 1280x720


def phone_turbo_bin() -> str:
    return os.environ.get("PHONE_TURBO_BIN", "phone-turbo")


def default_omni_host() -> str:
    env = os.environ.get("ESP32_OMNI_HOST", "").strip()
    if env:
        return env.replace("http://", "").replace("https://", "").rstrip("/")
    cache = Path.home() / ".cache" / "phone-turbo" / "omni_host.txt"
    try:
        saved = cache.read_text(encoding="utf-8").strip()
        if saved:
            return saved.replace("http://", "").replace("https://", "").rstrip("/")
    except OSError:
        pass
    return "esp32-omni.local"


def mhxy_repo_dir() -> Path:
    env = os.environ.get("MHXY_REPO", "").strip()
    return Path(env) if env else REPO_ROOT / "third_party" / "Maa_MHXY_MG"


def control_url() -> str:
    return os.environ.get("MHXY_CONTROL_URL", f"http://127.0.0.1:{DEFAULT_CONTROL_PORT}").rstrip("/")
