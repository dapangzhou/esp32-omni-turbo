from __future__ import annotations

import json
import socket
import struct
import subprocess
import threading
from typing import Callable

import cv2
import numpy as np

from tools.mhxy.config import DEFAULT_L5_HOST, DEFAULT_L5_PORT, phone_turbo_bin


class L5Error(RuntimeError):
    pass


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    chunks = bytearray()
    while len(chunks) < n:
        part = sock.recv(n - len(chunks))
        if not part:
            raise L5Error("L5 内核连接意外关闭")
        chunks.extend(part)
    return bytes(chunks)


class L5Client:
    def __init__(self, host: str = DEFAULT_L5_HOST, port: int = DEFAULT_L5_PORT, timeout: float = 8.0) -> None:
        self.host = host
        self.port = port
        self.timeout = timeout
        self._sock: socket.socket | None = None
        self._lock = threading.Lock()

    def close(self) -> None:
        with self._lock:
            self._drop_locked()

    def _drop_locked(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None

    def _connect_locked(self, timeout: float) -> socket.socket:
        sock = socket.create_connection((self.host, self.port), timeout=timeout)
        sock.settimeout(timeout)
        self._sock = sock
        return sock

    def raw_call(self, line: str, timeout: float | None = None) -> tuple[str, bytes]:
        if not line or "\n" in line or "\r" in line:
            raise L5Error("L5 命令不合法")
        eff = self.timeout if timeout is None else timeout
        with self._lock:
            last_err: Exception | None = None
            for _ in (0, 1):
                try:
                    sock = self._sock or self._connect_locked(eff)
                    sock.settimeout(eff)
                    sock.sendall((line + "\n").encode("utf-8"))
                    header = _recv_exact(sock, 8)
                    magic = header[:4].decode("ascii", errors="replace")
                    size = struct.unpack(">I", header[4:8])[0]
                    return magic, _recv_exact(sock, size)
                except TimeoutError as e:
                    self._drop_locked()
                    raise L5Error(f"L5 操作超时 {self.host}:{self.port}: {e}") from e
                except (OSError, L5Error) as e:
                    last_err = e
                    self._drop_locked()
            raise L5Error(f"L5 内核连接失败 {self.host}:{self.port}: {last_err}") from last_err

    def call_json(self, line: str, timeout: float | None = None) -> dict:
        magic, payload = self.raw_call(line, timeout=timeout)
        if magic != "JSON":
            raise L5Error(f"L5 返回非 JSON 帧: {magic}")
        try:
            data = json.loads(payload.decode("utf-8"))
        except Exception as e:
            raise L5Error(f"L5 返回非法 JSON: {e}") from e
        if not data.get("ok"):
            raise L5Error(str(data.get("error", "L5 命令失败")))
        return data

    def info(self) -> dict:
        return self.call_json("INFO")

    def shot_bgr(self, quality: int = 95, max_size: int = 0, timeout: float = 10.0) -> np.ndarray:
        magic, payload = self.raw_call(f"SHOT\t{max_size}\t{quality}", timeout=timeout)
        if magic != "JPEG":
            raise L5Error(f"截图返回非 JPEG 帧: {magic}")
        img = cv2.imdecode(np.frombuffer(payload, dtype=np.uint8), cv2.IMREAD_COLOR)
        if img is None:
            raise L5Error("JPEG 解码失败")
        return img

    def tap(self, x: int, y: int, hold_ms: int = 40) -> dict:
        return self.call_json(f"TAP\t{int(x)}\t{int(y)}\t{int(hold_ms)}", timeout=5.0)

    def swipe(self, x1: int, y1: int, x2: int, y2: int, duration_ms: int, natural: bool = True) -> dict:
        timeout = max(4.0, duration_ms / 1000.0 + 2.0)
        nat = 1 if natural else 0
        return self.call_json(
            f"SWIPE\t{int(x1)}\t{int(y1)}\t{int(x2)}\t{int(y2)}\t{int(duration_ms)}\t{nat}", timeout=timeout
        )

    def key(self, name: str) -> dict:
        safe = name.replace("\t", "").replace("\n", "").replace("\r", "")
        return self.call_json(f"KEY\t{safe}", timeout=5.0)

    def text(self, content: str) -> dict:
        safe = content.replace("\t", " ").replace("\n", " ")
        return self.call_json("TEXT\t" + safe, timeout=8.0)


def _default_shell_runner(cmd: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([phone_turbo_bin(), "shell", cmd], capture_output=True, text=True, timeout=15.0)


def ensure_phone_ready(runner: Callable[[list[str]], subprocess.CompletedProcess[str]] | None = None) -> None:
    run = runner or (lambda args: subprocess.run(args, capture_output=True, text=True, timeout=15.0))
    res = run([phone_turbo_bin(), "status"])
    if res.returncode != 0:
        raise L5Error(f"phone-turbo status 失败: {res.stderr.strip()[:200]}")


def set_screen_mode(width: int = 720, height: int = 1280, density: int = 240, shell_runner=None) -> None:
    run = shell_runner or _default_shell_runner
    res = run(f"wm size {width}x{height}; wm density {density}")
    if res.returncode != 0:
        raise L5Error(f"切换 16:9 分辨率失败: {res.stderr.strip()[:200]}")


def reset_screen_mode(shell_runner=None) -> None:
    run = shell_runner or _default_shell_runner
    res = run("wm size reset; wm density reset")
    if res.returncode != 0:
        raise L5Error(f"恢复分辨率失败: {res.stderr.strip()[:200]}")
