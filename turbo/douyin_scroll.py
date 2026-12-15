#!/usr/bin/env python3
"""
douyin_scroll.py — 抖音后台自动随机翻页入口（v2.0 升级版，仅纯浏览上滑，严禁点赞/评论/关注）

升级特性（结合实测经验）：
1. 优先委派给 Go 原生 L5 极速引擎 `phone-turbo douyin`（长连接零冷启动、自动发现设备、断线自动重连、自适应屏幕分辨率、亮屏检查）；
2. 若本机未安装 Go 二进制，自动平滑降级为内置 ADB 模式（同样支持自动发现真机与动态读取分辨率，彻底移除旧版硬编码 IP 与固定坐标）。
"""

from __future__ import annotations

import argparse
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import time

RUNNING = True


def _handle_stop(signum: int, _frame: object) -> None:
    global RUNNING
    RUNNING = False


def _adb(serial: str, *args: str, timeout: float = 8.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(["adb", "-s", serial, *args], capture_output=True, text=True, timeout=timeout)


def _pick_serial(explicit: str | None) -> str:
    if explicit:
        return explicit
    p = subprocess.run(["adb", "devices", "-l"], capture_output=True, text=True, timeout=5.0)
    devs = []
    for line in p.stdout.splitlines()[1:]:
        parts = line.split()
        if len(parts) >= 2 and parts[1] == "device":
            serial = parts[0]
            meta = " ".join(parts[2:])
            if not serial.startswith("emulator-") and "sdk_phone" not in meta:
                devs.append(serial)
    if not devs:
        raise RuntimeError("未检测到在线安卓真机 ADB，请先运行 `phone-turbo reconnect`。")
    wireless = [s for s in devs if ":" in s]
    return wireless[0] if wireless else devs[0]


def _get_screen_size(serial: str) -> tuple[int, int]:
    p = _adb(serial, "shell", "wm", "size", timeout=5.0)
    m = re.search(r"(\d+)x(\d+)", p.stdout)
    return (int(m.group(1)), int(m.group(2))) if m else (1216, 2640)


def main() -> int:
    parser = argparse.ArgumentParser(description="抖音自动随机翻页守护脚本（v2.0 自适应极速版）")
    parser.add_argument("--serial", default="", help="可选：目标真机 ADB 序列号（留空自动发现与重连）")
    parser.add_argument("--min-sec", type=float, default=3.0, help="最短停留秒数")
    parser.add_argument("--max-sec", type=float, default=10.0, help="最长停留秒数")
    parser.add_argument("--duration-sec", type=float, default=0.0, help="定时运行总秒数（0 表示持续运行直到手动停止）")
    parser.add_argument("--max-count", type=int, default=0, help="可选：最多刷多少条（0 不限）")
    parser.add_argument("--fallback-adb", action="store_true", help="强制使用 Python ADB 降级模式")
    args = parser.parse_args()

    # 默认优先走 Go 原生 L5 极速引擎（零冷启动、自动重连、长连接滑动）
    turbo_bin = shutil.which("phone-turbo")
    if turbo_bin and not args.fallback_adb:
        cmd = [
            turbo_bin,
            "douyin",
            "--min-sec",
            str(args.min_sec),
            "--max-sec",
            str(args.max_sec),
            "--duration-sec",
            str(args.duration_sec),
            "--max-count",
            str(args.max_count),
        ]
        if args.serial:
            cmd[1:1] = ["-s", args.serial]
        os.execv(turbo_bin, cmd)

    # 降级路径：纯 Python + ADB（已消除硬编码 IP 与固定分辨率）
    signal.signal(signal.SIGTERM, _handle_stop)
    signal.signal(signal.SIGINT, _handle_stop)

    serial = _pick_serial(args.serial or None)
    w, h = _get_screen_size(serial)

    p = _adb(serial, "shell", "monkey", "-p", "com.ss.android.ugc.aweme", "-c", "android.intent.category.LAUNCHER", "1")
    if p.returncode != 0:
        print(f"[ERR] 启动抖音失败: {p.stderr.strip()}", flush=True)
        return 1

    start_mono = time.monotonic()
    end_mono = (start_mono + args.duration_sec) if args.duration_sec > 0 else float("inf")
    dur_hint = f"，定时 {int(args.duration_sec)} 秒" if args.duration_sec > 0 else ""
    print(f"[OK] 已启动抖音 ({serial}, {w}x{h})，每条随机停留 {args.min_sec:.1f}–{args.max_sec:.1f} 秒{dur_hint}", flush=True)

    count = 0
    fail_streak = 0
    stays: list[float] = []
    adb_ms_list: list[int] = []
    while RUNNING and time.monotonic() < end_mono:
        if args.max_count > 0 and count >= args.max_count:
            break
        stay = random.uniform(args.min_sec, args.max_sec)
        deadline = min(time.monotonic() + stay, end_mono)
        while RUNNING and time.monotonic() < deadline:
            time.sleep(min(0.2, max(0.0, deadline - time.monotonic())))
        if not RUNNING or time.monotonic() >= end_mono:
            break

        x1 = int(w * random.uniform(0.43, 0.57))
        x2 = x1 + random.randint(-35, 35)
        y1 = int(h * random.uniform(0.70, 0.78))
        y2 = int(h * random.uniform(0.18, 0.25))
        dur = random.randint(140, 230)

        t0 = time.perf_counter()
        res = _adb(serial, "shell", "input", "swipe", str(x1), str(y1), str(x2), str(y2), str(dur))
        ms = int((time.perf_counter() - t0) * 1000)
        if res.returncode != 0:
            fail_streak += 1
            print(f"[WARN] 滑动失败 ({fail_streak}/3): {res.stderr.strip()}", flush=True)
            if fail_streak >= 3:
                return 1
            continue

        fail_streak = 0
        count += 1
        stays.append(stay)
        adb_ms_list.append(ms)
        print(f"[{time.strftime('%H:%M:%S')}] #{count} 停留 {stay:.1f}s -> swipe ({x1},{y1})->({x2},{y2}) {dur}ms (adb {ms}ms)", flush=True)

    elapsed = time.monotonic() - start_mono
    if stays:
        print(
            f"[SUMMARY] count={count} elapsed_s={elapsed:.1f} "
            f"stay_min={min(stays):.1f}s stay_max={max(stays):.1f}s stay_avg={sum(stays)/len(stays):.1f}s "
            f"adb_min={min(adb_ms_list)}ms adb_max={max(adb_ms_list)}ms",
            flush=True,
        )
    else:
        print(f"[SUMMARY] count=0 elapsed_s={elapsed:.1f}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
