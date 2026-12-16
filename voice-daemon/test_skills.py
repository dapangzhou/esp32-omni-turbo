#!/usr/bin/env python3
"""test_skills.py — 语音指令意图路由、静音幻觉过滤、AI 对话兜底与安全红线单元测试"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from skills import OpenAICompatChatClient, VoiceSkillRouter, clean_transcript, parse_chinese_number, sanitize_for_tts


class FakeLLM(OpenAICompatChatClient):
    def __init__(self) -> None:
        super().__init__(api_key="dummy-key", base_url="http://127.0.0.1:9999/v1/chat/completions", model="fake-llm")
        self.asked: list[str] = []

    def ask(self, user_text: str, timeout: float = 12.0) -> str:
        self.asked.append(user_text)
        self.history.append({"role": "user", "content": user_text})
        self.history.append({"role": "assistant", "content": "模拟回答"})
        return sanitize_for_tts("**回答**：铜矿供应偏紧，需求看电网和新能源。")


class TestVoiceSkills(unittest.TestCase):
    def setUp(self) -> None:
        self.calls: list[list[str]] = []

        def fake_runner(cmd: list[str]) -> tuple[int, str, str]:
            self.calls.append(cmd)
            if "info" in cmd:
                return 0, '{"ok":true,"awake":true,"package":"com.bbk.launcher2"}', ""
            return 0, '{"ok":true}', ""

        self.fake_llm = FakeLLM()
        self.router = VoiceSkillRouter(
            omni_host="192.168.31.204",
            dry_run=True,
            runner=fake_runner,
            llm_client=self.fake_llm,
        )

    def test_clean_and_hallucination(self) -> None:
        self.assertEqual(clean_transcript("  谢谢观看。 "), "")
        self.assertEqual(clean_transcript("打开 微信！"), "打开微信！")

    def test_sanitize_for_tts(self) -> None:
        s = sanitize_for_tts("### 标题\n- **重点**：`代码` 正常内容")
        self.assertNotIn("*", s)
        self.assertNotIn("#", s)
        self.assertNotIn("`", s)
        self.assertIn("正常内容", s)

    def test_parse_chinese_number(self) -> None:
        self.assertEqual(parse_chinese_number("刷抖音5分钟"), 5)
        self.assertEqual(parse_chinese_number("刷抖音十分钟"), 10)
        self.assertEqual(parse_chinese_number("音量调到85"), 85)

    def test_phone_and_hardware_intents(self) -> None:
        r = self.router.route("帮我打开QQ邮箱")
        self.assertEqual(r.intent, "phone_open")
        self.assertIn("qq邮箱", self.calls[-1])

        r = self.router.route("把灯光调成彩虹模式")
        self.assertEqual(r.intent, "led_rainbow")
        self.assertIn("rainbow", self.calls[-1])

        r = self.router.route("开灯")
        self.assertEqual(r.intent, "lamp_on")

        r = self.router.route("现在几点了")
        self.assertEqual(r.intent, "time")
        self.assertIn("点", r.speech)

        r = self.router.route("开始刷抖音五分钟")
        self.assertEqual(r.intent, "douyin_start")
        self.assertIn("5分钟", r.speech)

        r = self.router.route("手机返回桌面")
        self.assertEqual(r.intent, "phone_home")

        r = self.router.route("明天天气")
        self.assertEqual(r.intent, "weather")
        self.assertIn("乐清明天", r.speech)

        r = self.router.route("上海后天天气怎么样")
        self.assertEqual(r.intent, "weather")
        self.assertIn("上海后天", r.speech)

        r = self.router.route("打开天气")
        self.assertEqual(r.intent, "phone_open")

        r = self.router.route("帮我做音频测试")
        self.assertEqual(r.intent, "loopback")
        self.assertIn("loopback", self.calls[-1])

        r = self.router.route("静音")
        self.assertEqual(r.intent, "volume_mute")
        self.assertEqual(r.speech, "")

    def test_llm_fallback_and_reset(self) -> None:
        live_router = VoiceSkillRouter(
            omni_host="192.168.31.204",
            dry_run=False,
            runner=lambda c: (0, '{"ok":true}', ""),
            llm_client=self.fake_llm,
        )
        r = live_router.route("为什么铜价和美元指数通常负相关")
        self.assertEqual(r.intent, "llm_chat")
        self.assertTrue(r.handled)
        self.assertNotIn("*", r.speech)
        self.assertEqual(len(self.fake_llm.history), 2)

        r2 = live_router.route("清空对话")
        self.assertEqual(r2.intent, "llm_reset")
        self.assertEqual(len(self.fake_llm.history), 0)

    def test_safety_block_not_bypassed_by_llm(self) -> None:
        for risky in ("帮我发微信给张三", "给我转账一百块", "给这个视频点赞"):
            r = self.router.route(risky)
            self.assertEqual(r.intent, "safety_blocked", f"should block: {risky}")
            self.assertEqual(len(self.fake_llm.asked), 0)

    def test_omni_http_keepalive_reuse(self) -> None:
        import threading
        from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

        hits: list[str] = []
        conn_count = 0

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def setup(self) -> None:
                nonlocal conn_count
                conn_count += 1
                super().setup()

            def do_GET(self) -> None:
                hits.append(self.path)
                body = b'{"ok":true}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args) -> None:
                pass

        srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        try:
            router = VoiceSkillRouter(
                omni_host=f"127.0.0.1:{srv.server_address[1]}",
                dry_run=False,
                llm_client=self.fake_llm,
            )
            rc1, body1, _ = router._omni("lamp", "on", "--duty", "220")
            rc2, body2, _ = router._omni("lamp", "off")
            self.assertEqual((rc1, rc2), (0, 0))
            self.assertIn('"ok":true', body1)
            self.assertIn('"ok":true', body2)
            self.assertEqual(hits, ["/api/lamp?on=1&duty=220", "/api/lamp?on=0"])
            self.assertEqual(conn_count, 1, "两次控制请求应复用同一条 Keep-Alive 连接")
        finally:
            srv.shutdown()
            srv.server_close()

    def test_llm_keepalive_reuse(self) -> None:
        import json
        import threading
        from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

        bodies: list[bytes] = []
        conn_count = 0

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def setup(self) -> None:
                nonlocal conn_count
                conn_count += 1
                super().setup()

            def do_POST(self) -> None:
                n = int(self.headers.get("Content-Length", "0"))
                bodies.append(self.rfile.read(n))
                body = json.dumps({"choices": [{"message": {"content": "好的"}}]}).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args) -> None:
                pass

        srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        try:
            client = OpenAICompatChatClient(
                api_key="test-key",
                base_url=f"http://127.0.0.1:{srv.server_address[1]}/v1/chat/completions",
                model="test-llm",
            )
            self.assertEqual(client.ask("第一句"), "好的")
            self.assertEqual(client.ask("第二句"), "好的")
            self.assertEqual(conn_count, 1, "两次 LLM 请求应复用同一条 Keep-Alive 连接")
            self.assertEqual(len(bodies), 2)
            self.assertEqual(len(client.history), 4)
        finally:
            srv.shutdown()
            srv.server_close()

    def test_http_get_keepalive_reuse(self) -> None:
        import threading
        from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
        from skills import KeepAliveHttpJson

        paths: list[str] = []
        conn_count = 0

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def setup(self) -> None:
                nonlocal conn_count
                conn_count += 1
                super().setup()

            def do_GET(self) -> None:
                paths.append(self.path)
                body = b'{"ok":true}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args) -> None:
                pass

        srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        try:
            cli = KeepAliveHttpJson()
            base = f"http://127.0.0.1:{srv.server_address[1]}"
            self.assertTrue(cli.request_json("GET", base + "/api/status")["ok"])
            self.assertTrue(cli.request_json("GET", base + "/api/time")["ok"])
            self.assertEqual(paths, ["/api/status", "/api/time"])
            self.assertEqual(conn_count, 1, "两次 GET 应复用同一条 Keep-Alive 连接")
        finally:
            srv.shutdown()
            srv.server_close()

    def test_direct_lan_post_keepalive(self) -> None:
        import threading
        from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
        from voice_daemon import DirectLanHttp

        received: list[bytes] = []
        conn_count = 0

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def setup(self) -> None:
                nonlocal conn_count
                conn_count += 1
                super().setup()

            def do_POST(self) -> None:
                n = int(self.headers.get("Content-Length", "0"))
                received.append(self.rfile.read(n))
                body = b'{"ok":true,"bytes_played":4,"stream_gen":1}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args) -> None:
                pass

        srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        try:
            http = DirectLanHttp(f"127.0.0.1:{srv.server_address[1]}")
            for payload in (b"\x01\x02", b"\x03\x04"):
                status, raw = http.post_raw("/api/audio/raw_pcm", payload, timeout=3.0)
                self.assertEqual(status, 200)
                self.assertIn(b'"ok":true', raw)
            self.assertEqual(received, [b"\x01\x02", b"\x03\x04"])
            self.assertEqual(conn_count, 1, "分段 PCM POST 应复用同一条 Keep-Alive 连接")
        finally:
            srv.shutdown()
            srv.server_close()

    def test_stream_sentence_split_and_wav_extract(self) -> None:
        import struct
        from voice_daemon import extract_wav_pcm, split_sentences_for_stream

        self.assertEqual(split_sentences_for_stream("你好"), ["你好"])
        segs = split_sentences_for_stream("今天天气非常不错，适合出去走走。明天可能会下雨，记得带伞！")
        self.assertEqual(segs, ["今天天气非常不错，适合出去走走。", "明天可能会下雨，记得带伞！"])

        wav = (
            b"RIFF" + b"\0\0\0\0" + b"WAVE"
            + b"fmt " + struct.pack("<I", 16) + b"\0" * 16
            + b"FLLR" + struct.pack("<I", 4) + b"\1\2\3\4"
            + b"data" + struct.pack("<I", 6) + bytes([0x11, 0x22, 0x33, 0x44, 0x55, 0x66])
        )
        self.assertEqual(extract_wav_pcm(wav), bytes([0x11, 0x22, 0x33, 0x44, 0x55, 0x66]))

    def test_speech_stream_pipeline(self) -> None:
        import voice_daemon as vd

        calls: list[tuple[str, bytes]] = []

        class FakeSpeakHttp:
            def post_raw(self, path: str, body: bytes, timeout: float = 35.0):
                calls.append((path, body))
                return 200, b'{"ok":true,"stream_gen":7,"aborted":false}'

        orig_synth = vd.synth_pcm16
        vd.synth_pcm16 = lambda text, voice="": b"PCM:" + text.encode("utf-8")
        try:
            daemon = vd.LocalVoiceDaemon(host="127.0.0.1:1", model_path="/nonexistent", enable_llm=False)
            daemon._speak_http = FakeSpeakHttp()
            ok = daemon._speak_sync("今天天气非常不错，适合出去走走。明天可能会下雨，记得带伞！")
            self.assertTrue(ok)
            self.assertEqual(
                [c[0] for c in calls],
                ["/api/audio/raw_pcm", "/api/audio/raw_pcm?append=1&gen=7"],
            )
            self.assertTrue(calls[0][1].startswith(b"PCM:"))
            self.assertEqual(daemon._speak_pending, 0)
        finally:
            vd.synth_pcm16 = orig_synth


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
        runner_cmds: list[list[str]] = []

        def fake_runner(cmd: list[str]) -> tuple[int, str, str]:
            runner_cmds.append(list(cmd))
            return 0, '{"ok":true}', ""

        router = VoiceSkillRouter(
            omni_host="192.168.31.204",
            dry_run=True,
            runner=fake_runner,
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
        self.assertEqual(runner_cmds[-1], ["phone-turbo", "open", "com.netease.my"])
        self.assertTrue(any(p.startswith("/start?task=shimen_renwu") for p in seen))
        self.assertIn("/status", seen)
        self.assertIn("/stop", seen)


    def test_default_omni_host_env(self) -> None:
        import os
        from skills import default_omni_host

        old = os.environ.get("ESP32_OMNI_HOST")
        os.environ["ESP32_OMNI_HOST"] = "http://192.168.2.121/"
        try:
            self.assertEqual(default_omni_host(), "192.168.2.121")
        finally:
            if old is None:
                os.environ.pop("ESP32_OMNI_HOST", None)
            else:
                os.environ["ESP32_OMNI_HOST"] = old


if __name__ == "__main__":
    unittest.main()
