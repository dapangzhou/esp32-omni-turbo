# 梦幻西游手游方案 B 开发计划（MaaFramework + L5 内核 + ESP32）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 让 MaaFramework 在 Mac 上运行 Maa_MHXY_MG 的成熟识别与任务流水线，同时把截屏/点击/启停桥接到我们自己的手机 L5 内核与 ESP32 BLE HID，并开放给小胖语音与电脑控制服务。

**Architecture:** 新增 `tools/mhxy/` Python 子系统：`IpcProvider` 实现 MaaFramework 2.5 IPC Provider 协议（ZeroMQ PAIR，raw BGR8 截屏、click/swipe/click_key/input_text/start_app/stop_app）；截屏走手机 L5 内核 `SHOT\t0\t95`（1280×720 横屏），点击默认走 L5 `injectInputEvent`、可切换 ESP32 `/api/hid` 物理触控；`runner.py` 用 `maa` Python 绑定加载 `third_party/Maa_MHXY_MG` 的 `resource/base` 流水线与 OCR 模型；`control.py` 暴露本地 HTTP `/start` `/stop` `/status` 给 voice-daemon 与 ESP32 独立语音。

**Tech Stack:** Python 3.13（uv venv，`MaaFw==5.16.1`、`pyzmq`、`opencv-python-headless`、`numpy`）、MaaFramework IPC Controller Provider v1、手机 L5 内核 2.1.0-L5（PhoneTurboServer）、ESP32-S3 小胖 ESP-IDF v5.5 固件、voice-daemon 标准库 HTTP、Go phone-turbo CLI。

**Spec:** 本计划 §1（2026-12-16 对话确定的方案 B：复用 Maa_MHXY_MG 流水线，自建 IPC Provider 桥接现有硬件，A 的 APK 仅作冒烟对照）。

## Global Constraints

- 运行环境：macOS arm64（当前工作区 `/Users/zhouzhongwei/Desktop/ESP32 项目开发`），Go 1.27.5，系统 python3 为 3.9.6（不得用于 maafw/pyzmq），统一用 `tools/mhxy/.venv`（Python 3.13）。
- 手机：vivo V2419A / Android 17（API 37）/ 1216×2640 竖屏 / L5 内核 2.1.0-L5；无 root，已装 Shizuku 13.6.0；方案 B **不依赖 Shizuku/root**，也不依赖 MaaFwApp。
- 游戏：梦幻西游手游官服包名 `com.netease.my`（九游 `com.netease.my.uc`），**当前手机未安装**，执行真实任务前必须由用户安装并登录。
- 资源分辨率：Maa_MHXY_MG v4.0.6 的模板/roi 按 1280×720（16:9）制作。自动化期间必须把手机逻辑分辨率切成 `wm size 720x1280; wm density 240`（横屏 1280×720），结束/异常退出必须 `wm size reset; wm density reset`；日志需打印 `wm size` 校验。
- Maa_MHXY_MG（MIT）只读放在 `third_party/Maa_MHXY_MG/`（gitignore），不修改其源码；OCR 模型已在其仓库 `resource/base/model/ocr/`（`det.onnx`、`rec.onnx`、`keys.txt`），不拉取 430MB 的 `MaaCommonAssets` 子模块。
- 依赖版本固定：`MaaFw==5.16.1`（与 Maa_MHXY_MG requirements 一致）、`pyzmq>=26.0`、`opencv-python-headless>=4.10`、`numpy>=1.26`；Python 包放 `tools/`（`tools/__init__.py`、`tools/mhxy/__init__.py`、`tools/mhxy/tests/__init__.py`），从仓库根用 `python -m tools.mhxy.<mod>` 运行。
- 所有新测试用 `unittest`，从仓库根运行：`tools/mhxy/.venv/bin/python -m unittest discover -s tools/mhxy/tests -t . -v`。
- 控制服务默认只监听 `127.0.0.1:19850`；ESP32 直连时才显式 `--host 0.0.0.0`，仅限可信局域网。
- 安全红线：不修改游戏文件、不绕过反作弊/锁屏/支付；程序只做截图识别 + 模拟点击。提醒用户自动化可能违反游戏用户协议、存在封号风险，只在自己的号低频学习测试，不用于多开牟利/交易。
- 不提交密钥、`third_party/`、`tools/mhxy/.venv/`、运行日志与截图。

---

## 1. 背景与架构

```
┌──────────────────────────── Mac（macOS arm64） ────────────────────────────┐
│  python -m tools.mhxy.runner serve  (control.py, 127.0.0.1:19850)          │
│    /start?task=shimen_renwu  /stop  /status  /tasks                        │
│        │ 子进程                                                             │
│        ▼                                                                    │
│  python -m tools.mhxy.runner run <entry>                                    │
│    ├─ MaaFramework (maa) Tasker + Resource                                  │
│    │     Resource.load ← third_party/Maa_MHXY_MG/resource/base(+overlay)    │
│    │     Tasker.bind(resource, IpcController)                               │
│    └─ IpcProvider (provider.py, ZeroMQ PAIR, raw BGR8 截图 / 点击 / 启动)     │
│          ├─ screencap ─► L5Client.shot_bgr() ─ adb forward 19800 ─┐         │
│          ├─ click/swipe ─► backend: DaemonBackend(L5) 或          │         │
│          │                 Esp32HidBackend(/api/hid)              │         │
│          └─ start_app/stop_app ─► phone-turbo open / app-stop     │         │
│  voice-daemon (skills.py) ─HTTP─► 127.0.0.1:19850                   │         │
└─────────────────────────────────────────────────────────────────────┼─────────┘
                                                                      ▼
                 vivo V2419A (Android 17)  L5 内核 PhoneTurboServer 2.1.0-L5
                   UiAutomation.takeScreenshot / InputManagerGlobal 注入
                   wm size 720x1280 + wm density 240 → 横屏 1280x720
                                   ▲
            ESP32-S3 小胖（Wi-Fi HTTP /api/mhxy + /api/ai；BLE HID 物理触控备用）
```

### 文件职责地图

| 文件 | 责任 |
|---|---|
| `tools/__init__.py`、`tools/mhxy/__init__.py`、`tools/mhxy/tests/__init__.py` | 包标记 |
| `tools/mhxy/requirements.txt` | 固定 Python 依赖 |
| `tools/mhxy/config.py` | 路径、L5 端口、omni 主机、控制服务 URL |
| `tools/mhxy/tasks.py` | 解析 Maa_MHXY_MG `tasks/*.json`、中文名/entry 解析 |
| `tools/mhxy/l5.py` | L5 内核帧协议 TCP 客户端、`SHOT` 解码、分辨率切换（`phone-turbo shell`） |
| `tools/mhxy/backends.py` | 输入后端：`DaemonBackend` / `Esp32HidBackend` / `AutoFallbackBackend` |
| `tools/mhxy/device.py` | `PhoneDevice`：截屏、点击、滑动、按键、文本、启停 App |
| `tools/mhxy/provider.py` | MaaFramework IPC Provider v1（ZeroMQ PAIR），可独立 `python -m tools.mhxy.provider` |
| `tools/mhxy/runner.py` | `MhxySession`（provider 线程 + Maa Resource/Tasker）、`list/run/serve` CLI |
| `tools/mhxy/control.py` | HTTP 控制服务（`/health /tasks /start /stop /status`）与任务子进程管理 |
| `voice-daemon/skills.py` | 增加梦幻西游语音意图（开始师门/抓鬼/宝图/帮派签到、进度、停止、打开 App） |
| `esp32-omni-idf/main/standalone_ai.h`、`main.cpp` | 小胖片上语音触发控制服务、`/api/mhxy` 配置地址 |
| `Makefile`、`README.md` | `mhxy-setup / mhxy-test / mhxy-run / mhxy-serve` 与使用文档 |

---

## 2. 任务分解

### Task 1: Python 环境、依赖与配置模块

**Files:**
- Create: `tools/__init__.py`, `tools/mhxy/__init__.py`, `tools/mhxy/tests/__init__.py`, `tools/mhxy/requirements.txt`, `tools/mhxy/config.py`, `tools/mhxy/tests/test_config.py`
- Modify: `.gitignore`

**Interfaces:**
- Consumes: 无
- Produces: `config.REPO_ROOT: Path`、`config.DEFAULT_L5_PORT == 19800`、`config.DEFAULT_CONTROL_PORT == 19850`、`config.DEFAULT_SCREEN == (720, 1280, 240)`、`config.phone_turbo_bin() -> str`、`config.default_omni_host() -> str`、`config.mhxy_repo_dir() -> Path`、`config.control_url() -> str`

- [ ] **Step 1: 创建依赖文件、包标记与虚拟环境**

```bash
mkdir -p tools/mhxy/tests
touch tools/__init__.py tools/mhxy/__init__.py tools/mhxy/tests/__init__.py
```

`tools/mhxy/requirements.txt`:
```text
MaaFw==5.16.1
pyzmq>=26.0
opencv-python-headless>=4.10
numpy>=1.26
```

运行：
```bash
~/.local/bin/uv venv --python 3.13 tools/mhxy/.venv
~/.local/bin/uv pip install --python tools/mhxy/.venv/bin/python -r tools/mhxy/requirements.txt
tools/mhxy/.venv/bin/python -c "import zmq, cv2, numpy; from maa.controller import IpcController; print('deps ok')"
```
Expected: `deps ok`（若网络需要代理，可先在当前 shell 设置 `HTTPS_PROXY=http://127.0.0.1:7897` 后再运行安装命令）。

- [ ] **Step 2: 写失败测试**

`tools/mhxy/tests/test_config.py`:
```python
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tools.mhxy import config


class TestConfig(unittest.TestCase):
    def test_defaults(self) -> None:
        self.assertEqual(config.DEFAULT_L5_PORT, 19800)
        self.assertEqual(config.DEFAULT_CONTROL_PORT, 19850)
        self.assertEqual(config.DEFAULT_SCREEN, (720, 1280, 240))
        self.assertEqual(config.REPO_ROOT.name, "ESP32 项目开发")

    def test_mhxy_repo_env(self) -> None:
        with mock.patch.dict(os.environ, {"MHXY_REPO": "/tmp/mhxy"}):
            self.assertEqual(config.mhxy_repo_dir(), Path("/tmp/mhxy"))

    def test_default_omni_host_priority(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            cache = Path(td) / ".cache" / "phone-turbo" / "omni_host.txt"
            cache.parent.mkdir(parents=True)
            cache.write_text("192.168.2.121\n", encoding="utf-8")
            with mock.patch.dict(os.environ, {"HOME": td, "ESP32_OMNI_HOST": ""}, clear=False):
                self.assertEqual(config.default_omni_host(), "192.168.2.121")
            with mock.patch.dict(os.environ, {"HOME": td, "ESP32_OMNI_HOST": "http://10.0.0.5/"}):
                self.assertEqual(config.default_omni_host(), "10.0.0.5")
```

- [ ] **Step 3: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest discover -s tools/mhxy/tests -t . -v`
Expected: FAIL（`ImportError: cannot import name 'config' from 'tools.mhxy'`）

- [ ] **Step 4: 实现 `config.py`**

`tools/mhxy/config.py`:
```python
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
```

`.gitignore` 追加：
```text
tools/mhxy/.venv/
tools/mhxy/logs/
third_party/
```

- [ ] **Step 5: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest discover -s tools/mhxy/tests -t . -v`
Expected: 3 tests PASS

- [ ] **Step 6: 提交**

```bash
git add tools .gitignore
git commit -m "feat(mhxy): add route-B python scaffold and config for MaaFramework bridge"
```

---

### Task 2: 拉取 Maa_MHXY_MG 资源并实现任务索引 `tasks.py`

**Files:**
- Create: `tools/mhxy/tasks.py`, `tools/mhxy/tests/test_tasks.py`
- Clone (gitignored): `third_party/Maa_MHXY_MG`

**Interfaces:**
- Consumes: 无
- Produces: `TaskInfo(name: str, entry: str)`（frozen dataclass）、`load_tasks(repo_dir: Path) -> list[TaskInfo]`、`resolve_task(repo_dir: Path, query: str) -> str`

- [ ] **Step 1: 克隆资源仓库并确认 OCR 模型存在**

```bash
mkdir -p third_party
git clone --depth 1 https://github.com/gitlihang/Maa_MHXY_MG.git third_party/Maa_MHXY_MG
ls -lh third_party/Maa_MHXY_MG/resource/base/model/ocr/det.onnx third_party/Maa_MHXY_MG/resource/base/model/ocr/rec.onnx third_party/Maa_MHXY_MG/resource/base/model/ocr/keys.txt
ls third_party/Maa_MHXY_MG/tasks | head
```
Expected: 三个模型文件存在（约 4.7MB / 16.5MB / 74KB），`tasks/` 下有 `shimen_renwu.json` 等。

- [ ] **Step 2: 写失败测试**

`tools/mhxy/tests/test_tasks.py`:
```python
import json
import tempfile
import unittest
from pathlib import Path

from tools.mhxy.tasks import TaskInfo, load_tasks, resolve_task


class TestTasks(unittest.TestCase):
    def setUp(self) -> None:
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        self.repo = Path(self._td.name)
        tasks = self.repo / "tasks"
        tasks.mkdir()
        (tasks / "shimen.json").write_text(
            json.dumps({"task": [{"name": "师门任务", "entry": "shimen_renwu"}]}, ensure_ascii=False),
            encoding="utf-8",
        )
        (tasks / "zhuogui.json").write_text(
            json.dumps({"task": [{"name": "捉鬼任务", "entry": "zhuogui_hundui"}]}, ensure_ascii=False),
            encoding="utf-8",
        )

    def test_load_tasks(self) -> None:
        tasks = load_tasks(self.repo)
        self.assertIn(TaskInfo(name="师门任务", entry="shimen_renwu"), tasks)
        self.assertEqual(len(tasks), 2)

    def test_resolve_by_entry_name_and_substring(self) -> None:
        self.assertEqual(resolve_task(self.repo, "shimen_renwu"), "shimen_renwu")
        self.assertEqual(resolve_task(self.repo, "师门任务"), "shimen_renwu")
        self.assertEqual(resolve_task(self.repo, "师门"), "shimen_renwu")
        self.assertEqual(resolve_task(self.repo, "捉鬼"), "zhuogui_hundui")

    def test_resolve_ambiguous_and_unknown(self) -> None:
        with self.assertRaises(ValueError):
            resolve_task(self.repo, "任务")
        with self.assertRaises(ValueError):
            resolve_task(self.repo, "不存在的任务")
        with self.assertRaises(ValueError):
            resolve_task(self.repo, "  ")


@unittest.skipUnless(
    (Path(__file__).resolve().parents[3] / "third_party" / "Maa_MHXY_MG" / "tasks").exists(),
    "需要 third_party/Maa_MHXY_MG",
)
class TestRealTasks(unittest.TestCase):
    def test_real_entries(self) -> None:
        repo = Path(__file__).resolve().parents[3] / "third_party" / "Maa_MHXY_MG"
        self.assertEqual(resolve_task(repo, "师门"), "shimen_renwu")
        self.assertEqual(resolve_task(repo, "宝图"), "baotu_renwu")
        self.assertEqual(resolve_task(repo, "帮派签到"), "bangpai_qiandao")
```

- [ ] **Step 3: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_tasks -v`
Expected: FAIL（`No module named 'tools.mhxy.tasks'`）

- [ ] **Step 4: 实现 `tasks.py`**

`tools/mhxy/tasks.py`:
```python
from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class TaskInfo:
    name: str
    entry: str


def load_tasks(repo_dir: Path) -> list[TaskInfo]:
    out: list[TaskInfo] = []
    for p in sorted((Path(repo_dir) / "tasks").glob("*.json")):
        data = json.loads(p.read_text(encoding="utf-8"))
        for item in data.get("task", []):
            name = str(item.get("name", "")).strip()
            entry = str(item.get("entry", "")).strip()
            if name and entry:
                out.append(TaskInfo(name=name, entry=entry))
    return out


def resolve_task(repo_dir: Path, query: str) -> str:
    q = query.strip()
    if not q:
        raise ValueError("任务名不能为空")
    tasks = load_tasks(repo_dir)
    for t in tasks:
        if t.entry == q:
            return t.entry
    for t in tasks:
        if t.name == q:
            return t.entry
    hits = [t for t in tasks if q in t.name or q in t.entry]
    entries = sorted({t.entry for t in hits})
    if len(entries) == 1:
        return entries[0]
    if not entries:
        raise ValueError(f"未找到任务: {q}")
    names = ", ".join(f"{t.name}={t.entry}" for t in hits[:8])
    raise ValueError(f"任务名不唯一: {q}（候选: {names}）")
```

- [ ] **Step 5: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_tasks -v`
Expected: 4 tests PASS（含真实仓库 `TestRealTasks`）

- [ ] **Step 6: 提交**

```bash
git add tools/mhxy/tasks.py tools/mhxy/tests/test_tasks.py
git commit -m "feat(mhxy): index Maa_MHXY_MG tasks and resolve Chinese names to pipeline entries"
```

---

### Task 3: L5 内核客户端与 16:9 分辨率切换 `l5.py`

**Files:**
- Create: `tools/mhxy/l5.py`, `tools/mhxy/tests/test_l5.py`

**Interfaces:**
- Consumes: `tools.mhxy.config`（`DEFAULT_L5_HOST`、`DEFAULT_L5_PORT`、`phone_turbo_bin`）
- Produces: `L5Error`、`L5Client(host="127.0.0.1", port=19800, timeout=8.0)` 的 `raw_call(line, timeout=None) -> (magic, payload)`、`call_json(line, timeout=None) -> dict`、`info() -> dict`、`shot_bgr(quality=95, max_size=0, timeout=10.0) -> np.ndarray`、`tap(x, y, hold_ms=40)`、`swipe(x1, y1, x2, y2, duration_ms, natural=True)`、`key(name)`、`text(content)`；模块函数 `ensure_phone_ready(runner=None)`、`set_screen_mode(width=720, height=1280, density=240, shell_runner=None)`、`reset_screen_mode(shell_runner=None)`

- [ ] **Step 1: 写失败测试**

`tools/mhxy/tests/test_l5.py`:
```python
import json
import socket
import struct
import subprocess
import threading
import unittest

import cv2
import numpy as np

from tools.mhxy.l5 import L5Client, L5Error, reset_screen_mode, set_screen_mode


def _recv_line(conn: socket.socket) -> str:
    buf = bytearray()
    while True:
        ch = conn.recv(1)
        if not ch or ch == b"\n":
            break
        buf.extend(ch)
    return buf.decode("utf-8")


class FakeL5Server:
    def __init__(self) -> None:
        img = np.zeros((4, 6, 3), dtype=np.uint8)
        img[:, :, 2] = 200
        ok, buf = cv2.imencode(".jpg", img)
        assert ok
        self.jpg = buf.tobytes()
        self.lines: list[str] = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.port = self.sock.getsockname()[1]
        self._stop = False
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _send_frame(self, conn: socket.socket, magic: str, payload: bytes) -> None:
        conn.sendall(magic.encode("ascii") + struct.pack(">I", len(payload)) + payload)

    def _serve(self) -> None:
        while not self._stop:
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            with conn:
                line = _recv_line(conn)
                self.lines.append(line)
                cmd = line.split("\t")[0]
                if cmd == "SHOT":
                    self._send_frame(conn, "JPEG", self.jpg)
                elif cmd == "FAIL":
                    self._send_frame(conn, "JSON", json.dumps({"ok": False, "error": "boom"}).encode())
                else:
                    self._send_frame(conn, "JSON", json.dumps({"ok": True}).encode())

    def close(self) -> None:
        self._stop = True
        self.sock.close()


class TestL5Client(unittest.TestCase):
    def setUp(self) -> None:
        self.srv = FakeL5Server()
        self.addCleanup(self.srv.close)
        self.cli = L5Client(port=self.srv.port, timeout=2.0)

    def test_shot_decodes_jpeg(self) -> None:
        img = self.cli.shot_bgr()
        self.assertEqual(img.shape, (4, 6, 3))
        self.assertEqual(self.srv.lines[-1], "SHOT\t0\t95")

    def test_tap_swipe_key_text(self) -> None:
        self.cli.tap(10, 20, 35)
        self.cli.swipe(1, 2, 3, 4, 250)
        self.cli.key("home")
        self.cli.text("a\tb\nc")
        self.assertEqual(self.srv.lines[0], "TAP\t10\t20\t35")
        self.assertEqual(self.srv.lines[1], "SWIPE\t1\t2\t3\t4\t250\t1")
        self.assertEqual(self.srv.lines[2], "KEY\thome")
        self.assertEqual(self.srv.lines[3], "TEXT\ta b c")

    def test_json_error_raises(self) -> None:
        with self.assertRaises(L5Error):
            self.cli.call_json("FAIL")


class TestScreenMode(unittest.TestCase):
    def test_set_and_reset_commands(self) -> None:
        seen: list[str] = []

        def fake_shell(cmd: str) -> subprocess.CompletedProcess[str]:
            seen.append(cmd)
            return subprocess.CompletedProcess([], 0, "", "")

        set_screen_mode(shell_runner=fake_shell)
        reset_screen_mode(shell_runner=fake_shell)
        self.assertEqual(seen, ["wm size 720x1280; wm density 240", "wm size reset; wm density reset"])

    def test_shell_failure_raises(self) -> None:
        def bad_shell(cmd: str) -> subprocess.CompletedProcess[str]:
            return subprocess.CompletedProcess([], 1, "", "denied")

        with self.assertRaises(L5Error):
            set_screen_mode(shell_runner=bad_shell)
```

注意：`FakeL5Server` 每次只处理一条请求后关闭连接；`L5Client` 也是每次请求新建连接，匹配。

- [ ] **Step 2: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_l5 -v`
Expected: FAIL（`No module named 'tools.mhxy.l5'`）

- [ ] **Step 3: 实现 `l5.py`**

`tools/mhxy/l5.py`:
```python
from __future__ import annotations

import json
import socket
import struct
import subprocess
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

    def raw_call(self, line: str, timeout: float | None = None) -> tuple[str, bytes]:
        try:
            with socket.create_connection((self.host, self.port), timeout=timeout or self.timeout) as s:
                s.settimeout(timeout or self.timeout)
                s.sendall((line + "\n").encode("utf-8"))
                header = _recv_exact(s, 8)
                magic = header[:4].decode("ascii", errors="replace")
                size = struct.unpack(">I", header[4:8])[0]
                return magic, _recv_exact(s, size)
        except OSError as e:
            raise L5Error(f"L5 内核连接失败 {self.host}:{self.port}: {e}") from e

    def call_json(self, line: str, timeout: float | None = None) -> dict:
        magic, payload = self.raw_call(line, timeout=timeout)
        if magic != "JSON":
            raise L5Error(f"L5 返回非 JSON 帧: {magic}")
        data = json.loads(payload.decode("utf-8"))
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
        return self.call_json(f"KEY\t{name}", timeout=5.0)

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
```

- [ ] **Step 4: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_l5 -v`
Expected: 6 tests PASS

- [ ] **Step 5: 真机分辨率预检（人工命令，不写断言）**

```bash
phone-turbo shell "wm size 720x1280; wm density 240; wm size; wm density"
phone-turbo open com.netease.my   # 游戏装好后执行，确认游戏自动横屏
phone-turbo shot --out /tmp/mhxy_landscape.jpg --max-size 0 --quality 90
sips -g pixelWidth -g pixelHeight /tmp/mhxy_landscape.jpg
phone-turbo shell "wm size reset; wm density reset"
```
Expected: 截图尺寸为 `1280 x 720`（游戏装好并横屏后）；无论结果如何都执行最后一行恢复。若 vivo 不接受 `wm size` 覆盖，记录实际“物理尺寸/Override 尺寸”，改为后续用 MaaFwApp 虚拟屏方案并在本条备注。

- [ ] **Step 6: 提交**

```bash
git add tools/mhxy/l5.py tools/mhxy/tests/test_l5.py
git commit -m "feat(mhxy): add L5 kernel TCP client and 16:9 screen-mode helpers"
```

---

### Task 4: 输入后端 `backends.py`（L5 / ESP32 HID / 自动降级）

**Files:**
- Create: `tools/mhxy/backends.py`, `tools/mhxy/tests/test_backends.py`

**Interfaces:**
- Consumes: `L5Client.tap/swipe`、ESP32 HTTP `GET /api/hid?action=tap&nx=&ny=&hold_ms=` 与 `action=swipe&nx1=&ny1=&nx2=&ny2=&dur_ms=`（固件 `main.cpp` 的 `hHid` 已实现该接口）
- Produces: `InputError`；`DaemonBackend`、`Esp32HidBackend`、`AutoFallbackBackend`，三者均实现 `set_frame_size(cols, rows) -> None`、`tap(x, y, hold_ms=40) -> None`、`swipe(x1, y1, x2, y2, duration_ms) -> None`

- [ ] **Step 1: 写失败测试**

`tools/mhxy/tests/test_backends.py`:
```python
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
```

- [ ] **Step 2: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_backends -v`
Expected: FAIL（`No module named 'tools.mhxy.backends'`）

- [ ] **Step 3: 实现 `backends.py`**

`tools/mhxy/backends.py`:
```python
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
```

- [ ] **Step 4: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_backends -v`
Expected: 5 tests PASS

- [ ] **Step 5: 提交**

```bash
git add tools/mhxy/backends.py tools/mhxy/tests/test_backends.py
git commit -m "feat(mhxy): add daemon/ESP32 HID input backends with auto fallback"
```

---

### Task 5: `PhoneDevice` 设备适配层

**Files:**
- Create: `tools/mhxy/device.py`, `tools/mhxy/tests/test_device.py`

**Interfaces:**
- Consumes: `L5Client` 的 `shot_bgr/tap/swipe/key/text`；输入后端的 `set_frame_size/tap/swipe`；`phone_turbo_bin()`
- Produces: `DeviceError`、`PhoneDevice(l5, backend, phone_bin=None, runner=None, uuid="phone-turbo-l5")`，方法 `screencap() -> np.ndarray`、`click(x, y)`、`swipe(x1, y1, x2, y2, duration_ms)`、`click_key(key: int)`、`input_text(text)`、`start_app(intent)`、`stop_app(intent)`、`inactive()`，属性 `uuid`

- [ ] **Step 1: 写失败测试**

`tools/mhxy/tests/test_device.py`:
```python
import subprocess
import unittest

import numpy as np

from tools.mhxy.device import DeviceError, PhoneDevice


class FakeL5:
    def __init__(self) -> None:
        self.calls: list[tuple] = []

    def shot_bgr(self):
        return np.arange(2 * 3 * 3, dtype=np.uint8).reshape(2, 3, 3)

    def tap(self, x, y, hold_ms=40):
        self.calls.append(("tap", x, y, hold_ms))
        return {"ok": True}

    def swipe(self, x1, y1, x2, y2, duration_ms, natural=True):
        self.calls.append(("swipe", x1, y1, x2, y2, duration_ms))
        return {"ok": True}

    def key(self, name):
        self.calls.append(("key", name))
        return {"ok": True}

    def text(self, content):
        self.calls.append(("text", content))
        return {"ok": True}


class FakeBackend:
    def __init__(self) -> None:
        self.calls: list[tuple] = []
        self.frame = None

    def set_frame_size(self, cols, rows):
        self.frame = (cols, rows)

    def tap(self, x, y, hold_ms=40):
        self.calls.append(("tap", x, y, hold_ms))

    def swipe(self, x1, y1, x2, y2, duration_ms):
        self.calls.append(("swipe", x1, y1, x2, y2, duration_ms))


class TestPhoneDevice(unittest.TestCase):
    def test_screencap_sets_frame_size_and_input_forwarded(self) -> None:
        l5, be = FakeL5(), FakeBackend()
        dev = PhoneDevice(l5, be)
        img = dev.screencap()
        self.assertEqual(img.shape, (2, 3, 3))
        self.assertEqual(be.frame, (3, 2))
        dev.click(10, 20)
        dev.swipe(1, 2, 3, 4, 5)
        self.assertEqual(be.calls, [("tap", 10, 20, 40), ("swipe", 1, 2, 3, 4, 5)])

    def test_key_and_text(self) -> None:
        l5, be = FakeL5(), FakeBackend()
        dev = PhoneDevice(l5, be)
        dev.click_key(4)
        dev.click_key(66)
        dev.input_text("abc")
        self.assertEqual(l5.calls, [("key", "back"), ("key", "enter"), ("text", "abc")])
        with self.assertRaises(DeviceError):
            dev.click_key(999)

    def test_start_stop_app_with_fallback(self) -> None:
        seen: list[list[str]] = []

        def fake_runner(args: list[str]):
            seen.append(args)
            rc = 1 if args[1] == "open" else 0
            return subprocess.CompletedProcess(args, rc, '{"ok":true}', "err")

        dev = PhoneDevice(FakeL5(), FakeBackend(), runner=fake_runner)
        dev.start_app("com.netease.my")
        dev.stop_app("com.netease.my")
        self.assertEqual(seen[0][1:3], ["open", "com.netease.my"])
        self.assertEqual(seen[1][1], "shell")
        self.assertIn("monkey -p com.netease.my", seen[1][2])
        self.assertEqual(seen[2][1:3], ["app-stop", "com.netease.my"])
        self.assertEqual(dev.uuid, "phone-turbo-l5")

    def test_start_app_failure_raises(self) -> None:
        def fail_runner(args: list[str]):
            return subprocess.CompletedProcess(args, 1, "", "no device")

        dev = PhoneDevice(FakeL5(), FakeBackend(), runner=fail_runner)
        with self.assertRaises(DeviceError):
            dev.start_app("com.netease.my")
```

- [ ] **Step 2: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_device -v`
Expected: FAIL（`No module named 'tools.mhxy.device'`）

- [ ] **Step 3: 实现 `device.py`**

`tools/mhxy/device.py`:
```python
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
        self.backend.swipe(int(x1), int(y1), int(x2), int(y2), max(20, int(duration_ms)))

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
```

- [ ] **Step 4: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_device -v`
Expected: 4 tests PASS

- [ ] **Step 5: 提交**

```bash
git add tools/mhxy/device.py tools/mhxy/tests/test_device.py
git commit -m "feat(mhxy): add PhoneDevice adapter over L5 kernel and input backends"
```

---

### Task 6: IPC Provider（MaaFramework Provider 协议 v1）

**Files:**
- Create: `tools/mhxy/provider.py`, `tools/mhxy/tests/test_provider.py`

**Interfaces:**
- Consumes: `device.uuid`、`device.screencap() -> np.ndarray`、`device.click(x, y)`、`device.swipe(x1, y1, x2, y2, duration)`、`device.click_key(key)`、`device.input_text(text)`、`device.start_app(intent)`、`device.stop_app(intent)`、`device.inactive()`（结构鸭子类型）
- Produces: `IpcProvider(device, context=None)`，属性 `endpoint: str`、`token: str`、`connection_string: str`（JSON `{"endpoint":"tcp://127.0.0.1:<port>","token":"..."}`）、方法 `serve_forever(poll_ms=100)`、`handle_request(req: dict)`、`close()`；可执行入口 `python -m tools.mhxy.provider --input daemon|esp32|auto [--omni-host H]`（首行 stdout 输出连接串）

协议要点（严格按 MaaFramework 2.5 IPC 控制器文档与 `test/python/test_ipc_controller.py`）：
- 请求 JSON：`{"_ControlRequest":1,"_req_id":N,"op":"...","args":{...}}`
- 响应 JSON：`{"_ControlResponse":1,"_resp_id":N,"ok":true,"result":{...}}`
- 握手 `connect` 校验 `args.version == 1` 且 `args.token == token`；成功回 `{"uuid": device.uuid, "features": "0"}`
- `screencap` 按顺序发 3 个独立 ZMQ 消息：`{"_ImageHeader":1,"uuid":"frame-N","rows":R,"cols":C,"type":16,"size":R*C*3}` → raw BGR8 字节（`img.tobytes()`）→ 普通响应 `result={"image":"frame-N"}`
- `features="0"` 时框架使用 `click`、`swipe`、`click_key`；其余 op 不支持时返回 `ok:false, result:{}`，不得崩溃

- [ ] **Step 1: 写失败测试**

`tools/mhxy/tests/test_provider.py`:
```python
import threading
import unittest

import numpy as np
import zmq

from tools.mhxy.provider import IpcProvider


class FakeDevice:
    def __init__(self) -> None:
        self.uuid = "fake-device"
        self.frame = np.arange(18, dtype=np.uint8).reshape(2, 3, 3)
        self.calls: list[tuple] = []

    def screencap(self):
        return self.frame

    def click(self, x, y):
        self.calls.append(("click", x, y))

    def swipe(self, x1, y1, x2, y2, duration):
        self.calls.append(("swipe", x1, y1, x2, y2, duration))

    def click_key(self, key):
        self.calls.append(("click_key", key))

    def input_text(self, text):
        self.calls.append(("input_text", text))

    def start_app(self, intent):
        self.calls.append(("start_app", intent))

    def stop_app(self, intent):
        self.calls.append(("stop_app", intent))

    def inactive(self):
        self.calls.append(("inactive",))


class TestIpcProviderProtocol(unittest.TestCase):
    def setUp(self) -> None:
        self.dev = FakeDevice()
        self.provider = IpcProvider(self.dev)
        self.ctx = zmq.Context.instance()
        self.peer = self.ctx.socket(zmq.PAIR)
        self.peer.setsockopt(zmq.LINGER, 0)
        self.peer.rcvtimeo = 3000
        self.peer.sndtimeo = 3000
        self.peer.connect(self.provider.endpoint)
        self.addCleanup(self.peer.close)
        self.addCleanup(self.provider.close)
        self.thread = threading.Thread(target=self.provider.serve_forever, daemon=True)
        self.thread.start()

    def _request(self, req_id: int, op: str, args: dict) -> dict:
        self.peer.send_json({"_ControlRequest": 1, "_req_id": req_id, "op": op, "args": args})
        return self.peer.recv_json()

    def test_handshake_and_operations(self) -> None:
        resp = self._request(1, "connect", {"version": 1, "token": self.provider.token})
        self.assertEqual(resp["_resp_id"], 1)
        self.assertTrue(resp["ok"])
        self.assertEqual(resp["result"], {"uuid": "fake-device", "features": "0"})

        resp = self._request(2, "click", {"x": 2, "y": 1})
        self.assertTrue(resp["ok"])
        self.assertEqual(self.dev.calls[-1], ("click", 2, 1))

        resp = self._request(3, "swipe", {"x1": 1, "y1": 2, "x2": 3, "y2": 4, "duration": 250})
        self.assertTrue(resp["ok"])
        self.assertEqual(self.dev.calls[-1], ("swipe", 1, 2, 3, 4, 250))

        resp = self._request(4, "start_app", {"intent": "com.netease.my"})
        self.assertTrue(resp["ok"])
        self.assertEqual(self.dev.calls[-1], ("start_app", "com.netease.my"))

        resp = self._request(5, "touch_down", {"contact": 0, "x": 1, "y": 1, "pressure": 1})
        self.assertFalse(resp["ok"])

    def test_bad_token_rejected(self) -> None:
        resp = self._request(1, "connect", {"version": 1, "token": "wrong"})
        self.assertFalse(resp["ok"])
        self.assertFalse(self.provider.connected)

    def test_screencap_three_messages(self) -> None:
        self._request(1, "connect", {"version": 1, "token": self.provider.token})
        self.peer.send_json({"_ControlRequest": 1, "_req_id": 2, "op": "screencap", "args": {}})
        header = self.peer.recv_json()
        pixels = self.peer.recv()
        resp = self.peer.recv_json()
        self.assertEqual(header["_ImageHeader"], 1)
        self.assertEqual((header["rows"], header["cols"], header["type"]), (2, 3, 16))
        self.assertEqual(header["size"], 18)
        self.assertEqual(pixels, self.dev.frame.tobytes())
        self.assertTrue(resp["ok"])
        self.assertEqual(resp["result"]["image"], header["uuid"])


class TestWithMaaFwController(unittest.TestCase):
    def test_maafw_roundtrip(self) -> None:
        from maa.controller import IpcController

        dev = FakeDevice()
        provider = IpcProvider(dev)
        thread = threading.Thread(target=provider.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(provider.close)
        ctrl = IpcController(provider.connection_string)
        self.assertTrue(ctrl.post_connection().wait().succeeded)
        ctrl.set_screenshot_use_raw_size(True)
        img = ctrl.post_screencap().get(wait=True)
        np.testing.assert_array_equal(img, dev.frame)
        self.assertTrue(ctrl.post_click(2, 1).wait().succeeded)
        self.assertEqual(dev.calls[-1], ("click", 2, 1))


if __name__ == "__main__":
    unittest.main()
```

- [ ] **Step 2: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_provider -v`
Expected: FAIL（`No module named 'tools.mhxy.provider'`）

- [ ] **Step 3: 实现 `provider.py`**

`tools/mhxy/provider.py`:
```python
from __future__ import annotations

import argparse
import json
import secrets
import sys
import threading

import numpy as np
import zmq


class IpcProvider:
    FEATURES = "0"

    def __init__(self, device, context: zmq.Context | None = None) -> None:
        self.device = device
        self.ctx = context or zmq.Context.instance()
        self.sock = self.ctx.socket(zmq.PAIR)
        self.sock.setsockopt(zmq.LINGER, 0)
        self.sock.bind("tcp://127.0.0.1:*")
        self.endpoint = self.sock.getsockopt_string(zmq.LAST_ENDPOINT)
        self.token = secrets.token_urlsafe(16)
        self.connected = False
        self._frame_seq = 0
        self._stop = threading.Event()

    @property
    def connection_string(self) -> str:
        return json.dumps({"endpoint": self.endpoint, "token": self.token})

    def close(self) -> None:
        self._stop.set()
        try:
            self.sock.close(0)
        except Exception:
            pass

    def _reply(self, req_id, ok: bool, result: dict | None = None) -> None:
        self.sock.send_json(
            {"_ControlResponse": 1, "_resp_id": req_id, "ok": bool(ok), "result": result or {}}
        )

    def handle_request(self, req: dict) -> None:
        req_id = req.get("_req_id")
        op = req.get("op", "")
        args = req.get("args") or {}
        try:
            if op == "connect":
                ok = args.get("version") == 1 and args.get("token") == self.token
                if ok:
                    self.connected = True
                    self._reply(req_id, True, {"uuid": self.device.uuid, "features": self.FEATURES})
                else:
                    self._reply(req_id, False, {})
                return
            if not self.connected:
                self._reply(req_id, False, {})
                return
            if op == "screencap":
                img = np.ascontiguousarray(self.device.screencap(), dtype=np.uint8)
                if img.ndim != 3 or img.shape[2] != 3:
                    raise ValueError(f"截图必须是 BGR 三通道: {img.shape}")
                rows, cols = int(img.shape[0]), int(img.shape[1])
                self._frame_seq += 1
                frame_uuid = f"frame-{self._frame_seq}"
                payload = img.tobytes()
                self.sock.send_json(
                    {
                        "_ImageHeader": 1,
                        "uuid": frame_uuid,
                        "rows": rows,
                        "cols": cols,
                        "type": 16,
                        "size": len(payload),
                    }
                )
                self.sock.send(payload)
                self._reply(req_id, True, {"image": frame_uuid})
            elif op == "click":
                self.device.click(int(args["x"]), int(args["y"]))
                self._reply(req_id, True, {})
            elif op == "swipe":
                self.device.swipe(
                    int(args["x1"]), int(args["y1"]), int(args["x2"]), int(args["y2"]), int(args["duration"])
                )
                self._reply(req_id, True, {})
            elif op == "click_key":
                self.device.click_key(int(args["key"]))
                self._reply(req_id, True, {})
            elif op == "input_text":
                self.device.input_text(str(args["text"]))
                self._reply(req_id, True, {})
            elif op == "start_app":
                self.device.start_app(str(args["intent"]))
                self._reply(req_id, True, {})
            elif op == "stop_app":
                self.device.stop_app(str(args["intent"]))
                self._reply(req_id, True, {})
            elif op == "inactive":
                self.device.inactive()
                self._reply(req_id, True, {})
            else:
                self._reply(req_id, False, {})
        except Exception as e:
            print(f"[provider] op={op} error: {e}", file=sys.stderr)
            try:
                self._reply(req_id, False, {})
            except Exception:
                pass

    def serve_forever(self, poll_ms: int = 100) -> None:
        poller = zmq.Poller()
        poller.register(self.sock, zmq.POLLIN)
        while not self._stop.is_set():
            try:
                events = dict(poller.poll(poll_ms))
            except zmq.ZMQError:
                break
            if self.sock in events:
                try:
                    req = self.sock.recv_json()
                except Exception as e:
                    print(f"[provider] recv error: {e}", file=sys.stderr)
                    continue
                self.handle_request(req)


def main(argv: list[str] | None = None) -> int:
    from tools.mhxy.backends import AutoFallbackBackend, DaemonBackend, Esp32HidBackend
    from tools.mhxy.config import default_omni_host
    from tools.mhxy.device import PhoneDevice
    from tools.mhxy.l5 import L5Client, ensure_phone_ready

    parser = argparse.ArgumentParser(prog="python -m tools.mhxy.provider")
    parser.add_argument("--input", choices=("daemon", "esp32", "auto"), default="daemon")
    parser.add_argument("--omni-host", default="")
    args = parser.parse_args(argv)

    ensure_phone_ready()
    l5 = L5Client()
    daemon = DaemonBackend(l5)
    esp = Esp32HidBackend(args.omni_host or default_omni_host())
    if args.input == "daemon":
        backend = daemon
    elif args.input == "esp32":
        backend = esp
    else:
        backend = AutoFallbackBackend(daemon, esp)
    provider = IpcProvider(PhoneDevice(l5, backend))
    print(provider.connection_string, flush=True)
    provider.serve_forever()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
```

- [ ] **Step 4: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_provider -v`
Expected: 4 tests PASS（含真实 `maa.controller.IpcController` 往返）

- [ ] **Step 5: 提交**

```bash
git add tools/mhxy/provider.py tools/mhxy/tests/test_provider.py
git commit -m "feat(mhxy): implement MaaFramework IPC provider v1 over ZeroMQ for L5/ESP32"
```

---

### Task 7: Runner（MaaFramework Tasker + CLI `list/run/serve`）

**Files:**
- Create: `tools/mhxy/runner.py`, `tools/mhxy/tests/test_runner.py`

**Interfaces:**
- Consumes: `config`、`tasks.resolve_task/load_tasks`、`l5`、`backends`、`device.PhoneDevice`、`provider.IpcProvider`、`maa.controller.IpcController`、`maa.resource.Resource`、`maa.tasker.Tasker`
- Produces: `SERVER_PATHS: dict[str, list[str]]`、`resource_paths(repo_dir, server) -> list[Path]`、`MhxySession(repo_dir, *, server="官方混服", input_mode="daemon", omni_host="", screen_mode=True, phone_bin=None, l5=None, backend=None, device=None, provider=None)` 方法 `open()`、`run(entry, timeout=None) -> dict`、`close()`（支持 `with`）、`main(argv) -> int`；CLI：`python -m tools.mhxy.runner list --repo ...`、`run <task> [--repo --server --input --omni-host --no-screen --timeout]`、`serve [--repo --host --port --server --input]`

- [ ] **Step 1: 写失败测试**

`tools/mhxy/tests/test_runner.py`:
```python
import json
import tempfile
import unittest
from pathlib import Path

from tools.mhxy.config import REPO_ROOT, mhxy_repo_dir
from tools.mhxy.runner import MhxySession, main, resource_paths


class FakeJob:
    def __init__(self, ok: bool = True) -> None:
        self.done = True
        self.succeeded = ok

    def wait(self):
        return self


class FakeTasker:
    def __init__(self) -> None:
        self.entries: list[str] = []
        self.stop_called = False

    def post_task(self, entry):
        self.entries.append(entry)
        return FakeJob(True)

    def post_stop(self):
        self.stop_called = True
        return FakeJob(True)


class TestRunnerHelpers(unittest.TestCase):
    def test_resource_paths(self) -> None:
        repo = Path("/tmp/mhxy")
        self.assertEqual(resource_paths(repo, "官方混服"), [repo / "resource/base"])
        self.assertEqual(
            resource_paths(repo, "官服"),
            [repo / "resource/base", repo / "resource/NeteaseServer"],
        )
        with self.assertRaises(ValueError):
            resource_paths(repo, "不存在")

    def test_session_run_with_fake_tasker(self) -> None:
        sess = MhxySession(Path("/tmp/mhxy"), screen_mode=False)
        sess.tasker = FakeTasker()
        res = sess.run("shimen_renwu")
        self.assertEqual(res, {"ok": True, "entry": "shimen_renwu", "status": "succeeded"})
        sess.close()
        self.assertTrue(sess.tasker.stop_called)

    def test_cli_list(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tasks = Path(td) / "tasks"
            tasks.mkdir()
            (tasks / "a.json").write_text(
                json.dumps({"task": [{"name": "师门任务", "entry": "shimen_renwu"}]}, ensure_ascii=False),
                encoding="utf-8",
            )
            import io
            from contextlib import redirect_stdout

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = main(["list", "--repo", td])
            self.assertEqual(rc, 0)
            payload = json.loads(buf.getvalue())
            self.assertEqual(payload["tasks"], [{"name": "师门任务", "entry": "shimen_renwu"}])


@unittest.skipUnless(
    (mhxy_repo_dir() / "resource" / "base").exists(),
    "需要 third_party/Maa_MHXY_MG",
)
class TestRealResourceBundle(unittest.TestCase):
    def test_bundles_load_in_maafw(self) -> None:
        from maa.resource import Resource

        res = Resource()
        for p in resource_paths(mhxy_repo_dir(), "官服"):
            self.assertTrue(res.post_bundle(p).wait().succeeded, str(p))
```

- [ ] **Step 2: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_runner -v`
Expected: FAIL（`No module named 'tools.mhxy.runner'`）

- [ ] **Step 3: 实现 `runner.py`**

`tools/mhxy/runner.py`:
```python
from __future__ import annotations

import argparse
import json
import sys
import threading
import time
from pathlib import Path

from tools.mhxy.config import DEFAULT_CONTROL_PORT, DEFAULT_SCREEN, mhxy_repo_dir, phone_turbo_bin
from tools.mhxy.tasks import load_tasks, resolve_task

SERVER_PATHS = {
    "官方混服": ["resource/base"],
    "官服": ["resource/base", "resource/NeteaseServer"],
    "官服-刘海屏": ["resource/base", "resource/NeteaseServer", "resource/notch"],
    "九游": ["resource/base", "resource/9game"],
}


def resource_paths(repo_dir: Path, server: str) -> list[Path]:
    if server not in SERVER_PATHS:
        raise ValueError(f"未知区服资源: {server}")
    return [Path(repo_dir) / rel for rel in SERVER_PATHS[server]]


class MhxySession:
    def __init__(
        self,
        repo_dir: Path,
        *,
        server: str = "官方混服",
        input_mode: str = "daemon",
        omni_host: str = "",
        screen_mode: bool = True,
        phone_bin: str | None = None,
        l5=None,
        backend=None,
        device=None,
        provider=None,
    ) -> None:
        self.repo_dir = Path(repo_dir)
        self.server = server
        self.input_mode = input_mode
        self.omni_host = omni_host
        self.screen_mode = screen_mode
        self.phone_bin = phone_bin or phone_turbo_bin()
        self._l5 = l5
        self._backend = backend
        self._device = device
        self._provider = provider
        self.controller = None
        self.resource = None
        self.tasker = None
        self._provider_thread: threading.Thread | None = None
        self._screen_set = False

    def open(self) -> "MhxySession":
        from tools.mhxy.backends import AutoFallbackBackend, DaemonBackend, Esp32HidBackend
        from tools.mhxy.config import default_omni_host
        from tools.mhxy.device import PhoneDevice
        from tools.mhxy.l5 import L5Client, ensure_phone_ready, set_screen_mode
        from tools.mhxy.provider import IpcProvider

        ensure_phone_ready()
        if self.screen_mode:
            w, h, d = DEFAULT_SCREEN
            set_screen_mode(w, h, d)
            self._screen_set = True
        try:
            l5 = self._l5 or L5Client()
            if self._backend is not None:
                backend = self._backend
            else:
                daemon = DaemonBackend(l5)
                esp = Esp32HidBackend(self.omni_host or default_omni_host())
                backend = {
                    "daemon": daemon,
                    "esp32": esp,
                    "auto": AutoFallbackBackend(daemon, esp),
                }[self.input_mode]
            device = self._device or PhoneDevice(l5, backend, phone_bin=self.phone_bin)
            provider = self._provider or IpcProvider(device)
            self._provider = provider
            self._provider_thread = threading.Thread(
                target=provider.serve_forever, daemon=True, name="mhxy-ipc-provider"
            )
            self._provider_thread.start()

            from maa.controller import IpcController
            from maa.resource import Resource
            from maa.tasker import Tasker

            controller = IpcController(provider.connection_string)
            if not controller.post_connection().wait().succeeded:
                raise RuntimeError("IpcController 连接 Provider 握手失败")
            controller.set_screenshot_use_raw_size(True)
            self.controller = controller

            resource = Resource()
            for p in resource_paths(self.repo_dir, self.server):
                if not resource.post_bundle(p).wait().succeeded:
                    raise RuntimeError(f"加载 Maa 资源失败: {p}")
            self.resource = resource
            tasker = Tasker()
            if not tasker.bind(resource, controller):
                raise RuntimeError("Tasker 绑定 Resource/Controller 失败")
            self.tasker = tasker
            return self
        except Exception:
            self.close()
            raise

    def run(self, entry: str, timeout: float | None = None) -> dict:
        if self.tasker is None:
            raise RuntimeError("session 尚未 open()")
        job = self.tasker.post_task(entry)
        if timeout and timeout > 0:
            deadline = time.monotonic() + timeout
            while not job.done and time.monotonic() < deadline:
                time.sleep(0.1)
            if not job.done:
                self.tasker.post_stop()
                job.wait()
                return {"ok": False, "entry": entry, "status": "timeout"}
        job.wait()
        return {"ok": bool(job.succeeded), "entry": entry, "status": "succeeded" if job.succeeded else "failed"}

    def close(self) -> None:
        try:
            if self.tasker is not None:
                try:
                    self.tasker.post_stop().wait()
                except Exception:
                    pass
        finally:
            if self._provider is not None:
                try:
                    self._provider.close()
                except Exception:
                    pass
            if self._provider_thread is not None:
                self._provider_thread.join(timeout=1.0)
            if self._screen_set:
                try:
                    from tools.mhxy.l5 import reset_screen_mode

                    reset_screen_mode()
                except Exception:
                    pass
                self._screen_set = False

    def __enter__(self) -> "MhxySession":
        return self.open()

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="python -m tools.mhxy.runner")
    sub = p.add_subparsers(dest="cmd", required=True)
    pl = sub.add_parser("list")
    pl.add_argument("--repo", default=str(mhxy_repo_dir()))
    pr = sub.add_parser("run")
    pr.add_argument("task")
    pr.add_argument("--repo", default=str(mhxy_repo_dir()))
    pr.add_argument("--server", choices=tuple(SERVER_PATHS), default="官方混服")
    pr.add_argument("--input", choices=("daemon", "esp32", "auto"), default="daemon")
    pr.add_argument("--omni-host", default="")
    pr.add_argument("--no-screen", action="store_true")
    pr.add_argument("--timeout", type=float, default=0.0)
    ps = sub.add_parser("serve")
    ps.add_argument("--repo", default=str(mhxy_repo_dir()))
    ps.add_argument("--host", default="127.0.0.1")
    ps.add_argument("--port", type=int, default=DEFAULT_CONTROL_PORT)
    ps.add_argument("--server", choices=tuple(SERVER_PATHS), default="官方混服")
    ps.add_argument("--input", choices=("daemon", "esp32", "auto"), default="daemon")
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.cmd == "list":
        tasks = load_tasks(Path(args.repo))
        print(
            json.dumps(
                {"ok": True, "tasks": [{"name": t.name, "entry": t.entry} for t in tasks]},
                ensure_ascii=False,
            )
        )
        return 0
    if args.cmd == "run":
        try:
            entry = resolve_task(Path(args.repo), args.task)
        except ValueError as e:
            print(json.dumps({"ok": False, "error": str(e)}, ensure_ascii=False), file=sys.stderr)
            return 2
        with MhxySession(
            Path(args.repo),
            server=args.server,
            input_mode=args.input,
            omni_host=args.omni_host,
            screen_mode=not args.no_screen,
        ) as sess:
            res = sess.run(entry, timeout=args.timeout or None)
        print(json.dumps(res, ensure_ascii=False))
        return 0 if res.get("ok") else 1
    if args.cmd == "serve":
        from tools.mhxy.control import serve_control

        serve_control(
            Path(args.repo), host=args.host, port=args.port, server=args.server, input_mode=args.input
        )
        return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
```

- [ ] **Step 4: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_runner -v`
Expected: 4 tests PASS（含真实 `resource/base + resource/NeteaseServer` 加载）

- [ ] **Step 5: 干跑检查（无需游戏真实操作）**

```bash
tools/mhxy/.venv/bin/python -m tools.mhxy.runner list
phone-turbo shell "wm size 720x1280; wm density 240"
tools/mhxy/.venv/bin/python -m tools.mhxy.runner run start --timeout 60
phone-turbo shell "wm size reset; wm density reset"
```
Expected: `list` 输出任务 JSON（至少含 `师门任务→shimen_renwu`）；`run start` 会把游戏拉起后正常初始化 Tasker（若手机尚未安装 `com.netease.my`，这一步只验证 Provider/资源加载成功并报启动失败，不视为验收通过）。

- [ ] **Step 6: 提交**

```bash
git add tools/mhxy/runner.py tools/mhxy/tests/test_runner.py
git commit -m "feat(mhxy): add MaaFramework session runner and CLI for task execution"
```

---

### Task 8: HTTP 控制服务 `control.py`

**Files:**
- Create: `tools/mhxy/control.py`, `tools/mhxy/tests/test_control.py`

**Interfaces:**
- Consumes: `config.REPO_ROOT`、`tasks.load_tasks/resolve_task`、`subprocess`、`ThreadingHTTPServer`
- Produces: `ControlService(repo_dir, *, host="127.0.0.1", port=19850, server="官方混服", input_mode="daemon", cmd_builder=None, popen=subprocess.Popen)`，方法 `tasks() -> list[dict]`、`status() -> dict`、`start(task_query) -> (status_code, dict)`、`stop() -> (status_code, dict)`、`start_http() -> ThreadingHTTPServer`、`shutdown()`；函数 `serve_control(repo_dir, *, host="127.0.0.1", port=19850, server="官方混服", input_mode="daemon")`；HTTP 路由 `GET /health`、`GET /tasks`、`GET /status`、`GET /start?task=<名或entry>`、`GET /stop`

- [ ] **Step 1: 写失败测试**

`tools/mhxy/tests/test_control.py`:
```python
import json
import sys
import tempfile
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from tools.mhxy.control import ControlService


class TestControlService(unittest.TestCase):
    def setUp(self) -> None:
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        self.repo = Path(self._td.name)
        tasks = self.repo / "tasks"
        tasks.mkdir()
        (tasks / "shimen.json").write_text(
            json.dumps({"task": [{"name": "师门任务", "entry": "shimen_renwu"}]}, ensure_ascii=False),
            encoding="utf-8",
        )
        self.svc = ControlService(
            self.repo,
            port=0,
            cmd_builder=lambda entry: [
                sys.executable, "-u", "-c",
                "import sys,time; print('run', sys.argv[1], flush=True); time.sleep(10)", entry,
            ],
        )
        self.svc.start_http()
        self.addCleanup(self.svc.shutdown)
        self.base = f"http://127.0.0.1:{self.svc.port}"

    def _get(self, path: str) -> tuple[int, dict]:
        try:
            with urllib.request.urlopen(self.base + path, timeout=3) as r:
                return r.status, json.loads(r.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read().decode("utf-8"))

    def _wait_state(self, target: str, timeout: float = 5.0) -> dict:
        deadline = time.time() + timeout
        st = {}
        while time.time() < deadline:
            _, st = self._get("/status")
            if st.get("state") == target:
                return st
            time.sleep(0.05)
        self.fail(f"state != {target}: {st}")

    def test_health_and_tasks(self) -> None:
        code, data = self._get("/health")
        self.assertEqual((code, data["ok"]), (200, True))
        code, data = self._get("/tasks")
        self.assertEqual(code, 200)
        self.assertEqual(data["tasks"], [{"name": "师门任务", "entry": "shimen_renwu"}])

    def test_start_status_stop_lifecycle(self) -> None:
        code, data = self._get("/start?task=" + urllib.parse.quote("师门"))
        self.assertEqual(code, 200)
        self.assertEqual(data["task"], "shimen_renwu")
        self._wait_state("running")
        code, data = self._get("/start?task=shimen_renwu")
        self.assertEqual(code, 409)
        self.assertFalse(data["ok"])
        code, data = self._get("/stop")
        self.assertEqual(code, 200)
        self.assertTrue(data["stopped"])
        st = self._wait_state("idle")
        self.assertIsNotNone(st["returncode"])

    def test_unknown_task_returns_400(self) -> None:
        code, data = self._get("/start?task=" + urllib.parse.quote("不存在"))
        self.assertEqual(code, 400)
        self.assertFalse(data["ok"])


if __name__ == "__main__":
    unittest.main()
```

- [ ] **Step 2: 运行测试确认失败**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_control -v`
Expected: FAIL（`No module named 'tools.mhxy.control'`）

- [ ] **Step 3: 实现 `control.py`**

`tools/mhxy/control.py`:
```python
from __future__ import annotations

import json
import subprocess
import sys
import threading
import time
import urllib.parse
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from tools.mhxy.config import REPO_ROOT
from tools.mhxy.tasks import load_tasks, resolve_task


class ControlService:
    def __init__(
        self,
        repo_dir: Path,
        *,
        host: str = "127.0.0.1",
        port: int = 19850,
        server: str = "官方混服",
        input_mode: str = "daemon",
        cmd_builder=None,
        popen=subprocess.Popen,
    ) -> None:
        self.repo_dir = Path(repo_dir)
        self.host = host
        self.port = port
        self.server_name = server
        self.input_mode = input_mode
        self._popen = popen
        self._cmd_builder = cmd_builder or self._default_cmd
        self._lock = threading.Lock()
        self._proc: subprocess.Popen | None = None
        self._state = "idle"
        self._task = ""
        self._started_at = 0.0
        self._finished_at = 0.0
        self._returncode: int | None = None
        self._stopping = False
        self._log: deque[str] = deque(maxlen=40)
        self._httpd: ThreadingHTTPServer | None = None
        self._thread: threading.Thread | None = None

    def _default_cmd(self, entry: str) -> list[str]:
        return [
            sys.executable, "-u", "-m", "tools.mhxy.runner", "run", entry,
            "--repo", str(self.repo_dir),
            "--server", self.server_name,
            "--input", self.input_mode,
        ]

    def tasks(self) -> list[dict]:
        return [{"name": t.name, "entry": t.entry} for t in load_tasks(self.repo_dir)]

    def status(self) -> dict:
        with self._lock:
            elapsed_ms = 0
            if self._started_at:
                end = self._finished_at if self._finished_at else time.time()
                elapsed_ms = int((end - self._started_at) * 1000)
            return {
                "ok": True,
                "state": self._state,
                "task": self._task,
                "elapsed_ms": elapsed_ms,
                "returncode": self._returncode,
                "log_tail": list(self._log),
            }

    def start(self, task_query: str) -> tuple[int, dict]:
        try:
            entry = resolve_task(self.repo_dir, task_query)
        except ValueError as e:
            return 400, {"ok": False, "error": str(e)}
        with self._lock:
            if self._proc is not None and self._proc.poll() is None:
                return 409, {
                    "ok": False,
                    "error": f"任务正在运行: {self._task}",
                    "state": self._state,
                    "task": self._task,
                }
            self._state = "running"
            self._task = entry
            self._started_at = time.time()
            self._finished_at = 0.0
            self._returncode = None
            self._stopping = False
            self._log.clear()
            try:
                proc = self._popen(
                    self._cmd_builder(entry),
                    cwd=str(REPO_ROOT),
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    bufsize=1,
                )
            except Exception as e:
                self._state = "error"
                self._log.append(f"spawn failed: {e}")
                return 500, {"ok": False, "error": str(e)}
            self._proc = proc
        threading.Thread(target=self._watch, args=(proc,), daemon=True, name="mhxy-job-watch").start()
        return 200, {"ok": True, "state": "running", "task": entry}

    def _watch(self, proc: subprocess.Popen) -> None:
        try:
            if proc.stdout is not None:
                for line in proc.stdout:
                    with self._lock:
                        self._log.append(line.rstrip("\n"))
            rc = proc.wait()
        except Exception as e:
            rc = -1
            with self._lock:
                self._log.append(f"watch error: {e}")
        with self._lock:
            self._returncode = rc
            self._finished_at = time.time()
            self._state = "idle" if (rc == 0 or self._stopping) else "error"

    def stop(self) -> tuple[int, dict]:
        with self._lock:
            proc = self._proc
            if proc is None or proc.poll() is not None:
                return 200, {"ok": True, "state": self._state, "stopped": False}
            task = self._task
            self._stopping = True
        proc.terminate()
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
        with self._lock:
            self._state = "idle"
            self._finished_at = time.time()
            self._returncode = proc.returncode
        return 200, {"ok": True, "state": "idle", "stopped": True, "task": task}

    def _make_handler(self):
        service = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, fmt, *args):
                return

            def _send(self, code: int, obj: dict) -> None:
                data = json.dumps(obj, ensure_ascii=False).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_GET(self):
                parsed = urllib.parse.urlparse(self.path)
                q = urllib.parse.parse_qs(parsed.query)
                if parsed.path == "/health":
                    self._send(200, {"ok": True})
                elif parsed.path == "/tasks":
                    self._send(200, {"ok": True, "tasks": service.tasks()})
                elif parsed.path == "/status":
                    self._send(200, service.status())
                elif parsed.path == "/start":
                    code, obj = service.start((q.get("task") or [""])[0])
                    self._send(code, obj)
                elif parsed.path == "/stop":
                    code, obj = service.stop()
                    self._send(code, obj)
                else:
                    self._send(404, {"ok": False, "error": "not found"})

        return Handler

    def start_http(self) -> ThreadingHTTPServer:
        httpd = ThreadingHTTPServer((self.host, self.port), self._make_handler())
        self._httpd = httpd
        self.port = httpd.server_address[1]
        self._thread = threading.Thread(target=httpd.serve_forever, daemon=True, name="mhxy-control-http")
        self._thread.start()
        return httpd

    def shutdown(self) -> None:
        self.stop()
        if self._httpd is not None:
            self._httpd.shutdown()
            self._httpd.server_close()
            self._httpd = None


def serve_control(
    repo_dir: Path,
    *,
    host: str = "127.0.0.1",
    port: int = 19850,
    server: str = "官方混服",
    input_mode: str = "daemon",
) -> None:
    svc = ControlService(repo_dir, host=host, port=port, server=server, input_mode=input_mode)
    svc.start_http()
    print(json.dumps({"ok": True, "url": f"http://{host}:{svc.port}"}, ensure_ascii=False), flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
    finally:
        svc.shutdown()
```

- [ ] **Step 4: 运行测试确认通过**

Run: `tools/mhxy/.venv/bin/python -m unittest tools.mhxy.tests.test_control -v`
Expected: 3 tests PASS

- [ ] **Step 5: 提交**

```bash
git add tools/mhxy/control.py tools/mhxy/tests/test_control.py
git commit -m "feat(mhxy): add HTTP control service for task start/stop/status"
```

---

### Task 9: voice-daemon 语音路由接入

**Files:**
- Modify: `voice-daemon/skills.py`（imports、`VOICE_APPS`、`VoiceSkillRouter.__init__`、路由 `route`）
- Modify: `voice-daemon/test_skills.py`

**Interfaces:**
- Consumes: 控制服务 `GET /start?task=<entry|中文名>`、`/stop`、`/status`（来自 Task 8）
- Produces: `VoiceSkillRouter(..., mhxy_url: str = "")`，属性 `self.mhxy_url`；意图 `mhxy_start`、`mhxy_stop`、`mhxy_status`、`mhxy_running`；新增语音打开应用别名「梦幻西游」

- [ ] **Step 1: 写失败测试（先改测试文件）**

在 `voice-daemon/test_skills.py` 的 `TestVoiceSkills` 类中追加：
```python
    def test_mhxy_control_intents(self) -> None:
        import json as _json
        import threading
        from http.server import BaseHTTPRequestHandler, HTTPServer

        seen: list[str] = []

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                seen.append(self.path)
                if self.path.startswith("/status"):
                    body = {"ok": True, "state": "running", "task": "shimen_renwu", "elapsed_ms": 5000}
                else:
                    body = {"ok": True, "state": "running"}
                data = _json.dumps(body).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        srv = HTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        router = VoiceSkillRouter(
            omni_host="192.168.31.204",
            dry_run=True,
            runner=lambda cmd: (0, '{"ok":true}', ""),
            llm_client=FakeLLM(),
            mhxy_url=f"http://127.0.0.1:{srv.server_address[1]}",
        )
        r = router.route("开始师门任务")
        self.assertEqual(r.intent, "mhxy_start")
        self.assertIn("师门", r.speech)
        r = router.route("任务进度")
        self.assertEqual(r.intent, "mhxy_status")
        self.assertIn("运行", r.speech)
        r = router.route("停止任务")
        self.assertEqual(r.intent, "mhxy_stop")
        r = router.route("打开梦幻西游")
        self.assertEqual(r.intent, "phone_open")
        self.assertTrue(any(p.startswith("/start?task=shimen_renwu") for p in seen))
        self.assertIn("/status", seen)
        self.assertIn("/stop", seen)
```

- [ ] **Step 2: 运行测试确认失败**

Run: `python3 voice-daemon/test_skills.py`
Expected: FAIL（`TypeError: VoiceSkillRouter.__init__() got an unexpected keyword argument 'mhxy_url'`）

- [ ] **Step 3: 修改 `voice-daemon/skills.py`**

3.1 顶部 imports 增加（`urllib.parse` 已有，补 error 与 request）：
```python
import urllib.error
import urllib.request
```

3.2 `VOICE_APPS` 列表中（例如「微博」附近）加入：
```python
    ("梦幻西游", "梦幻西游"),
```

3.3 `VoiceSkillRouter.__init__` 签名增加参数并在末尾保存 URL：
```python
        llm_client: OpenAICompatChatClient | None = None,
        enable_llm: bool = True,
        mhxy_url: str = "",
    ) -> None:
```
在 `self._omni_http_conn: http.client.HTTPConnection | None = None` 之后加入：
```python
        self.mhxy_url = (mhxy_url or os.environ.get("MHXY_CONTROL_URL", "http://127.0.0.1:19850")).rstrip("/")
```

3.4 在 `VoiceSkillRouter` 的 `_omni` 方法后加入 HTTP 助手（HTTPError 返回真实状态码与响应体，供 409 判断）：
```python
    def _mhxy_http(self, path: str, timeout: float = 2.0) -> tuple[int, str, str]:
        try:
            req = urllib.request.Request(self.mhxy_url + path, method="GET")
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return 0, resp.read().decode("utf-8", errors="replace"), ""
        except urllib.error.HTTPError as e:
            body = e.read().decode("utf-8", errors="replace")
            return e.code, body, ""
        except Exception as e:
            return 1, "", str(e)
```

3.5 在 `route()` 中 `# 4. 手机快捷导航` 之前插入（即紧跟刷抖音分支之后）：
```python
        # 3.5 梦幻西游手游自动化（方案 B：电脑端 MaaFramework + L5/ESP32）
        if any(k in low for k in ("停止任务", "停止自动任务", "停止挂机", "停止脚本", "结束任务", "别挂了")):
            rc, body, err = self._mhxy_http("/stop")
            if rc == 0:
                return SkillResult(True, "mhxy_stop", "好的，已停止梦幻西游自动任务。", "已停止任务", "梦幻自动化已停止", emotion="relaxed")
            return SkillResult(True, "mhxy_stop", f"停止任务失败：{err[:18]}", "停止失败", "控制服务未响应", emotion="sad")

        mhxy_task = None
        if any(k in low for k in ("师门", "抓鬼", "捉鬼", "宝图", "帮派签到")) and any(
            k in low for k in ("开始", "自动", "帮我", "运行", "脚本", "挂机")
        ):
            if "师门" in low:
                mhxy_task = ("shimen_renwu", "师门任务")
            elif "宝图" in low:
                mhxy_task = ("baotu_renwu", "宝图任务")
            elif "帮派签到" in low:
                mhxy_task = ("bangpai_qiandao", "帮派签到")
            else:
                mhxy_task = ("zhuogui_hundui", "捉鬼任务")
        if mhxy_task is not None:
            entry, label = mhxy_task
            rc, body, err = self._mhxy_http(f"/start?task={entry}")
            if rc == 0:
                return SkillResult(True, "mhxy_start", f"好的，已开始自动{label}。", f"自动{label}", "梦幻西游自动化运行中", emotion="laughing")
            if rc == 409 or "运行" in body:
                return SkillResult(True, "mhxy_running", "梦幻西游自动化任务已经在运行中了。", "任务运行中", body[:24], emotion="cool")
            return SkillResult(True, "mhxy_start", f"启动{label}失败，请确认电脑控制服务已启动。", "启动失败", (err or body)[:20], emotion="sad")
        if any(k in low for k in ("任务进度", "梦幻进度", "挂机进度", "自动任务状态")):
            rc, body, err = self._mhxy_http("/status")
            if rc == 0:
                try:
                    st = json.loads(body)
                    if st.get("state") == "running":
                        speech = f"当前正在运行{st.get('task', '自动化任务')}，已运行{int(st.get('elapsed_ms', 0)) // 1000}秒。"
                        return SkillResult(True, "mhxy_status", speech, "任务运行中", str(st.get("task", ""))[:24], emotion="cool")
                    return SkillResult(True, "mhxy_status", "当前没有正在运行的梦幻西游自动化任务。", "任务空闲", "无运行中任务", emotion="relaxed")
                except Exception:
                    pass
            return SkillResult(True, "mhxy_status", "无法读取自动化任务状态。", "状态未知", "控制服务未响应", emotion="confused")
```

- [ ] **Step 4: 运行测试确认通过**

Run: `python3 voice-daemon/test_skills.py`
Expected: 14 tests PASS（原 13 + 新 `test_mhxy_control_intents`）

- [ ] **Step 5: 提交**

```bash
git add voice-daemon/skills.py voice-daemon/test_skills.py
git commit -m "feat(voice): route MHXY automation start/stop/status commands to control service"
```

---

### Task 10: ESP32 小胖独立语音控制自动化

**Files:**
- Modify: `esp32-omni-idf/main/standalone_ai.h`（`LocalSkillCallbacks` 增加 `mhxyRequest`；`tryLocalSkill` 增加梦幻意图）
- Modify: `esp32-omni-idf/main/main.cpp`（`mhxyHttpGet`、`cb.mhxyRequest`、`/api/mhxy` 配置路由）
- Test: 编译 + 真机/API 验证步骤（无 C++ 单测框架）

**Interfaces:**
- Consumes: 控制服务 HTTP `GET /start?task=<entry>`、`/stop`、`/status`（Task 8）；ESP32 现有 `gWifi.connected`、`touchActivity()`、`getQueryParam()`、`sendJson()`、`gNvs.putString/getString`、`WifiPortalManager::escJson()`、`esp_http_client`
- Produces: `LocalSkillCallbacks::mhxyRequest(const std::string& path, std::string& response) -> bool`；HTTP `GET /api/mhxy?base=http://<MacIP>:19850`（持久化到 NVS 键 `mhxy_base` 并回显 `{"ok":true,"base":"..."}`）

- [ ] **Step 1: 修改 `standalone_ai.h` 回调结构**

在 `struct LocalSkillCallbacks` 末尾（`toggleAutoDouyin` 之后）加入：
```cpp
  std::function<bool(const std::string& path, std::string& response)> mhxyRequest;
```

- [ ] **Step 2: 在 `tryLocalSkill` 中增加梦幻西游意图**

在蓝牙 BLE HID 分支块结束之后、`返回桌面` 分支之前插入：
```cpp
    // 8.5 梦幻西游手游自动化（电脑端 MaaFramework 控制服务）
    if (hasAny(text, {"停止自动任务", "停止梦幻任务", "停止挂机", "停止师门", "停止抓鬼", "停止任务"})) {
      std::string resp;
      bool ok = cb.mhxyRequest && cb.mhxyRequest("/stop", resp);
      emo = ok ? "relaxed" : "confused";
      title = ok ? "已停止梦幻任务" : "控制服务未连接";
      reply = ok ? "好的，已停止梦幻西游自动任务。" : "未连上电脑自动化服务，请确认电脑端控制服务已启动。";
      return true;
    }
    {
      const char* taskPath = nullptr;
      const char* taskLabel = nullptr;
      if (text.find("师门") != std::string::npos) { taskPath = "/start?task=shimen_renwu"; taskLabel = "师门任务"; }
      else if (text.find("抓鬼") != std::string::npos || text.find("捉鬼") != std::string::npos) { taskPath = "/start?task=zhuogui_hundui"; taskLabel = "捉鬼任务"; }
      else if (text.find("宝图") != std::string::npos) { taskPath = "/start?task=baotu_renwu"; taskLabel = "宝图任务"; }
      else if (text.find("帮派签到") != std::string::npos) { taskPath = "/start?task=bangpai_qiandao"; taskLabel = "帮派签到"; }
      if (taskPath && hasAny(text, {"开始", "自动", "脚本", "挂机", "运行"})) {
        std::string resp;
        bool ok = cb.mhxyRequest && cb.mhxyRequest(taskPath, resp);
        emo = ok ? "laughing" : "confused";
        title = ok ? "梦幻自动任务" : "控制服务未连接";
        reply = ok ? (std::string("好的，已开始自动") + taskLabel + "。") : "未连上电脑自动化服务，请确认电脑端控制服务已启动。";
        return true;
      }
    }
    if (hasAny(text, {"任务进度", "梦幻进度", "挂机进度"})) {
      std::string resp;
      bool ok = cb.mhxyRequest && cb.mhxyRequest("/status", resp);
      emo = ok ? "cool" : "confused";
      title = ok ? "任务状态" : "控制服务未连接";
      reply = ok ? (resp.find("\"running\"") != std::string::npos ? "梦幻西游自动任务正在运行中。" : "当前没有正在运行的自动任务。") : "未连上电脑自动化服务。";
      return true;
    }
```

- [ ] **Step 3: 修改 `main.cpp`：HTTP 助手、回调与配置路由**

在 `makeSkillCallbacks()` 之前加入：
```cpp
static bool mhxyHttpGet(const std::string& path, std::string& out) {
  if (!gWifi.connected) return false;
  std::string base = gNvs.getString("mhxy_base", "");
  if (base.empty()) return false;
  while (!base.empty() && base.back() == '/') base.pop_back();
  std::string url = base + path;
  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.timeout_ms = 4000;
  cfg.method = HTTP_METHOD_GET;
  esp_http_client_handle_t cli = esp_http_client_init(&cfg);
  if (!cli) return false;
  bool ok = false;
  if (esp_http_client_open(cli, 0) == ESP_OK) {
    esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    char buf[768];
    int total = 0;
    while (total < (int)sizeof(buf) - 1) {
      int r = esp_http_client_read(cli, buf + total, (int)sizeof(buf) - 1 - total);
      if (r <= 0) break;
      total += r;
    }
    buf[total] = 0;
    out.assign(buf, total);
    ok = (status >= 200 && status < 300);
  }
  esp_http_client_close(cli);
  esp_http_client_cleanup(cli);
  return ok;
}
```

在 `makeSkillCallbacks()` 内 `cb.toggleAutoDouyin = ...;` 之后、`return cb;` 之前加入：
```cpp
  cb.mhxyRequest = [](const std::string& path, std::string& response) -> bool {
    return mhxyHttpGet(path, response);
  };
```

在 `hHid` 函数之后新增处理函数：
```cpp
static esp_err_t hMhxy(httpd_req_t* req) {
  touchActivity();
  std::string base = getQueryParam(req, "base", "");
  if (!base.empty()) {
    while (!base.empty() && base.back() == '/') base.pop_back();
    gNvs.putString("mhxy_base", base);
  }
  std::string cur = gNvs.getString("mhxy_base", "");
  return sendJson(req, 200, "{\"ok\":true,\"base\":\"" + WifiPortalManager::escJson(cur) + "\"}");
}
```

在 `startHttpServer()` 中 `reg("/api/hid", HTTP_GET, hHid);` 之后加入：
```cpp
  reg("/api/mhxy", HTTP_GET, hMhxy);
```
确认 `main.cpp` 已通过 `#include "standalone_ai.h"` 间接包含 `esp_http_client.h`（`standalone_ai.h:24` 已 include）。

- [ ] **Step 4: 编译验证**

```bash
cd esp32-omni-idf && ./build.sh
```
Expected: `idf.py build` 成功（无未定义符号/编译错误）。

- [ ] **Step 5: 真机配置与冒烟（需要 Mac 控制服务已启动）**

```bash
# 终端 A：启动控制服务（局域网监听）
tools/mhxy/.venv/bin/python -m tools.mhxy.runner serve --host 0.0.0.0 --port 19850
# 终端 B：烧录/OTA 新固件并配置 Mac 地址
esp32-omni-idf/build.sh ota "$(cat ~/.cache/phone-turbo/omni_host.txt)"
MAC_IP="$(ipconfig getifaddr en0)"
curl -s "http://$(cat ~/.cache/phone-turbo/omni_host.txt)/api/mhxy?base=http://${MAC_IP}:19850"
curl -s --get --data-urlencode "action=chat" --data-urlencode "text=任务进度" "http://$(cat ~/.cache/phone-turbo/omni_host.txt)/api/ai"
```
Expected: `/api/mhxy` 返回 `{"ok":true,"base":"http://<MAC_IP>:19850"}`；`/api/ai` 返回 `handled:true` 且回复为“当前没有正在运行的自动任务。”或“正在运行…”。（`/api/ai?action=chat` 会触发片上本地技能；若设备暂未 OTA，仅完成后在 Task 11 最终验收中复测。）

- [ ] **Step 6: 提交**

```bash
git add esp32-omni-idf/main/standalone_ai.h esp32-omni-idf/main/main.cpp
git commit -m "feat(xiaopang): add standalone voice control for MHXY automation service"
```

---

### Task 11: Makefile、README 与最终验收

**Files:**
- Modify: `Makefile`、`README.md`
- Test: 全量单测 + 真机验收清单

**Interfaces:**
- Consumes: 全部 Task 1-10
- Produces: `make mhxy-setup`、`make mhxy-test`、`make mhxy-run TASK=shimen_renwu ARGS=""`、`make mhxy-serve`；README「梦幻西游手游自动化（方案 B）」章节

- [ ] **Step 1: 修改 `Makefile`**

在 `.PHONY` 行加入 `mhxy-setup mhxy-test mhxy-run mhxy-serve`，并在文件末尾追加：
```make
MHXY_PY := $(ROOT_DIR)/tools/mhxy/.venv/bin/python

mhxy-setup:
	@~/.local/bin/uv venv --python 3.13 "$(ROOT_DIR)/tools/mhxy/.venv" 2>/dev/null || true
	@~/.local/bin/uv pip install --python "$(MHXY_PY)" -r "$(ROOT_DIR)/tools/mhxy/requirements.txt"
	@test -d "$(ROOT_DIR)/third_party/Maa_MHXY_MG/.git" || git clone --depth 1 https://github.com/gitlihang/Maa_MHXY_MG.git "$(ROOT_DIR)/third_party/Maa_MHXY_MG"
	@echo "[OK] mhxy 环境就绪（MaaFw + Maa_MHXY_MG）"

mhxy-test:
	@$(MHXY_PY) -m unittest discover -s tools/mhxy/tests -t . -v

mhxy-run:
	@$(MHXY_PY) -m tools.mhxy.runner run "$(TASK)" $(ARGS)

mhxy-serve:
	@$(MHXY_PY) -m tools.mhxy.runner serve --host 127.0.0.1 --port 19850
```

- [ ] **Step 2: 修改 `README.md`**

在「4. 常用命令速查」之后新增章节：
```markdown
## 4.1 梦幻西游手游自动化（方案 B：MaaFramework + L5 内核 + ESP32）

- 架构：Mac 上 `MaaFramework` 加载 `Maa_MHXY_MG` 的图像识别任务流水线；自研 `IpcProvider`（ZeroMQ PAIR）把截屏/点击/启停桥接到手机 L5 内核（`SHOT\t0\t95` 1280×720、`TAP/SWIPE/KEY/TEXT`），可选 `--input esp32|auto` 走 ESP32 `/api/hid` 物理触控，`--input daemon`（默认）走 L5 高速注入。
- 准备：梦幻西游手游官服（`com.netease.my`）已安装并登录；资源仓库 `third_party/Maa_MHXY_MG` 已克隆（`make mhxy-setup`）。自动化期间 `wm size 720x1280; wm density 240` 切成 16:9，退出自动恢复。
- 常用命令：
  - `make mhxy-setup` / `make mhxy-test`
  - `make mhxy-run TASK=shimen_renwu`（任务名或中文名均可，`list` 查看全部）
  - `make mhxy-serve` 后在手机端或 voice-daemon 调用 `http://<MacIP>:19850/start?task=shimen_renwu`、`/stop`、`/status`、`/tasks`
  - voice-daemon：说“开始师门任务 / 开始抓鬼 / 任务进度 / 停止任务”；ESP32 小胖：`curl "http://<ESP32>:80/api/mhxy?base=http://<MacIP>:19850"` 后用同一语音指令触发。
- 风险：自动化可能违反游戏用户协议，存在封号风险；仅用于自己的账号学习测试，禁止多开工作室/交易牟利；不要触碰锁屏、支付与安全保护。
```

- [ ] **Step 3: 跑全量测试**

```bash
make test
make test-voice
make mhxy-test
python3 -m py_compile tools/mhxy/*.py voice-daemon/skills.py
cd esp32-omni-idf && ./build.sh
```
Expected: Go tests PASS、voice-daemon 14 tests PASS、mhxy 全部单元+集成测试 PASS（`MaaFw` IpcController 往返、Resource bundle 加载）、`esp32-omni-idf` 编译成功。

- [ ] **Step 4: 真机端到端验收（用户已安装并登录游戏后）**

```bash
phone-turbo status
make mhxy-serve &                       # 或前台另开终端
curl -s "http://127.0.0.1:19850/tasks" | head
curl -s "http://127.0.0.1:19850/start?task=帮派签到"
# 观察：手机自动横屏 1280x720、游戏被拉起并执行签到；期间可截屏复核：
phone-turbo shot --out /tmp/mhxy_live.jpg --max-size 0 --quality 90
sips -g pixelWidth -g pixelHeight /tmp/mhxy_live.jpg   # 预期 1280 x 720
curl -s "http://127.0.0.1:19850/status"
curl -s "http://127.0.0.1:19850/stop"
phone-turbo shell "wm size; wm density"                # 预期已恢复 Physical/无 Override
# 备选物理输入链路（BLE HID 已连接时）：
tools/mhxy/.venv/bin/python -m tools.mhxy.runner run 帮派签到 --input esp32 --timeout 120
```
Expected（验收标准）：
1. `/start` 后 `status` 为 `running`，任务子进程日志尾部无资源加载/Provider 报错；
2. 执行期间截图 1280×720（16:9），结束后 `wm size`/`wm density` 已恢复原生 1216×2640；
3. `/stop` 后状态回到 `idle`，手机无残留被按住的触点（屏幕可正常点击）；
4. `--input esp32` 时 ESP32 `/api/hid` 返回 `ok:true` 且游戏内点击生效；
5. voice-daemon 语音与 ESP32 小胖“开始师门任务 / 任务进度 / 停止任务”均能驱动控制服务并回答正确。

- [ ] **Step 5: 提交**

```bash
git add Makefile README.md
git commit -m "docs(mhxy): add route-B Makefile targets, README guide and acceptance checklist"
```

---

## 3. 任务依赖与里程碑

1. **M1 基础设施（Task 1–2）**：venv 依赖可导入、`third_party/Maa_MHXY_MG` 就绪、中文任务名可解析。
2. **M2 手机桥接 + 协议（Task 3–6）**：L5 客户端可截 1280×720 图、两种输入后端可点、`IpcController` 能成功握手/截屏/点击。
3. **M3 MaaFramework 跑通（Task 7）**：`MhxySession.open()` 能加载 `resource/base` + `NeteaseServer` 并绑定 Tasker；`run start` 可拉起游戏（游戏安装后）。
4. **M4 远程控制与语音（Task 8–10）**：HTTP 控制服务可启停任务；voice-daemon 与小胖语音可触发。
5. **M5 验收（Task 11）**：全量测试 + 真机任务验收 + 文档提交。

## 4. 自检与风险备案

- **协议细节**：`features="0"` 时 MaaFramework 只用 `click/swipe/click_key`；未实现的 `touch_down/touch_move/touch_up/key_down/key_up/relative_move/scroll` 统一回 `ok:false` 不会中断 Tasker（Provider 循环捕获异常）。
- **分辨率风险**：vivo 对 `wm size` 若在 Task 3 Step 5 实测不生效或游戏横屏后截图不是 1280×720，则把 `MhxySession` 的截屏/坐标改为消费 MaaFwApp 虚拟屏或对截图做 16:9 缩放并同步反变换点击坐标，再重跑 Task 11 验收；在问题解决前不得宣称 16:9 验收通过。
- **性能**：L5 `SHOT` JPEG 质量 95 单帧约 120–250ms（4–8fps），对回合制/日常任务足够；若后续需要更快，可在 `PhoneTurboServer.cpp/java` 增加 PNG/RAW 截图指令并让 `L5Client.shot_bgr` 走无损通道（不影响 Provider 协议）。
- **游戏版本变化**：任务流水线来自 Maa_MHXY_MG，失效时更新 `third_party/Maa_MHXY_MG`（git pull / 换 release tag）并重跑验收，不改本项目协议层。
- **账号与合规**：自动化可能违反游戏用户协议，存在封号风险；仅在自己账号低频学习测试，不用于多开牟利/交易；不触碰锁屏/支付/安全保护。
