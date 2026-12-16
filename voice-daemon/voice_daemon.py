#!/usr/bin/env python3
"""
voice_daemon.py — 本地化桌面语音交互守护进程（v1.1：PTT 按住说话 + 动态静音自动停录 + AI 自由对话）

交互模式：
1. F4 按住说话（最推荐）：按住 ESP32 的 TOUCH 键说话，松开立刻自动结束并拉回精准时长 WAV 转写执行；
2. F2 自动静音停录：双击 BOOT 键开始说话（最长 8 秒，说完静默 ~0.9 秒自动提前结束，无需傻等）；
3. F17 开放式多轮 AI 对话：本地手机/硬件/天气/报时指令零延迟执行，其余自由问题自动转交大模型口语回复。
"""

from __future__ import annotations

import argparse
import http.client
import json
import math
import os
import queue
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import urllib.parse
import wave
from pathlib import Path

from skills import VoiceSkillRouter, clean_transcript, default_omni_host

ROOT_DIR = Path(__file__).resolve().parent.parent
DEFAULT_MODEL_DIR = ROOT_DIR / "models" / "whisper-small-mlx"
LOG_FILE = Path(__file__).resolve().parent / "voice.log"

INITIAL_PROMPT = (
    "以下是简体中文智能语音助手与手机控制指令："
    "今天天气、明天天气、温州乐清天气、打开微信、打开QQ邮箱、打开抖音、刷抖音5分钟、停止刷抖音、"
    "返回桌面、手机状态、重连手机、开灯、关灯、彩虹灯、声控灯、静音、音量调到八十、音频测试、清空对话、现在几点了、帮助。"
)

RUNNING = True


def _handle_stop(signum: int, _frame: object) -> None:
    global RUNNING
    RUNNING = False


def split_sentences_for_stream(text: str) -> list[str]:
    """按中英文句末标点切分较长文本（与 Go 端一致），实现首句亚秒开声、后续无缝续播。"""
    text = (text or "").strip()
    if not text:
        return []
    if len(text) <= 22:
        return [text]
    out: list[str] = []
    cur = ""
    for ch in text:
        cur += ch
        if ch in "。！？；!?\n" and len(cur) >= 8:
            seg = cur.strip()
            if seg:
                out.append(seg)
            cur = ""
    tail = cur.strip()
    if tail:
        if len(tail) < 6 and out:
            out[-1] += tail
        else:
            out.append(tail)
    return out or [text]


def extract_wav_pcm(wav: bytes) -> bytes:
    """定位标准 WAV 的 data chunk（跳过 FLLR 等附加块）。"""
    if len(wav) < 44 or wav[:4] != b"RIFF":
        return b""
    pos = 12
    while pos + 8 <= len(wav):
        cid = wav[pos:pos + 4]
        size = int.from_bytes(wav[pos + 4:pos + 8], "little")
        pos += 8
        if cid == b"data":
            return wav[pos:min(len(wav), pos + size)]
        pos += size + (size & 1)
    return wav[44:]


def synth_pcm16(text: str, voice: str = "") -> bytes:
    """用 macOS say + afconvert 合成 16 kHz 16-bit mono PCM。"""
    with tempfile.TemporaryDirectory(prefix="esp32-tts-") as td:
        aiff_path = os.path.join(td, "tts.aiff")
        wav_path = os.path.join(td, "tts.wav")
        say_cmd = ["say", "-o", aiff_path]
        if voice:
            say_cmd += ["-v", voice]
        say_cmd.append(text)
        p = subprocess.run(say_cmd, capture_output=True, timeout=20.0)
        if p.returncode != 0:
            raise RuntimeError(f"say 合成失败: {p.stderr.decode(errors='replace').strip()}")
        p2 = subprocess.run(
            ["afconvert", "-f", "WAVE", "-d", "LEI16@16000", "-c", "1", aiff_path, wav_path],
            capture_output=True, timeout=20.0,
        )
        if p2.returncode != 0:
            raise RuntimeError(f"afconvert 转码失败: {p2.stderr.decode(errors='replace').strip()}")
        wav = Path(wav_path).read_bytes()
    pcm = extract_wav_pcm(wav)
    if len(pcm) < 2:
        raise RuntimeError("WAV 中未找到有效 PCM 数据块")
    return pcm


class DirectLanHttp:
    """线程安全 HTTP/1.1 Keep-Alive 局域网直连客户端（免疫 Clash 代理，TCP_NODELAY 零重复握手）。"""

    def __init__(self, host: str) -> None:
        raw = host.replace("http://", "").replace("https://", "").rstrip("/")
        if ":" in raw:
            h, p = raw.rsplit(":", 1)
            self.host, self.port = h, int(p)
        else:
            self.host, self.port = raw, 80
        self._lock = threading.Lock()
        self._conn: http.client.HTTPConnection | None = None

    def _reset(self) -> None:
        if self._conn is not None:
            try:
                self._conn.close()
            except Exception:
                pass
            self._conn = None

    def _ensure_conn(self, timeout: float) -> http.client.HTTPConnection:
        if self._conn is None:
            self._conn = http.client.HTTPConnection(self.host, self.port, timeout=timeout)
        else:
            self._conn.timeout = timeout
            if self._conn.sock is not None:
                self._conn.sock.settimeout(timeout)
        return self._conn

    def request_raw(self, path: str, timeout: float = 4.0) -> tuple[int, bytes]:
        with self._lock:
            last_err: Exception | None = None
            for _ in range(2):
                try:
                    conn = self._ensure_conn(timeout)
                    conn.request("GET", path, headers={"Connection": "keep-alive"})
                    if conn.sock is not None:
                        try:
                            conn.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                        except OSError:
                            pass
                    resp = conn.getresponse()
                    data = resp.read()
                    if resp.will_close:
                        self._reset()
                    return resp.status, data
                except Exception as e:
                    last_err = e
                    self._reset()
            raise RuntimeError(f"ESP32 直连失败 ({path}): {last_err}")

    def get_json(self, path: str, timeout: float = 4.0) -> dict:
        _, data = self.request_raw(path, timeout=timeout)
        return json.loads(data.decode("utf-8", errors="replace"))

    def post_raw(self, path: str, body: bytes, timeout: float = 35.0) -> tuple[int, bytes]:
        with self._lock:
            last_err: Exception | None = None
            for _ in range(2):
                try:
                    conn = self._ensure_conn(timeout)
                    conn.request("POST", path, body=body, headers={
                        "Connection": "keep-alive",
                        "Content-Type": "application/octet-stream",
                    })
                    if conn.sock is not None:
                        try:
                            conn.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                        except OSError:
                            pass
                    resp = conn.getresponse()
                    data = resp.read()
                    if resp.will_close:
                        self._reset()
                    return resp.status, data
                except Exception as e:
                    last_err = e
                    self._reset()
            raise RuntimeError(f"ESP32 直连失败 ({path}): {last_err}")

    def download_file(self, path: str, out_path: str, timeout: float = 20.0) -> tuple[bool, str]:
        try:
            status, data = self.request_raw(path, timeout=timeout)
            if status != 200 or len(data) < 44 or data[:4] != b"RIFF":
                return False, f"HTTP {status}: {data[:120]!r}"
            Path(out_path).write_bytes(data)
            return True, ""
        except Exception as e:
            return False, str(e)


class LocalVoiceDaemon:
    def __init__(
        self,
        host: str,
        model_path: str,
        record_sec: float = 8.0,
        auto_stop: bool = True,
        silence_ms: int = 900,
        vad_trigger: bool = False,
        vad_db: float = -26.0,
        min_rms: float = 65.0,
        phone_bin: str = "phone-turbo",
        enable_llm: bool = True,
    ) -> None:
        self.host = host
        self.model_path = model_path
        self.record_sec = record_sec
        self.auto_stop = auto_stop
        self.silence_ms = silence_ms
        self.vad_trigger = vad_trigger
        self.vad_db = vad_db
        self.min_rms = min_rms
        self.phone_bin = phone_bin

        self.http = DirectLanHttp(host)
        self.router = VoiceSkillRouter(omni_host=host, phone_bin=phone_bin, enable_llm=enable_llm)
        self._mlx_whisper = None
        self._dash_return_at: float = 0.0

        # 常驻播报线程 + 独立 Keep-Alive 直连（不阻塞主轮询连接，免每轮 fork phone-turbo 子进程）
        self._speak_http = DirectLanHttp(host)
        self._speak_lock = threading.Lock()
        self._speak_seq = 0
        self._speak_pending = 0
        self._speak_queue: queue.Queue = queue.Queue(maxsize=8)
        self._speak_thread = threading.Thread(target=self._speak_worker_loop, name="voice-speak", daemon=True)
        self._speak_thread.start()

    def _speech_active(self) -> bool:
        with self._speak_lock:
            return self._speak_pending > 0

    def _cancel_speaking(self) -> None:
        """使当前及排队中的播报任务失效，并通知 ESP32 瞬时硬打断。"""
        with self._speak_lock:
            self._speak_seq += 1
        while True:
            try:
                self._speak_queue.get_nowait()
            except queue.Empty:
                break
            with self._speak_lock:
                self._speak_pending = max(0, self._speak_pending - 1)
        self._omni("stop-audio")

    def _enqueue_speech(self, text: str, voice: str = "") -> None:
        with self._speak_lock:
            self._speak_seq += 1
            seq = self._speak_seq
            self._speak_pending += 1
        try:
            self._speak_queue.put_nowait((seq, text, voice))
        except queue.Full:
            with self._speak_lock:
                self._speak_pending = max(0, self._speak_pending - 1)

    def _speak_worker_loop(self) -> None:
        while True:
            seq, text, voice = self._speak_queue.get()
            try:
                if seq == self._speak_seq:
                    self._stream_speak_job(seq, text, voice)
            except Exception as e:
                print(f"[WARN] 播报直连推送失败: {e}", flush=True)
            finally:
                with self._speak_lock:
                    self._speak_pending = max(0, self._speak_pending - 1)

    def _stream_speak_job(self, seq: int, text: str, voice: str = "") -> bool:
        """逐句 say 合成 + 独立长连接 POST 原始 PCM 到 ESP32 环形缓冲（首句即发声、可随时打断）。"""
        started = False
        stream_gen = 0
        played_any = False
        for seg in split_sentences_for_stream(text):
            if seq != self._speak_seq:
                return played_any
            try:
                pcm = synth_pcm16(seg, voice)
            except Exception as e:
                print(f"[WARN] 语音合成失败，跳过该句: {e}", flush=True)
                continue
            path = "/api/audio/raw_pcm" if not started else f"/api/audio/raw_pcm?append=1&gen={stream_gen}"
            try:
                status, raw = self._speak_http.post_raw(path, pcm, timeout=35.0)
            except Exception as e:
                print(f"[WARN] 推送语音至 ESP32 失败: {e}", flush=True)
                return played_any
            jr: dict = {}
            try:
                jr = json.loads(raw.decode("utf-8", errors="replace"))
            except Exception:
                pass
            if not started and isinstance(jr.get("stream_gen"), int):
                stream_gen = jr["stream_gen"]
            if status != 200 or jr.get("aborted"):
                return played_any
            started = True
            played_any = True
        return played_any

    def _speak_sync(self, text: str, voice: str = "") -> bool:
        with self._speak_lock:
            self._speak_seq += 1
            seq = self._speak_seq
        return self._stream_speak_job(seq, text, voice)

    def load_model(self) -> int:
        """启动时常驻加载离线 Whisper 模型至 Apple Silicon 统一内存。"""
        import mlx_whisper

        self._mlx_whisper = mlx_whisper
        t0 = time.perf_counter()
        tmp_wav = "/tmp/voice_daemon_warmup.wav"
        with wave.open(tmp_wav, "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(16000)
            w.writeframes(b"\x00\x00" * 4000)
        try:
            self._mlx_whisper.transcribe(
                tmp_wav,
                path_or_hf_repo=self.model_path,
                language="zh",
                initial_prompt=INITIAL_PROMPT,
            )
        finally:
            Path(tmp_wav).unlink(missing_ok=True)
        return int((time.perf_counter() - t0) * 1000)

    def _omni(self, *args: str) -> None:
        """优先经复用 HTTP/1.1 Keep-Alive 直连控制 ESP32（~5ms，免每次 fork 子进程），仅 speak 走 Go 流式流水线。"""
        if not args:
            return
        cmd = args[0]
        try:
            if cmd == "stop-audio":
                self.http.get_json("/api/audio/stop", timeout=3.0)
                return
            if cmd == "oled":
                q: dict[str, str] = {}
                i = 1
                while i + 1 < len(args):
                    k, v = args[i].lstrip("-"), args[i + 1]
                    q[k] = v
                    i += 2
                self.http.get_json("/api/oled?" + urllib.parse.urlencode(q), timeout=3.0)
                return
            if cmd == "led" and len(args) >= 2:
                q = {"mode": args[1]}
                i = 2
                while i + 1 < len(args):
                    k = args[i].lstrip("-").replace("-", "_")
                    q[k] = args[i + 1]
                    i += 2
                self.http.get_json("/api/led?" + urllib.parse.urlencode(q), timeout=3.0)
                return
            if cmd == "tone" and len(args) >= 2:
                self.http.get_json("/api/audio/tone?" + urllib.parse.urlencode({"preset": args[1]}), timeout=4.0)
                return
        except Exception:
            pass
        subprocess.run([self.phone_bin, "omni", "--host", self.host, *args], capture_output=True, text=True, timeout=35.0)

    def _append_log(self, entry: dict) -> None:
        entry["ts"] = time.strftime("%Y-%m-%d %H:%M:%S")
        with LOG_FILE.open("a", encoding="utf-8") as f:
            f.write(json.dumps(entry, ensure_ascii=False) + "\n")

    def _wav_rms(self, wav_path: str) -> tuple[float, int, float]:
        with wave.open(wav_path, "rb") as w:
            nframes = w.getnframes()
            sr = w.getframerate() or 16000
            raw = w.readframes(nframes)
        if len(raw) < 4:
            return 0.0, 0, 0.0
        samples = struct.unpack(f"<{len(raw)//2}h", raw)
        rms = math.sqrt(sum(s * s for s in samples) / len(samples))
        peak = max(abs(s) for s in samples)
        return rms, peak, round(nframes / sr, 2)

    def transcribe_wav(self, wav_path: str) -> tuple[str, int]:
        assert self._mlx_whisper is not None
        t0 = time.perf_counter()
        res = self._mlx_whisper.transcribe(
            wav_path,
            path_or_hf_repo=self.model_path,
            language="zh",
            initial_prompt=INITIAL_PROMPT,
            condition_on_previous_text=False,
        )
        ms = int((time.perf_counter() - t0) * 1000)
        return (res.get("text") or "").strip(), ms

    def run_one_turn(
        self,
        trigger_source: str = "manual",
        simulate_text: str = "",
        from_ptt: bool = False,
    ) -> dict:
        """执行完整一轮交互：支持 PTT 预录拉取、F2 动态静音自动停录或模拟输入。"""
        t_all = time.perf_counter()
        wav_path = "/tmp/esp32_voice_turn.wav"
        rec_dur_s = 0.0

        if simulate_text:
            raw_text = simulate_text
            stt_ms = 0
            rms, peak = 999.0, 12000
        else:
            if from_ptt:
                # F4: TOUCH 松手已完成录音，走复用 Keep-Alive TCP 直拉 PSRAM WAV（零 fork）
                ok, err = self.http.download_file("/api/audio/ptt_wav", wav_path, timeout=15.0)
            else:
                # F2: 进入聆听态（若由片上 WakeNet9 唤醒则不再重复响叮声，直接开始自动静音停录）
                if not trigger_source.startswith("wakenet:"):
                    self._cancel_speaking()
                    self._omni("led", "breathe", "--r", "0", "--g", "255", "--b", "80", "--brightness", "48", "--speed-ms", "700")
                    mode_hint = f"说完自动停(<={self.record_sec:.0f}秒)" if self.auto_stop else f"请说话({self.record_sec:.0f}秒)"
                    self._omni("oled", "--emotion", "listening", "--title", "小胖在听", "--l1", mode_hint)
                    self._omni("tone", "notify")

                q = {"sec": f"{self.record_sec:.1f}"}
                if self.auto_stop:
                    q["auto_stop"] = "1"
                    q["silence_ms"] = str(self.silence_ms)
                ok, err = self.http.download_file(
                    "/api/audio/record?" + urllib.parse.urlencode(q),
                    wav_path,
                    timeout=self.record_sec + 14.0,
                )

            if not ok:
                self._omni("led", "breathe", "--r", "0", "--g", "180", "--b", "255", "--brightness", "36")
                return {"ok": False, "error": f"录音失败: {err}"}

            rms, peak, rec_dur_s = self._wav_rms(wav_path)
            if rms < self.min_rms and peak < 900:
                self._omni("oled", "--emotion", "confused", "--title", "没听清", "--l1", "环境过静 请重试")
                self._omni("tone", "error")
                time.sleep(1.0)
                self._omni("oled", "--dashboard", "1")
                self._omni("led", "breathe", "--r", "0", "--g", "180", "--b", "255", "--brightness", "36")
                out = {"ok": True, "trigger": trigger_source, "intent": "silence", "rms": round(rms, 1), "peak": peak, "rec_s": rec_dur_s}
                self._append_log(out)
                return out

            self._omni("led", "solid", "--r", "255", "--g", "180", "--b", "0", "--brightness", "42")
            self._omni("oled", "--emotion", "thinking", "--title", "思考中...", "--l1", f"离线转写 {rec_dur_s:.1f}秒")
            raw_text, stt_ms = self.transcribe_wav(wav_path)

        cleaned = clean_transcript(raw_text)
        res = self.router.route(cleaned)

        # F9 + F10: 显示中文标题 + 自动滚动中文正文 + 对应动态 Emoji 表情
        emo = res.emotion or "happy"
        body = res.oled_l1 or res.speech or res.intent
        if res.oled_l2:
            body = f"{body} {res.oled_l2}"
        self._omni("oled", "--emotion", emo, "--title", res.oled_title, "--l1", body)
        self._omni("led", "breathe", "--r", "0", "--g", "180", "--b", "255", "--brightness", "36")

        # F3 + F5: 异步流式推送播报（常驻直连线程非阻塞推送，允许播报期间随时按住 TOUCH 或按 BOOT 硬打断！）
        if res.speech:
            if simulate_text or trigger_source == "once":
                self._speak_sync(res.speech)
            else:
                self._cancel_speaking()
                self._enqueue_speech(res.speech)

        # 设延迟切回仪表盘时间，避免播报未完或长字幕未滚完就被覆盖
        if res.intent != "dashboard":
            self._dash_return_at = time.monotonic() + (4.5 if res.intent in ("weather", "time") else 3.0)

        total_ms = int((time.perf_counter() - t_all) * 1000)
        record = {
            "ok": True,
            "trigger": trigger_source,
            "raw_text": raw_text,
            "cleaned": cleaned,
            "intent": res.intent,
            "handled": res.handled,
            "speech": res.speech,
            "rec_s": rec_dur_s,
            "stt_ms": stt_ms,
            "total_ms": total_ms,
            "rms": round(rms, 1),
            "peak": peak,
        }
        self._append_log(record)
        print(f"[VOICE] ({trigger_source}) rec={rec_dur_s}s stt={stt_ms}ms | heard={raw_text!r} -> [{res.intent}] {res.speech}", flush=True)
        return record

    def serve_forever(self) -> int:
        print(f"[BOOT] 正在加载本地离线语音模型: {self.model_path} ...", flush=True)
        load_ms = self.load_model()
        llm_state = f"ON ({self.router.llm.model})" if (self.router.enable_llm and self.router.llm.enabled) else "OFF"
        print(f"[OK] mlx_whisper 常驻加载完成 ({load_ms}ms) | ESP32={self.host} | AI对话={llm_state}", flush=True)

        try:
            self.http.get_json("/api/events?clear=1", timeout=3.0)
            self._omni("oled", "--emotion", "happy", "--title", "语音助手就绪", "--l1", "按住触摸键说话 随时可打断")
            self._omni("tone", "success")
            self._dash_return_at = time.monotonic() + 3.5
        except Exception as e:
            print(f"[WARN] 初始化提示失败（将继续监听重连）: {e}", flush=True)

        print(
            f"[READY] 桌面语音守护进程 v1.2 运行中：按住 TOUCH 说话松开发送 | 双击 BOOT 自动停录 | 播报中随时按键硬打断 | AI兜底={llm_state}",
            flush=True,
        )

        last_vad_check = 0.0
        vad_cooldown_until = 0.0

        while RUNNING:
            try:
                ev_resp = self.http.get_json("/api/events?clear=1", timeout=2.5)
                events = ev_resp.get("events") or []
                is_playing = bool(ev_resp.get("playing", False))
                ptt_ev = None
                aborted_ev = False
                triggered = ""
                for ev in events:
                    btn = ev.get("button", "")
                    act = ev.get("action", "")
                    if btn == "boot" and act == "abort_speaking":
                        aborted_ev = True
                    elif btn == "wakenet" and act == "wake_word_detected":
                        triggered = "wakenet:你好小智"
                        break
                    elif btn == "touch" and act == "ptt_ready":
                        ptt_ev = ev
                        break
                    elif (btn == "touch" and act in ("long_press", "double_click")) or (
                        btn == "boot" and act in ("double_click", "long_press")
                    ):
                        triggered = f"{btn}:{act}"
                        break
                if aborted_ev:
                    self._cancel_speaking()
                    self._dash_return_at = time.monotonic() + 1.5
                if ptt_ev is not None:
                    self._cancel_speaking()
                    dur_ms = int(ptt_ev.get("duration_ms", 0))
                    self.run_one_turn(trigger_source=f"touch:ptt({dur_ms}ms)", from_ptt=True)
                    vad_cooldown_until = time.monotonic() + 1.5
                    continue
                if triggered:
                    self._cancel_speaking()
                    self.run_one_turn(trigger_source=triggered, from_ptt=False)
                    vad_cooldown_until = time.monotonic() + 2.0
                    continue

                # 播报结束后延迟切回中文图形仪表盘（播报中保持动态表情和中文滚动字幕）
                now = time.monotonic()
                speech_active = is_playing or self._speech_active()
                if speech_active:
                    if self._dash_return_at > 0:
                        self._dash_return_at = max(self._dash_return_at, now + 2.5)
                elif self._dash_return_at > 0 and now >= self._dash_return_at:
                    self._dash_return_at = 0.0
                    self._omni("oled", "--dashboard", "1")

                if self.vad_trigger and not is_playing and now >= vad_cooldown_until and (now - last_vad_check >= 0.4):
                    last_vad_check = now
                    mic = self.http.get_json("/api/audio/mic", timeout=2.0)
                    if mic.get("ok") and float(mic.get("db", -90.0)) >= self.vad_db:
                        self.run_one_turn(trigger_source=f"vad:{mic['db']}dB", from_ptt=False)
                        vad_cooldown_until = time.monotonic() + 2.5
                        continue

            except Exception as e:
                print(f"[WARN] 轮询 ESP32 暂时异常: {e}", flush=True)
                time.sleep(1.2)
                continue

            # 自适应轮询间隔：播报/按键响应期 30ms 高频抢占，空闲期 90ms 省资源
            time.sleep(0.03 if speech_active else 0.09)

        self.router.stop_douyin()
        print("[STOP] 桌面语音交互守护进程已优雅退出。", flush=True)
        return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="ESP32-Omni 本地离线桌面语音交互守护进程 v1.1")
    parser.add_argument("--host", default=default_omni_host(),
                        help="ESP32-Omni 局域网 IP/主机（默认读取 ESP32_OMNI_HOST 或 phone-turbo 已保存地址）")
    parser.add_argument("--model", default=str(DEFAULT_MODEL_DIR), help="本地离线 Whisper 模型目录")
    parser.add_argument("--record-sec", type=float, default=8.0, help="双击触发最大录音秒数（默认 8.0，配合自动停录）")
    parser.add_argument("--no-auto-stop", action="store_true", help="关闭动态静音自动停录，退回固定时长")
    parser.add_argument("--silence-ms", type=int, default=900, help="说完后判定结束的静音毫秒数（默认 900）")
    parser.add_argument("--vad-trigger", action="store_true", help="同时开启声控自动唤醒")
    parser.add_argument("--vad-db", type=float, default=-26.0, help="声控自动唤醒分贝阈值")
    parser.add_argument("--no-llm", action="store_true", help="关闭开放式 AI 对话兜底")
    parser.add_argument("--once", action="store_true", help="立即执行单轮真实录音+识别+执行+播报后退出")
    parser.add_argument("--simulate", default="", help="跳过录音，直接模拟一条中文语音文本执行全链路并语音播报")
    args = parser.parse_args()

    signal.signal(signal.SIGTERM, _handle_stop)
    signal.signal(signal.SIGINT, _handle_stop)

    daemon = LocalVoiceDaemon(
        host=args.host,
        model_path=args.model,
        record_sec=args.record_sec,
        auto_stop=not args.no_auto_stop,
        silence_ms=args.silence_ms,
        vad_trigger=args.vad_trigger,
        vad_db=args.vad_db,
        enable_llm=not args.no_llm,
    )

    if args.simulate:
        res = daemon.run_one_turn(trigger_source="simulate", simulate_text=args.simulate)
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0 if res.get("ok") else 1

    if args.once:
        load_ms = daemon.load_model()
        print(f"[OK] 模型加载完成 ({load_ms}ms)，开始单轮实机语音交互...", flush=True)
        res = daemon.run_one_turn(trigger_source="once")
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0 if res.get("ok") else 1

    return daemon.serve_forever()


if __name__ == "__main__":
    raise SystemExit(main())
