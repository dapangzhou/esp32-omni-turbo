#!/usr/bin/env python3
"""
phone_turbo.py — L4 混合涡轮手机操控引擎（ADB 极速层 + ESP32-S3 蓝牙触控笔物理层）

核心设计：
1. 读取层优先走 ADB uiautomator 纯文本控件树（~0.4s，零传图）或 60KB 压缩 JPEG 截屏；
2. 启动 App 走 ADB am/monkey（~0.1s 直达任意应用，免翻桌面）；
3. 操作层支持双引擎自由切换：
   - --esp32（默认物理防风控）：通过 ESP32-S3 蓝牙绝对坐标触控笔执行点击/滑动；
   - --adb（极致速度 ~50ms）：通过 ADB input 直接注入点击/滑动/按键；
4. 批处理宏（macro）一次调用连发多步动作，彻底消除多轮大模型往返等待。
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import re
import shlex
import socket
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any

# 常用中文/英文 App 名称到 Android 包名映射（支持子串兜底匹配手机已装包）
APP_ALIASES: dict[str, list[str]] = {
    "微信": ["com.tencent.mm"],
    "wechat": ["com.tencent.mm"],
    "wx": ["com.tencent.mm"],
    "qq邮箱": ["com.tencent.androidqqmail"],
    "qqmail": ["com.tencent.androidqqmail"],
    "邮箱": ["com.tencent.androidqqmail"],
    "企业微信": ["com.tencent.wework"],
    "天气": ["com.vivo.weather", "com.miui.weather2", "com.coloros.weather2"],
    "设置": ["com.android.settings"],
    "settings": ["com.android.settings"],
    "知乎": ["com.zhihu.android"],
    "deepseek": ["com.deepseek.chat"],
    "kimi": ["com.moonshot.kimichat"],
    "wps": ["cn.wps.moffice_eng"],
    "支付宝": ["com.eg.android.AlipayGphone"],
    "淘宝": ["com.taobao.taobao"],
    "抖音": ["com.ss.android.ugc.aweme"],
    "抖音精选": ["com.ss.android.ugc.aweme.lite", "com.ss.android.yumme.video"],
    "微博": ["com.sina.weibo"],
    "小红书": ["com.xingin.xhs"],
    "夸克": ["com.quark.browser"],
    "百度": ["com.baidu.searchbox"],
    "腾讯会议": ["com.tencent.wemeet.app"],
    "微信读书": ["com.tencent.weread"],
    "boss直聘": ["com.hpbr.bosszhipin"],
    "keep": ["com.gotokeep.keep"],
    "扫描全能王": ["com.intsig.camscanner"],
    "manina": ["ai.manina.agent", "ai.manina.agent.debug"],
}

DAEMON_SOCK = Path.home() / "Library" / "Application Support" / "esp32agent" / "daemon.sock"
BOUNDS_RE = re.compile(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]")


def run_cmd(cmd: list[str], timeout: float = 15.0, check: bool = False) -> subprocess.CompletedProcess[str]:
    """执行子进程命令并返回文本结果。"""
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=check)


def list_adb_devices() -> list[dict[str, str]]:
    """列出全部在线 ADB 设备（附带类型标识，自动区分真机与模拟器）。"""
    p = run_cmd(["adb", "devices", "-l"], timeout=5.0)
    devices: list[dict[str, str]] = []
    for line in p.stdout.splitlines()[1:]:
        line = line.strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) < 2:
            continue
        serial, state = parts[0], parts[1]
        meta = " ".join(parts[2:])
        is_emu = serial.startswith("emulator-") or "sdk_phone" in meta
        devices.append({
            "serial": serial,
            "state": state,
            "is_emulator": "true" if is_emu else "false",
            "meta": meta,
        })
    return devices


def pick_adb_serial(explicit: str | None = None) -> str:
    """选择目标安卓真机序列号；默认自动跳过 emulator-* 模拟器。"""
    if explicit:
        return explicit
    env_serial = os.environ.get("PHONE_ADB_SERIAL") or os.environ.get("ANDROID_SERIAL")
    if env_serial:
        return env_serial
    devs = [d for d in list_adb_devices() if d["state"] == "device" and d["is_emulator"] == "false"]
    if not devs:
        raise RuntimeError(
            "未检测到在线安卓真机 ADB（已自动跳过 emulator-* 模拟器）。"
            "请先连接无线 ADB 或插 3 秒 USB 线运行 `phone-turbo wifi-adb`。"
        )
    # 优先选局域网无线设备（含 ':'），其次 USB 真机
    wireless = [d for d in devs if ":" in d["serial"]]
    return (wireless[0] if wireless else devs[0])["serial"]


def adb_cmd(serial: str, *args: str, timeout: float = 15.0) -> subprocess.CompletedProcess[str]:
    """对指定序列号执行 ADB 命令。"""
    return run_cmd(["adb", "-s", serial, *args], timeout=timeout)


def esp32_rpc(payload: dict[str, Any], timeout: float = 12.0) -> dict[str, Any]:
    """直连 esp32agent daemon Unix Socket 发送 JSON-RPC（跳过 CLI 进程启动开销，毫秒级响应）。"""
    if DAEMON_SOCK.exists():
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
                s.settimeout(timeout)
                s.connect(str(DAEMON_SOCK))
                s.sendall((json.dumps(payload) + "\n").encode("utf-8"))
                chunks: list[bytes] = []
                while True:
                    data = s.recv(65536)
                    if not data:
                        break
                    chunks.append(data)
                    if b"\n" in data:
                        break
                raw = b"".join(chunks).decode("utf-8", errors="replace").strip()
                if raw:
                    return json.loads(raw.splitlines()[0])
        except Exception:
            # Socket 异常时回退 CLI 启动守护进程
            pass

    # 回退通过 CLI 触发 daemon
    cmd_name = payload.get("cmd", "")
    if cmd_name == "tap":
        pts = payload["pts"]
        p = run_cmd(["esp32agent", "io", "tap", f"{int(pts[0])},{int(pts[1])}"], timeout=timeout)
    elif cmd_name == "swipe":
        pts = payload["pts"]
        p = run_cmd(
            ["esp32agent", "io", "swipe", f"{int(pts[0])},{int(pts[1])},{int(pts[2])},{int(pts[3])}"],
            timeout=timeout,
        )
    elif cmd_name == "button":
        p = run_cmd(["esp32agent", "io", "button", str(payload.get("text", "HOME"))], timeout=timeout)
    elif cmd_name == "keys":
        p = run_cmd(["esp32agent", "io", "keys", str(payload.get("text", "esc"))], timeout=timeout)
    elif cmd_name == "text":
        p = run_cmd(["esp32agent", "io", "text", str(payload.get("text", ""))], timeout=timeout)
    elif cmd_name == "info":
        p = run_cmd(["esp32agent", "device", "info"], timeout=timeout)
    else:
        raise RuntimeError(f"不支持回退的 esp32 RPC 命令: {cmd_name}")
    out = p.stdout.strip() or p.stderr.strip()
    return json.loads(out) if out.startswith("{") else {"status": "error", "error": out}


def resolve_package(serial: str, query: str) -> str:
    """将中文 App 名、别名或包名子串解析为手机上已安装的准确包名。"""
    q = query.strip()
    if "." in q and " " not in q:
        return q
    installed_raw = adb_cmd(serial, "shell", "pm", "list", "packages", timeout=8.0).stdout
    installed = {line.replace("package:", "").strip() for line in installed_raw.splitlines() if line.startswith("package:")}

    key = q.lower()
    for candidate in APP_ALIASES.get(key, []):
        if candidate in installed:
            return candidate

    # 模糊匹配包名子串
    matches = sorted(pkg for pkg in installed if key in pkg.lower())
    if matches:
        return matches[0]
    raise RuntimeError(f"未找到匹配的 App 包名: '{query}'。可用 `adb -s {serial} shell pm list packages | grep ...` 查准确包名。")


def open_app(serial: str, query: str) -> dict[str, Any]:
    """通过 ADB 0.1 秒瞬开指定 App。"""
    t0 = time.perf_counter()
    pkg = resolve_package(serial, query)
    # 优先 resolve-activity + am start，比 monkey 更快更干净
    act_p = adb_cmd(serial, "shell", "cmd", "package", "resolve-activity", "--brief", pkg, timeout=5.0)
    lines = [ln.strip() for ln in act_p.stdout.splitlines() if "/" in ln]
    if lines:
        component = lines[-1]
        p = adb_cmd(serial, "shell", "am", "start", "-W", "-n", component, timeout=8.0)
        if p.returncode == 0 and "Error" not in p.stdout and "Error" not in p.stderr:
            return {"ok": True, "package": pkg, "component": component, "elapsed_ms": int((time.perf_counter() - t0) * 1000)}
    # 兜底 monkey 启动
    p = adb_cmd(serial, "shell", "monkey", "-p", pkg, "-c", "android.intent.category.LAUNCHER", "1", timeout=8.0)
    return {
        "ok": p.returncode == 0,
        "package": pkg,
        "method": "monkey",
        "elapsed_ms": int((time.perf_counter() - t0) * 1000),
    }


def dump_ui_nodes(serial: str, include_empty: bool = False) -> tuple[list[dict[str, Any]], int]:
    """单条 shell 命令抓取压缩版 uiautomator XML 控件树（跳过不支持 /dev/tty 的无效尝试）。"""
    t0 = time.perf_counter()
    p = adb_cmd(
        serial,
        "shell",
        "uiautomator dump --compressed /data/local/tmp/pt_ui.xml >/dev/null && cat /data/local/tmp/pt_ui.xml",
        timeout=10.0,
    )
    xml_text = p.stdout
    start = xml_text.find("<?xml")
    if start < 0:
        start = xml_text.find("<hierarchy")
    if start < 0:
        raise RuntimeError(f"uiautomator dump 未返回有效 XML：{p.stdout[:200]} {p.stderr[:200]}")

    end = xml_text.rfind("</hierarchy>")
    if end >= 0:
        xml_text = xml_text[start : end + len("</hierarchy>")]
    else:
        xml_text = xml_text[start:]

    root = ET.fromstring(xml_text)
    nodes: list[dict[str, Any]] = []
    for elem in root.iter("node"):
        text = (elem.attrib.get("text") or "").strip()
        desc = (elem.attrib.get("content-desc") or "").strip()
        clickable = elem.attrib.get("clickable") == "true"
        bounds_str = elem.attrib.get("bounds") or ""
        m = BOUNDS_RE.search(bounds_str)
        if not m:
            continue
        x1, y1, x2, y2 = map(int, m.groups())
        if x2 <= x1 or y2 <= y1:
            continue
        label = text or desc
        if not include_empty and not label and not clickable:
            continue
        nodes.append({
            "text": text,
            "desc": desc,
            "label": label,
            "clickable": clickable,
            "x": (x1 + x2) // 2,
            "y": (y1 + y2) // 2,
            "bounds": [x1, y1, x2, y2],
            "res": (elem.attrib.get("resource-id") or "").split("/")[-1],
        })
    elapsed_ms = int((time.perf_counter() - t0) * 1000)
    return nodes, elapsed_ms


def do_tap(x: int, y: int, engine: str, serial: str | None) -> dict[str, Any]:
    """按指定引擎（esp32 物理蓝牙笔 或 adb 极速注入）执行点击。"""
    t0 = time.perf_counter()
    if engine == "adb":
        assert serial is not None
        adb_cmd(serial, "shell", "input", "tap", str(x), str(y), timeout=5.0)
        return {"ok": True, "engine": "adb", "x": x, "y": y, "elapsed_ms": int((time.perf_counter() - t0) * 1000)}
    res = esp32_rpc({"cmd": "tap", "pts": [float(x), float(y)]})
    if res.get("status") != "ok":
        raise RuntimeError(f"ESP32 点击失败: {res}")
    return {"ok": True, "engine": "esp32", "x": x, "y": y, "elapsed_ms": int((time.perf_counter() - t0) * 1000)}


def do_swipe(x1: int, y1: int, x2: int, y2: int, duration_ms: int, engine: str, serial: str | None) -> dict[str, Any]:
    """按指定引擎执行滑动。"""
    t0 = time.perf_counter()
    if engine == "adb":
        assert serial is not None
        adb_cmd(serial, "shell", "input", "swipe", str(x1), str(y1), str(x2), str(y2), str(duration_ms), timeout=5.0)
        return {"ok": True, "engine": "adb", "elapsed_ms": int((time.perf_counter() - t0) * 1000)}
    res = esp32_rpc({"cmd": "swipe", "pts": [float(x1), float(y1), float(x2), float(y2)], "flick": duration_ms <= 200})
    if res.get("status") != "ok":
        raise RuntimeError(f"ESP32 滑动失败: {res}")
    return {"ok": True, "engine": "esp32", "elapsed_ms": int((time.perf_counter() - t0) * 1000)}


def do_key(key: str, engine: str, serial: str | None) -> dict[str, Any]:
    """发送系统导航按键（home / back / enter）。"""
    t0 = time.perf_counter()
    k = key.lower()
    if engine == "adb":
        assert serial is not None
        kc = {"home": "KEYCODE_HOME", "back": "KEYCODE_BACK", "esc": "KEYCODE_BACK", "enter": "KEYCODE_ENTER"}.get(k, k)
        adb_cmd(serial, "shell", "input", "keyevent", kc, timeout=5.0)
        return {"ok": True, "engine": "adb", "key": k, "elapsed_ms": int((time.perf_counter() - t0) * 1000)}
    if k == "home":
        res = esp32_rpc({"cmd": "button", "text": "HOME"})
    elif k in ("back", "esc"):
        res = esp32_rpc({"cmd": "keys", "text": "esc"})
    else:
        res = esp32_rpc({"cmd": "keys", "text": k})
    if res.get("status") != "ok":
        raise RuntimeError(f"ESP32 按键失败: {res}")
    return {"ok": True, "engine": "esp32", "key": k, "elapsed_ms": int((time.perf_counter() - t0) * 1000)}


def do_shot(out_path: str, max_size: int, quality: int, engine: str, serial: str | None) -> dict[str, Any]:
    """极速截屏并输出压缩 JPEG（约 40–80 KB，较原 1.9 MB PNG 缩小 25–40 倍）。"""
    t0 = time.perf_counter()
    out = Path(out_path)
    out.parent.mkdir(parents=True, exist_ok=True)
    if engine == "adb" and serial:
        with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tf:
            tmp_png = Path(tf.name)
        try:
            p = subprocess.run(["adb", "-s", serial, "exec-out", "screencap", "-p"], capture_output=True, timeout=10.0)
            if p.returncode != 0 or len(p.stdout) < 100:
                raise RuntimeError(f"ADB screencap 失败: {p.stderr.decode(errors='replace')}")
            tmp_png.write_bytes(p.stdout)
            # macOS 原生 sips 硬件加速缩图转 JPEG
            sips_cmd = ["sips", "-s", "format", "jpeg", "-s", "formatOptions", str(quality)]
            if max_size > 0:
                sips_cmd += ["-Z", str(max_size)]
            sips_cmd += [str(tmp_png), "--out", str(out)]
            run_cmd(sips_cmd, timeout=10.0, check=True)
        finally:
            tmp_png.unlink(missing_ok=True)
        size_kb = round(out.stat().st_size / 1024, 1)
        return {"ok": True, "engine": "adb", "path": str(out), "size_kb": size_kb, "elapsed_ms": int((time.perf_counter() - t0) * 1000)}

    # 回退 esp32agent 压缩 JPEG
    cmd = ["esp32agent", "screenshot", "--format", "jpeg", "--quality", str(quality), "--output", str(out)]
    if max_size > 0:
        cmd += ["--max-size", str(max_size)]
    p = run_cmd(cmd, timeout=15.0)
    if p.returncode != 0:
        raise RuntimeError(f"esp32agent 截屏失败: {p.stdout} {p.stderr}")
    size_kb = round(out.stat().st_size / 1024, 1)
    return {"ok": True, "engine": "esp32", "path": str(out), "size_kb": size_kb, "elapsed_ms": int((time.perf_counter() - t0) * 1000)}


def auto_reconnect_wireless() -> dict[str, Any]:
    """自动识别 Mac 当前局域网 /24 网段，0.8 秒并发扫描 5555 端口并重连安卓真机无线 ADB。"""
    t0 = time.perf_counter()
    # 先清理 offline 设备
    for d in list_adb_devices():
        if d["state"] == "offline" and ":" in d["serial"]:
            run_cmd(["adb", "disconnect", d["serial"]], timeout=3.0)
    # 探测默认活跃网卡 IPv4（通过 UDP connect 获取出站本机 IP，不发包）
    local_ip = ""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("223.5.5.5", 53))
            local_ip = s.getsockname()[0]
    except Exception:
        pass
    # 若出站走了代理 TUN（198.18.x），从 ifconfig en0/en1 提取物理局域网 IP
    if not local_ip or local_ip.startswith("198.18.") or local_ip.startswith("100."):
        p = run_cmd(["ifconfig", "en0"], timeout=3.0)
        m = re.search(r"inet (\d+\.\d+\.\d+\.\d+)", p.stdout)
        if m:
            local_ip = m.group(1)
    if not local_ip:
        raise RuntimeError("无法获取 Mac 当前局域网 IP，请确认已连 Wi-Fi。")
    prefix = ".".join(local_ip.split(".")[:3])

    def probe(i: int) -> str | None:
        ip = f"{prefix}.{i}"
        if ip == local_ip:
            return None
        s = socket.socket()
        s.settimeout(0.35)
        try:
            s.connect((ip, 5555))
            return ip
        except Exception:
            return None
        finally:
            s.close()

    with concurrent.futures.ThreadPoolExecutor(max_workers=64) as ex:
        hits = [r for r in ex.map(probe, range(1, 255)) if r]

    connected: list[dict[str, str]] = []
    for ip in hits:
        c = run_cmd(["adb", "connect", f"{ip}:5555"], timeout=5.0)
        connected.append({"addr": f"{ip}:5555", "out": (c.stdout + c.stderr).strip()})
    real_devs = [d for d in list_adb_devices() if d["state"] == "device" and d["is_emulator"] == "false"]
    return {
        "ok": len(real_devs) > 0,
        "subnet": f"{prefix}.0/24",
        "local_ip": local_ip,
        "hits": hits,
        "connected": connected,
        "real_devices": real_devs,
        "elapsed_ms": int((time.perf_counter() - t0) * 1000),
    }


def setup_wifi_adb(explicit_serial: str | None) -> dict[str, Any]:
    """检测 USB 连接的真机，一键开启 tcpip:5555 并连接无线 ADB，之后即可拔掉 USB 线。"""
    devs = [d for d in list_adb_devices() if d["state"] == "device" and d["is_emulator"] == "false" and ":" not in d["serial"]]
    serial = explicit_serial or (devs[0]["serial"] if devs else None)
    if not serial:
        raise RuntimeError("未检测到 USB 连接的安卓真机。请插一下 USB 线并允许「USB 调试」后重试。")
    ip_out = adb_cmd(serial, "shell", "ip", "-f", "inet", "addr", "show", "wlan0", timeout=5.0).stdout
    m = re.search(r"inet (\d+\.\d+\.\d+\.\d+)/", ip_out)
    if not m:
        raise RuntimeError(f"未在 wlan0 上获取到手机局域网 IP：\n{ip_out}")
    ip = m.group(1)
    adb_cmd(serial, "tcpip", "5555", timeout=8.0)
    time.sleep(1.5)
    conn = run_cmd(["adb", "connect", f"{ip}:5555"], timeout=8.0)
    return {"ok": "connected" in conn.stdout.lower(), "usb_serial": serial, "wireless_serial": f"{ip}:5555", "output": conn.stdout.strip()}


def run_macro(script: str, default_engine: str, serial: str | None) -> list[dict[str, Any]]:
    """
    执行单条分号分隔的批处理动作宏，消除多轮大模型往返等待。
    示例：
      open qqmail; wait 0.7; tap-text 未读邮件; wait 0.5; ui
    """
    results: list[dict[str, Any]] = []
    for raw_step in [s.strip() for s in script.split(";") if s.strip()]:
        toks = shlex.split(raw_step)
        act = toks[0].lower()
        step_engine = default_engine
        if "--adb" in toks:
            step_engine = "adb"
            toks.remove("--adb")
        elif "--esp32" in toks:
            step_engine = "esp32"
            toks.remove("--esp32")

        if act == "wait":
            sec = float(toks[1])
            time.sleep(sec)
            results.append({"step": raw_step, "ok": True, "slept_s": sec})
        elif act == "open":
            assert serial is not None
            results.append({"step": raw_step, **open_app(serial, toks[1])})
        elif act == "tap":
            results.append({"step": raw_step, **do_tap(int(toks[1]), int(toks[2]), step_engine, serial)})
        elif act == "tap-text":
            assert serial is not None
            kw = toks[1]
            idx = int(toks[2]) if len(toks) > 2 else 0
            nodes, dump_ms = dump_ui_nodes(serial)
            hits = [n for n in nodes if kw.lower() in (n["text"] + " " + n["desc"]).lower()]
            if not hits or idx >= len(hits):
                raise RuntimeError(f"tap-text 未找到匹配控件 '{kw}'（耗时 {dump_ms}ms）")
            target = hits[idx]
            tap_res = do_tap(target["x"], target["y"], step_engine, serial)
            results.append({"step": raw_step, "matched": target["label"], "dump_ms": dump_ms, **tap_res})
        elif act == "swipe":
            dur = int(toks[5]) if len(toks) > 5 else 180
            results.append({"step": raw_step, **do_swipe(int(toks[1]), int(toks[2]), int(toks[3]), int(toks[4]), dur, step_engine, serial)})
        elif act in ("home", "back", "enter", "key"):
            k = toks[1] if act == "key" else act
            results.append({"step": raw_step, **do_key(k, step_engine, serial)})
        elif act == "ui":
            assert serial is not None
            nodes, dump_ms = dump_ui_nodes(serial)
            lines = [f"({n['x']},{n['y']}){'*' if n['clickable'] else ''} {n['label']}" for n in nodes if n["label"]]
            results.append({"step": raw_step, "ok": True, "dump_ms": dump_ms, "count": len(lines), "items": lines})
        elif act == "shot":
            out = toks[1] if len(toks) > 1 else "/tmp/phone-turbo-shot.jpg"
            results.append({"step": raw_step, **do_shot(out, 960, 72, step_engine, serial)})
        else:
            raise RuntimeError(f"未知宏指令: {raw_step}")
    return results


def main() -> int:
    parser = argparse.ArgumentParser(prog="phone-turbo", description="L4 混合涡轮安卓操控 CLI（ADB + ESP32-S3）")
    parser.add_argument("-s", "--serial", help="指定 ADB 真机序列号（默认自动跳过模拟器）")
    parser.add_argument("--adb", action="store_true", help="动作走 ADB 极速注入（~50ms）")
    parser.add_argument("--esp32", action="store_true", help="动作走 ESP32-S3 蓝牙物理触控笔（默认）")

    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status", help="检查 ADB 真机与 ESP32-S3 双通道状态")
    sub.add_parser("reconnect", help="跨 Wi-Fi 网段 1 秒自动扫描 5555 端口重连无线 ADB")
    sub.add_parser("wifi-adb", help="将 USB 真机一键切换为无线 ADB（5555 端口）")

    p_pair = sub.add_parser("pair-wireless", help="Android 11+ 无线调试配对并连接")
    p_pair.add_argument("pair_addr", help="配对地址，如 192.168.31.82:37123")
    p_pair.add_argument("pair_code", help="6 位配对码")
    p_pair.add_argument("connect_addr", nargs="?", help="可选：无线调试主界面 IP:PORT（配对后立即连接）")

    p_open = sub.add_parser("open", help="0.1 秒直启任意 App")
    p_open.add_argument("app", help="App 中文名、别名或包名")

    p_ui = sub.add_parser("ui", help="0.4 秒纯文本抓取当前屏幕控件树与中心坐标")
    p_ui.add_argument("--filter", help="仅显示包含关键词的控件")
    p_ui.add_argument("--json", action="store_true", help="输出原始 JSON")

    p_tap = sub.add_parser("tap", help="点击像素坐标")
    p_tap.add_argument("x", type=int)
    p_tap.add_argument("y", type=int)

    p_tt = sub.add_parser("tap-text", help="文字定位 + 点击（默认 ADB 定位 + ESP32 物理笔点击）")
    p_tt.add_argument("keyword", help="控件文字或描述子串")
    p_tt.add_argument("--index", type=int, default=0, help="有多个匹配时取第几个（默认 0）")

    p_sw = sub.add_parser("swipe", help="滑动")
    p_sw.add_argument("x1", type=int)
    p_sw.add_argument("y1", type=int)
    p_sw.add_argument("x2", type=int)
    p_sw.add_argument("y2", type=int)
    p_sw.add_argument("--ms", type=int, default=180)

    p_key = sub.add_parser("key", help="按键：home / back / enter")
    p_key.add_argument("name")

    p_shot = sub.add_parser("shot", help="极速压缩 JPEG 截屏")
    p_shot.add_argument("--out", default="/tmp/phone-turbo-shot.jpg")
    p_shot.add_argument("--max-size", type=int, default=960)
    p_shot.add_argument("--quality", type=int, default=72)

    p_macro = sub.add_parser("macro", help="分号分隔连发多步动作，零中间往返")
    p_macro.add_argument("script", help='例如: "open qqmail; wait 0.6; tap-text 未读邮件; wait 0.4; ui"')

    args = parser.parse_args()
    engine = "adb" if args.adb else "esp32"

    try:
        if args.cmd == "status":
            devs = list_adb_devices()
            real_devs = [d for d in devs if d["state"] == "device" and d["is_emulator"] == "false"]
            esp_status: Any = None
            try:
                esp_status = esp32_rpc({"cmd": "info"}, timeout=4.0)
            except Exception as e:
                esp_status = {"status": "error", "error": str(e)}
            print(json.dumps({"adb_real_devices": real_devs, "adb_all_devices": devs, "esp32": esp_status}, ensure_ascii=False, indent=2))
            return 0

        if args.cmd == "reconnect":
            print(json.dumps(auto_reconnect_wireless(), ensure_ascii=False, indent=2))
            return 0

        if args.cmd == "wifi-adb":
            print(json.dumps(setup_wifi_adb(args.serial), ensure_ascii=False, indent=2))
            return 0

        if args.cmd == "pair-wireless":
            p = run_cmd(["adb", "pair", args.pair_addr, args.pair_code], timeout=12.0)
            out: dict[str, Any] = {"pair_rc": p.returncode, "pair_out": (p.stdout + p.stderr).strip()}
            if args.connect_addr:
                c = run_cmd(["adb", "connect", args.connect_addr], timeout=10.0)
                out["connect_rc"] = c.returncode
                out["connect_out"] = (c.stdout + c.stderr).strip()
            print(json.dumps(out, ensure_ascii=False, indent=2))
            return 0 if p.returncode == 0 else 1

        # 需要 ADB 的命令先定位真机（纯 esp32 tap/swipe/key/shot 可在无 ADB 时独立运行）
        needs_adb = args.cmd in ("open", "ui", "tap-text") or engine == "adb" or (args.cmd == "macro" and any(k in args.script for k in ("open", "ui", "tap-text")))
        serial: str | None = None
        if needs_adb:
            serial = pick_adb_serial(args.serial)
        else:
            try:
                serial = pick_adb_serial(args.serial)
            except Exception:
                serial = None

        if args.cmd == "open":
            assert serial is not None
            print(json.dumps(open_app(serial, args.app), ensure_ascii=False))
        elif args.cmd == "ui":
            assert serial is not None
            nodes, dump_ms = dump_ui_nodes(serial)
            if args.filter:
                fk = args.filter.lower()
                nodes = [n for n in nodes if fk in (n["text"] + " " + n["desc"]).lower()]
            if args.json:
                print(json.dumps({"dump_ms": dump_ms, "nodes": nodes}, ensure_ascii=False))
            else:
                print(f"# UI dump {dump_ms}ms | {len(nodes)} nodes (*=clickable)")
                for n in nodes:
                    if n["label"]:
                        star = "*" if n["clickable"] else " "
                        print(f"({n['x']:4d},{n['y']:4d}) {star} {n['label']}")
        elif args.cmd == "tap":
            print(json.dumps(do_tap(args.x, args.y, engine, serial), ensure_ascii=False))
        elif args.cmd == "tap-text":
            assert serial is not None
            nodes, dump_ms = dump_ui_nodes(serial)
            hits = [n for n in nodes if args.keyword.lower() in (n["text"] + " " + n["desc"]).lower()]
            if not hits or args.index >= len(hits):
                raise RuntimeError(f"未找到包含 '{args.keyword}' 的控件（dump {dump_ms}ms）")
            t = hits[args.index]
            res = do_tap(t["x"], t["y"], engine, serial)
            print(json.dumps({"matched": t["label"], "dump_ms": dump_ms, **res}, ensure_ascii=False))
        elif args.cmd == "swipe":
            print(json.dumps(do_swipe(args.x1, args.y1, args.x2, args.y2, args.ms, engine, serial), ensure_ascii=False))
        elif args.cmd == "key":
            print(json.dumps(do_key(args.name, engine, serial), ensure_ascii=False))
        elif args.cmd == "shot":
            print(json.dumps(do_shot(args.out, args.max_size, args.quality, engine, serial), ensure_ascii=False))
        elif args.cmd == "macro":
            t0 = time.perf_counter()
            steps = run_macro(args.script, engine, serial)
            print(json.dumps({"total_ms": int((time.perf_counter() - t0) * 1000), "steps": steps}, ensure_ascii=False, indent=2))
        return 0
    except Exception as exc:
        print(json.dumps({"ok": False, "error": str(exc)}, ensure_ascii=False), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
