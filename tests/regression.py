#!/usr/bin/env python3
"""
regression.py — phone-turbo 2.0.0-L5 全量回归测试套件

验证项：
1. Go 单元测试与二进制版本；
2. 手机常驻内核生命周期（status / info / server status）；
3. 应用索引与瞬开（apps / open）；
4. UI 抓取、原生 find 定位、tap / swipe / key（L5 与 --adb 双引擎）；
5. 截屏 JPEG 魔数与体积校验（L5 与 --adb）；
6. 智能宏（open / wait-text / tap-text-if / ui / shot / home）；
7. 抖音自适应纯浏览引擎（CLI 与 turbo/douyin_scroll.py 兼容入口各短跑 1-2 条）；
8. 无线重连（reconnect）、原 v1 兜底脚本、esp32agent 版本与 16MB 原厂备份 MD5。
"""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIN = str(ROOT / "dist" / "phone-turbo")
BACKUP_BIN = ROOT / "backups" / "esp32s3-n16r8-orig-backup-20261214.bin"
EXPECTED_BACKUP_MD5 = "3d22fef494ec7c8045307250c0836ce1"


class RegressionRunner:
    def __init__(self) -> None:
        self.passed = 0
        self.failed = 0
        self.results: list[tuple[str, bool, int, str]] = []

    def run_cmd(self, cmd: list[str], timeout: float = 20.0) -> tuple[int, str, str, int]:
        t0 = time.perf_counter()
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        ms = int((time.perf_counter() - t0) * 1000)
        return p.returncode, p.stdout.strip(), p.stderr.strip(), ms

    def check(self, name: str, fn) -> None:
        t0 = time.perf_counter()
        try:
            detail = fn()
            ms = int((time.perf_counter() - t0) * 1000)
            self.passed += 1
            self.results.append((name, True, ms, str(detail or "OK")))
            print(f"[PASS] {name:28s} ({ms:4d}ms) | {detail}", flush=True)
        except Exception as e:
            ms = int((time.perf_counter() - t0) * 1000)
            self.failed += 1
            self.results.append((name, False, ms, str(e)))
            print(f"[FAIL] {name:28s} ({ms:4d}ms) | {e}", flush=True)


def assert_jpeg(path: Path) -> str:
    if not path.exists():
        raise AssertionError(f"截图文件不存在: {path}")
    data = path.read_bytes()
    if len(data) < 5000 or not data.startswith(b"\xff\xd8\xff"):
        raise AssertionError(f"非有效 JPEG 文件: size={len(data)} header={data[:4]!r}")
    return f"{len(data)/1024:.1f}KB JPEG OK"


def main() -> int:
    r = RegressionRunner()

    # 1. Go 单元测试
    def test_go_units() -> str:
        rc, out, err, _ = r.run_cmd(["go", "test", "-count=1", "./..."], timeout=30.0)
        # 在 host-cli 目录运行
        p = subprocess.run(["go", "test", "-count=1", "./..."], cwd=ROOT / "host-cli", capture_output=True, text=True, timeout=30.0)
        if p.returncode != 0:
            raise AssertionError(p.stdout + p.stderr)
        return "all Go packages PASS"

    r.check("go_unit_tests", test_go_units)

    # 2. 原厂备份与 esp32agent 完整性
    def test_backup_and_esp32_bin() -> str:
        md5 = hashlib.md5(BACKUP_BIN.read_bytes()).hexdigest()
        if md5 != EXPECTED_BACKUP_MD5:
            raise AssertionError(f"备份 MD5 不匹配: {md5}")
        rc, out, err, _ = r.run_cmd(["esp32agent", "version"])
        if rc != 0 or "turbo" not in out:
            raise AssertionError(f"esp32agent 异常: rc={rc} out={out} err={err}")
        return f"backup md5 OK, esp32agent={out}"

    r.check("backup_and_esp32agent", test_backup_and_esp32_bin)

    # 3. version & status & info
    def test_status_info() -> str:
        rc, out, err, _ = r.run_cmd([BIN, "status"])
        if rc != 0:
            raise AssertionError(err)
        st = json.loads(out)
        if not st.get("adb_real_devices"):
            raise AssertionError("未检测到在线安卓真机")
        rc2, out2, err2, _ = r.run_cmd([BIN, "info"])
        if rc2 != 0:
            raise AssertionError(err2)
        info = json.loads(out2)
        if not info.get("ok") or info.get("width", 0) <= 0:
            raise AssertionError(f"info 异常: {info}")
        if not info.get("awake"):
            raise AssertionError("手机当前处于息屏状态，请亮屏解锁后再执行真机回归")
        return f"dev={st['adb_real_devices'][0]['serial']} {info['width']}x{info['height']} awake={info['awake']}"

    r.check("status_and_info", test_status_info)

    # 4. apps 缓存查询
    def test_apps() -> str:
        rc, out, err, _ = r.run_cmd([BIN, "apps", "--filter", "qqmail"])
        if rc != 0 or "com.tencent.androidqqmail" not in out:
            raise AssertionError(f"apps 查询异常: rc={rc} out={out} err={err}")
        return "qqmail activity cached"

    r.check("apps_cache", test_apps)

    # 5. open + ui + find (天气页)
    def test_open_ui_find() -> str:
        rc, out, err, _ = r.run_cmd([BIN, "open", "天气"])
        if rc != 0 or not json.loads(out).get("ok"):
            raise AssertionError(f"open 失败: {out} {err}")
        time.sleep(0.4)
        rc, out, err, _ = r.run_cmd([BIN, "ui", "--json"])
        if rc != 0:
            raise AssertionError(f"ui 失败: {err}")
        ui_obj = json.loads(out)
        nodes = ui_obj.get("nodes", [])
        if not nodes:
            raise AssertionError("ui 返回空节点")
        # 挑一个带文字的节点做 find 回归
        kw = next((n["text"] for n in nodes if n.get("text") and len(n["text"]) <= 8), "")
        if not kw:
            kw = next((n["label"] for n in nodes if n.get("label")), "天气")[:4]
        rc_f, out_f, err_f, _ = r.run_cmd([BIN, "find", kw])
        if rc_f != 0:
            raise AssertionError(f"find 失败: {err_f}")
        fobj = json.loads(out_f)
        if fobj.get("count", 0) < 1:
            raise AssertionError(f"find({kw!r}) 未命中: {fobj}")
        return f"ui={len(nodes)} nodes ({ui_obj['dump_ms']}ms), find({kw!r})={fobj['count']} ({fobj['device_ms']}ms)"

    r.check("open_ui_find_l5", test_open_ui_find)

    # 6. tap / swipe / key (L5 + --adb 双引擎)
    def test_input_dual_engine() -> str:
        for flag in ([], ["--adb"]):
            tag = "adb" if flag else "l5"
            rc, out, err, _ = r.run_cmd([BIN, *flag, "tap", "608", "1320"])
            if rc != 0 or not json.loads(out).get("ok"):
                raise AssertionError(f"{tag} tap 失败: {out} {err}")
            rc, out, err, _ = r.run_cmd([BIN, *flag, "swipe", "600", "1600", "600", "1100", "--ms", "150"])
            if rc != 0 or not json.loads(out).get("ok"):
                raise AssertionError(f"{tag} swipe 失败: {out} {err}")
            rc, out, err, _ = r.run_cmd([BIN, *flag, "key", "home"])
            if rc != 0 or not json.loads(out).get("ok"):
                raise AssertionError(f"{tag} key home 失败: {out} {err}")
        return "L5 & --adb tap/swipe/key all OK"

    r.check("input_dual_engine", test_input_dual_engine)

    # 7. shot (L5 + --adb)
    def test_shot_dual() -> str:
        p1 = Path("/tmp/reg_l5.jpg")
        p2 = Path("/tmp/reg_adb.jpg")
        rc, out, err, _ = r.run_cmd([BIN, "shot", "--out", str(p1)])
        if rc != 0:
            raise AssertionError(f"L5 shot 失败: {err}")
        s1 = assert_jpeg(p1)
        rc, out, err, _ = r.run_cmd([BIN, "--adb", "shot", "--out", str(p2)])
        if rc != 0:
            raise AssertionError(f"ADB shot 失败: {err}")
        s2 = assert_jpeg(p2)
        p1.unlink(missing_ok=True)
        p2.unlink(missing_ok=True)
        return f"L5={s1}, ADB={s2}"

    r.check("shot_dual_engine", test_shot_dual)

    # 8. macro 智能宏（含 tap-text-if 条件跳过 + ui + shot + home）
    def test_macro() -> str:
        mp = Path("/tmp/reg_macro.jpg")
        script = f"open qq邮箱; wait 0.5; tap-text-if 不存在的开屏广告词; current; ui; shot {mp}; home"
        rc, out, err, _ = r.run_cmd([BIN, "macro", script], timeout=25.0)
        if rc != 0:
            raise AssertionError(f"macro 失败: {err}")
        obj = json.loads(out)
        if not obj.get("ok") or len(obj.get("steps", [])) != 7:
            raise AssertionError(f"macro 结果异常: {obj}")
        skipped = obj["steps"][2].get("skipped")
        if not skipped:
            raise AssertionError(f"tap-text-if 未按预期跳过: {obj['steps'][2]}")
        s = assert_jpeg(mp)
        mp.unlink(missing_ok=True)
        return f"7 steps total={obj['total_ms']}ms, optional_skip=True, {s}"

    r.check("macro_smart_pipeline", test_macro)

    # 9. 抖音引擎回归（CLI 2条 + turbo/douyin_scroll.py 1条）
    def test_douyin_engines() -> str:
        rc, out, err, _ = r.run_cmd([BIN, "douyin", "--min-sec", "0.4", "--max-sec", "0.6", "--max-count", "2", "--json"], timeout=20.0)
        if rc != 0:
            raise AssertionError(f"phone-turbo douyin 失败: {out} {err}")
        last_line = out.splitlines()[-1]
        s1 = json.loads(last_line)
        if not s1.get("ok") or s1.get("count") != 2:
            raise AssertionError(f"douyin 统计异常: {s1}")

        rc2, out2, err2, _ = r.run_cmd(
            ["python3", str(ROOT / "turbo" / "douyin_scroll.py"), "--min-sec", "0.4", "--max-sec", "0.6", "--max-count", "1"],
            timeout=20.0,
        )
        if rc2 != 0 or "count=1" not in out2:
            raise AssertionError(f"douyin_scroll.py 失败: {out2} {err2}")
        # 回归后回到桌面
        r.run_cmd([BIN, "key", "home"])
        return f"cli count=2 ({s1['width']}x{s1['height']}), py_wrapper count=1 OK"

    r.check("douyin_cli_and_wrapper", test_douyin_engines)

    # 10. reconnect 无线自愈 & v1 兜底脚本可用性
    def test_reconnect_and_v1() -> str:
        rc, out, err, _ = r.run_cmd([BIN, "reconnect"], timeout=15.0)
        if rc != 0:
            raise AssertionError(f"reconnect 失败: {err}")
        obj = json.loads(out)
        if not obj.get("ok") or not obj.get("l5_ready"):
            raise AssertionError(f"reconnect 异常: {obj}")
        rc_v1, out_v1, err_v1, _ = r.run_cmd(["python3", str(ROOT / "turbo" / "phone_turbo.py"), "--adb", "key", "home"])
        if rc_v1 != 0 or not json.loads(out_v1).get("ok"):
            raise AssertionError(f"v1 兜底脚本异常: {out_v1} {err_v1}")
        return f"reconnect={obj['elapsed_ms']}ms fast_path={obj['fast_path']} l5_ready=True, v1_fallback=OK"

    r.check("reconnect_and_v1_fallback", test_reconnect_and_v1)

    # 11. MCP Server 端到端 stdio JSON-RPC 实机联调（含 initialize / tools/list / phone_info / phone_macro / phone_screenshot）
    def test_mcp_stdio_live() -> str:
        import base64

        proc = subprocess.Popen(
            [BIN, "mcp"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        assert proc.stdin is not None and proc.stdout is not None

        def rpc(obj: dict) -> tuple[dict, int]:
            t0 = time.perf_counter()
            proc.stdin.write(json.dumps(obj, ensure_ascii=False) + "\n")
            proc.stdin.flush()
            line = proc.stdout.readline()
            ms = int((time.perf_counter() - t0) * 1000)
            if not line:
                raise AssertionError(f"MCP EOF: stderr={proc.stderr.read() if proc.stderr else ''}")
            return json.loads(line), ms

        try:
            r_init, _ = rpc({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18"}})
            if r_init.get("error") or r_init["result"]["serverInfo"]["name"] != "phone-turbo":
                raise AssertionError(f"initialize 异常: {r_init}")
            # 发送通知（不回包）
            proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
            proc.stdin.flush()

            r_list, _ = rpc({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
            tools = r_list["result"]["tools"]
            if len(tools) != 23:
                raise AssertionError(f"期望 23 个 MCP 工具(15手机+8ESP32)，实际 {len(tools)}")

            r_info, ms_info = rpc({"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "phone_info", "arguments": {}}})
            if r_info["result"].get("isError"):
                raise AssertionError(f"phone_info 失败: {r_info}")

            r_macro, ms_macro = rpc({
                "jsonrpc": "2.0",
                "id": 4,
                "method": "tools/call",
                "params": {"name": "phone_macro", "arguments": {"script": "open 天气; wait 0.4; ui; home"}},
            })
            if r_macro["result"].get("isError"):
                raise AssertionError(f"phone_macro 失败: {r_macro}")

            r_shot, ms_shot = rpc({
                "jsonrpc": "2.0",
                "id": 5,
                "method": "tools/call",
                "params": {"name": "phone_screenshot", "arguments": {}},
            })
            if r_shot["result"].get("isError"):
                raise AssertionError(f"phone_screenshot 失败: {r_shot}")
            img_item = r_shot["result"]["content"][0]
            raw_jpg = base64.b64decode(img_item["data"])
            if img_item["mimeType"] != "image/jpeg" or not raw_jpg.startswith(b"\xff\xd8\xff"):
                raise AssertionError("MCP screenshot 返回的并非有效 JPEG")

            return (
                f"15 tools | phone_info={ms_info}ms | macro(4steps)={ms_macro}ms | "
                f"shot(1:1 {len(raw_jpg)/1024:.1f}KB)={ms_shot}ms"
            )
        finally:
            proc.stdin.close()
            proc.wait(timeout=5)

    r.check("mcp_stdio_live_e2e", test_mcp_stdio_live)

    print("\n" + "=" * 68)
    print(f"回归汇总: PASS={r.passed} / FAIL={r.failed} / TOTAL={r.passed + r.failed}")
    return 0 if r.failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
