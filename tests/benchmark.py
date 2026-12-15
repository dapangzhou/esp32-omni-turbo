#!/usr/bin/env python3
"""
benchmark.py — v1 (Python + 冷启 ADB/uiautomator) vs v2 (Go 单二进制 + L5 手机端常驻 DEX 内核)
同机、同页面、全链路真实对比基准测试。
"""

from __future__ import annotations

import json
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
V1_CMD = ["python3", str(ROOT / "turbo" / "phone_turbo.py")]
V2_CMD = [str(ROOT / "dist" / "phone-turbo")]


def run_once(cmd: list[str], timeout: float = 20.0) -> tuple[int, int, str, str]:
    t0 = time.perf_counter()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        ms = int((time.perf_counter() - t0) * 1000)
        return ms, p.returncode, p.stdout.strip(), p.stderr.strip()
    except subprocess.TimeoutExpired:
        ms = int((time.perf_counter() - t0) * 1000)
        return ms, 124, "", "TIMEOUT"


def bench_avg(cmd: list[str], runs: int = 3, timeout: float = 20.0) -> tuple[int, int, str]:
    times: list[int] = []
    last_rc = 0
    last_out = ""
    for _ in range(runs):
        ms, rc, out, err = run_once(cmd, timeout=timeout)
        times.append(ms)
        last_rc = rc
        last_out = out or err
    return int(statistics.median(times)), last_rc, last_out[:80]


def main() -> int:
    # Phase 1: 先停止 L5 常驻内核（释放 UiAutomation 独占锁），确保 v1 所有测试 100% 公平运行
    print("=== Phase 1: 释放 UiAutomation 并实测 v1 (Python + 冷启 ADB) 基线 ===")
    run_once(V2_CMD + ["server", "stop"])
    time.sleep(0.3)

    v1: dict[str, tuple[int, int]] = {}
    v2: dict[str, tuple[int, int]] = {}

    def run_v1(label: str, cmd: list[str], runs: int = 3, timeout: float = 15.0) -> str:
        ms, rc, out = bench_avg(cmd, runs=runs, timeout=timeout)
        v1[label] = (ms, rc)
        print(f"  [v1 {label:16s}] {ms:5d} ms (rc={rc})")
        return out

    run_v1("status", V1_CMD + ["status"], runs=1)
    run_v1("open 天气", V1_CMD + ["--adb", "open", "天气"], runs=3)
    time.sleep(0.5)
    ui_sample = run_v1("ui (天气页)", V1_CMD + ["--adb", "ui"], runs=2)

    # 动态提取界面上一个真实存在的短文本关键词（严格匹配 "(x,y) * label" 格式）
    import re
    kw = ""
    for line in ui_sample.splitlines()[1:]:
        m = re.match(r"^\(\s*\d+,\s*\d+\)\s+\*?\s+(.+)$", line.strip())
        if m:
            cand = m.group(1).strip()
            if 1 <= len(cand) <= 8:
                kw = cand
                break
    kw = kw or "天气"
    print(f"  (天气页动态检测定位关键词: {kw!r})")

    run_v1("find 控件定位", V1_CMD + ["--adb", "ui", "--filter", kw], runs=2)
    run_v1("tap 坐标点击", V1_CMD + ["--adb", "tap", "608", "1320"], runs=3)
    run_v1("swipe 180ms", V1_CMD + ["--adb", "swipe", "600", "1600", "600", "1000", "--ms", "180"], runs=3)
    run_v1("shot JPEG截屏", V1_CMD + ["--adb", "shot", "--out", "/tmp/b_v1.jpg"], runs=2)
    run_v1("key home", V1_CMD + ["--adb", "key", "home"], runs=3)
    run_v1("macro 复合闭环", V1_CMD + ["--adb", "macro", "open 天气; wait 0.4; ui; shot /tmp/bm_v1.jpg; home"], runs=2)

    # 抖音 60fps 视频页 UI 实测（v1）
    run_once(V1_CMD + ["--adb", "open", "抖音"])
    time.sleep(1.5)
    m1_dy, rc1_dy, _, _ = run_once(V1_CMD + ["--adb", "ui"], timeout=12.0)
    v1["ui (抖音60fps页)"] = (m1_dy, rc1_dy)
    print(f"  [v1 {'ui (抖音60fps页)':16s}] {m1_dy:5d} ms (rc={rc1_dy})")
    run_once(V1_CMD + ["--adb", "key", "home"])

    # Phase 2: 启动 L5 常驻内核与 App 缓存，同页面实测 v2-L5
    print("\n=== Phase 2: 启动 L5 常驻内核并实测 v2-L5 (Go 单二进制 + DEX 内核) ===")
    w1 = run_once(V2_CMD + ["server", "start"])
    w2 = run_once(V2_CMD + ["apps", "--refresh"])
    print(f"  预热: server start={w1[0]}ms | apps index={w2[0]}ms")

    def run_v2(label: str, cmd: list[str], runs: int = 3, timeout: float = 15.0) -> None:
        ms, rc, _ = bench_avg(cmd, runs=runs, timeout=timeout)
        v2[label] = (ms, rc)
        print(f"  [v2 {label:16s}] {ms:5d} ms (rc={rc})")

    run_v2("status", V2_CMD + ["status"], runs=3)
    run_v2("open 天气", V2_CMD + ["open", "天气"], runs=3)
    time.sleep(0.5)
    run_v2("ui (天气页)", V2_CMD + ["ui"], runs=3)
    run_v2("find 控件定位", V2_CMD + ["find", kw], runs=3)
    run_v2("tap 坐标点击", V2_CMD + ["tap", "608", "1320"], runs=3)
    run_v2("swipe 180ms", V2_CMD + ["swipe", "600", "1600", "600", "1000", "--ms", "180"], runs=3)
    run_v2("shot JPEG截屏", V2_CMD + ["shot", "--out", "/tmp/b_v2.jpg"], runs=3)
    run_v2("key home", V2_CMD + ["key", "home"], runs=3)
    run_v2("macro 复合闭环", V2_CMD + ["macro", f"open 天气; wait-text {kw} 2.0; ui; shot /tmp/bm_v2.jpg; home"], runs=2)

    # 抖音 60fps 视频页 UI 实测（v2）
    run_once(V2_CMD + ["open", "抖音"])
    time.sleep(1.5)
    m2_dy, rc2_dy, _, _ = run_once(V2_CMD + ["ui"], timeout=12.0)
    v2["ui (抖音60fps页)"] = (m2_dy, rc2_dy)
    print(f"  [v2 {'ui (抖音60fps页)':16s}] {m2_dy:5d} ms (rc={rc2_dy})")
    run_once(V2_CMD + ["key", "home"])

    # 汇总对比表
    print("\n=== v1 vs v2-L5 同机实测汇总 ===")
    print(f"{'测试项':<18} | {'v1 (ms)':>10} | {'v2-L5 (ms)':>10} | {'提速倍数'}")
    print("-" * 62)
    for label in v1:
        m1, rc1 = v1[label]
        m2, rc2 = v2[label]
        s1 = f"{m1}" if rc1 == 0 else f"{m1}(TIMEOUT/ERR)"
        s2 = f"{m2}" if rc2 == 0 else f"{m2}(ERR)"
        sp = f"{m1 / max(1, m2):.1f}x" if rc2 == 0 else "N/A"
        print(f"{label:<18} | {s1:>10} | {s2:>10} | {sp}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
