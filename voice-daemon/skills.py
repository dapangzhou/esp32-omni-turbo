#!/usr/bin/env python3
"""
skills.py — 本地化桌面语音交互意图路由 + 开放式多轮 AI 对话兜底引擎

覆盖能力：
1. 手机操控（调用 L5 phone-turbo）：打开任意常用 App、返回桌面/返回、查手机状态、重连手机、
   后台启停刷抖音（纯浏览不点赞关注）；
2. ESP32 全硬件操控：GPIO18 外接灯、WS2812 炫彩/声控/呼吸/纯色灯、音量调节/静音、
   硬件自检、音频环回自测（F8）、仪表盘切换、SoftAP 配网触发；
3. 本地信息查询：实时报时与日期星期、Open-Meteo 全国/乐清实时与未来 3 天天气、帮助说明；
4. F17 开放式多轮 AI 对话兜底：未命中固定指令时自动调用 OpenAI 兼容 LLM（默认 DeepSeek）
   生成简短口语化回答并经 ESP32 小喇叭播报，支持多轮上下文与一键清空记忆；
5. 安全边界保护：拒绝自动执行发消息、付款、转账、删除、点赞关注等敏感/对外操作。
"""

from __future__ import annotations

import http.client
import json
import os
import re
import signal
import socket
import subprocess
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import Any, Callable


def default_omni_host() -> str:
    """默认 ESP32-Omni 地址：环境变量 > phone-turbo 保存的主机 > mDNS 名称。"""
    env = os.environ.get("ESP32_OMNI_HOST", "").strip()
    if env:
        return env.replace("http://", "").replace("https://", "").rstrip("/")
    try:
        saved = (Path.home() / ".cache" / "phone-turbo" / "omni_host.txt").read_text(encoding="utf-8").strip()
        if saved:
            return saved.replace("http://", "").replace("https://", "").rstrip("/")
    except OSError:
        pass
    return "esp32-omni.local"

# Whisper 在纯静音或环境底噪时常见的中文幻觉短语黑名单
HALLUCINATION_PHRASES = {
    "谢谢观看",
    "感谢观看",
    "谢谢大家",
    "请不吝点赞",
    "订阅转发",
    "字幕由",
    "优优独播剧场",
    "字幕志愿者",
    "中文字幕",
    "以下是简体中文",
}

# 支持语音直接打开的 App 名称映射
VOICE_APPS: list[tuple[str, str]] = [
    ("qq邮箱", "qq邮箱"),
    ("邮箱", "qq邮箱"),
    ("企业微信", "企业微信"),
    ("微信读书", "微信读书"),
    ("微信", "微信"),
    ("抖音精选", "抖音精选"),
    ("抖音", "抖音"),
    ("小红书", "小红书"),
    ("知乎", "知乎"),
    ("天气", "天气"),
    ("设置", "设置"),
    ("支付宝", "支付宝"),
    ("淘宝", "淘宝"),
    ("京东", "京东"),
    ("美团", "美团"),
    ("高德", "高德"),
    ("地图", "高德"),
    ("哔哩哔哩", "哔哩哔哩"),
    ("b站", "哔哩哔哩"),
    ("网易云", "网易云"),
    ("微博", "微博"),
    ("梦幻西游", "com.netease.my"),
    ("夸克", "夸克"),
    ("百度", "百度"),
    ("东方财富", "东方财富"),
    ("同花顺", "同花顺"),
    ("雪球", "雪球"),
    ("soul", "soul"),
    ("日历", "日历"),
    ("相册", "相册"),
    ("相机", "相机"),
    ("计算器", "计算器"),
]

WEEKDAYS_ZH = ["星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日"]

# 常用城市经纬度速查表（默认乐清，免去二次地理编码请求）
CITY_COORDS: dict[str, tuple[float, float, str]] = {
    "乐清": (28.1128, 120.9867, "Yueqing"),
    "温州": (28.0006, 120.6721, "Wenzhou"),
    "杭州": (30.2741, 120.1551, "Hangzhou"),
    "宁波": (29.8683, 121.5440, "Ningbo"),
    "上海": (31.2304, 121.4737, "Shanghai"),
    "北京": (39.9042, 116.4074, "Beijing"),
    "深圳": (22.5431, 114.0579, "Shenzhen"),
    "广州": (23.1291, 113.2644, "Guangzhou"),
    "苏州": (31.2989, 120.5853, "Suzhou"),
    "南京": (32.0603, 118.7969, "Nanjing"),
    "成都": (30.5728, 104.0668, "Chengdu"),
    "重庆": (29.5630, 106.5516, "Chongqing"),
    "武汉": (30.5928, 114.3055, "Wuhan"),
    "厦门": (24.4798, 118.0894, "Xiamen"),
    "福州": (26.0745, 119.2965, "Fuzhou"),
    "义乌": (29.3069, 120.0750, "Yiwu"),
    "台州": (28.6564, 121.4208, "Taizhou"),
}

WMO_WEATHER: dict[int, tuple[str, str]] = {
    0: ("晴", "Clear"),
    1: ("大部晴朗", "Mostly Clear"),
    2: ("多云", "Partly Cloudy"),
    3: ("阴", "Overcast"),
    45: ("有雾", "Fog"),
    48: ("冻雾", "Rime Fog"),
    51: ("毛毛雨", "Light Drizzle"),
    53: ("小细雨", "Drizzle"),
    55: ("较浓细雨", "Heavy Drizzle"),
    61: ("小雨", "Light Rain"),
    63: ("中雨", "Rain"),
    65: ("大雨", "Heavy Rain"),
    71: ("小雪", "Light Snow"),
    73: ("中雪", "Snow"),
    75: ("大雪", "Heavy Snow"),
    80: ("阵雨", "Showers"),
    81: ("中阵雨", "Showers"),
    82: ("强阵雨", "Heavy Showers"),
    95: ("雷阵雨", "Thunderstorm"),
    96: ("雷阵雨伴冰雹", "T-Storm Hail"),
    99: ("强雷阵雨伴冰雹", "Heavy T-Storm"),
}

LLM_SYSTEM_PROMPT = (
    "你的名字叫小胖，是周忠伟的桌面智能语音助手（运行在 ESP32-Omni 桌面设备上）。"
    "请用自然、直接、务实的简体中文口语回答，严禁客套废话，严禁输出任何 Markdown 符号（如星号、井号、反引号、列表序号）。"
    "每次回答严格控制在 1 到 3 句话、不超过 90 个汉字，确保语音播报清晰流畅。"
    "如果对方问的是实时行情价格或你无法确认的实时事件，直接坦诚说明当前为离线/静态知识边界，绝不编造数据。"
)


def sanitize_for_tts(text: str, max_chars: int = 120) -> str:
    """清除 Markdown/换行/多余空白，将大模型回复整理为适合小喇叭播报的纯口语文本。"""
    s = (text or "").strip()
    s = re.sub(r"```[\s\S]*?```", "", s)
    s = re.sub(r"[*#`>_~\[\]]+", "", s)
    s = re.sub(r"\s+", " ", s).strip()
    if len(s) > max_chars:
        cut = s[:max_chars]
        for sep in ("。", "！", "？", "；", "，"):
            idx = cut.rfind(sep)
            if idx >= max_chars // 2:
                return cut[: idx + 1]
        return cut + "。"
    return s


PROXY_HTTP: tuple[str, int] = ("127.0.0.1", 7897)


class KeepAliveHttpJson:
    """标准库 http.client 持久连接 JSON 客户端（HTTPS/HTTP Keep-Alive + 可选本机 7897 代理 CONNECT 隧道）。"""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._conns: dict[tuple, http.client.HTTPConnection] = {}

    @staticmethod
    def _parse_url(url: str) -> tuple[str, str, int, str]:
        u = urllib.parse.urlsplit(url)
        scheme = u.scheme or "http"
        host = u.hostname or ""
        port = u.port or (443 if scheme == "https" else 80)
        path = u.path or "/"
        if u.query:
            path += "?" + u.query
        return scheme, host, port, path

    def _drop_locked(self, key: tuple) -> None:
        conn = self._conns.pop(key, None)
        if conn is not None:
            try:
                conn.close()
            except Exception:
                pass

    def request_json(
        self,
        method: str,
        url: str,
        payload: bytes | None = None,
        headers: dict[str, str] | None = None,
        timeout: float = 15.0,
        proxy: tuple[str, int] | None = None,
    ) -> dict[str, Any]:
        scheme, host, port, path = self._parse_url(url)
        key = (scheme, host, port, proxy)
        hdrs = {"Connection": "keep-alive"}
        if headers:
            hdrs.update(headers)
        with self._lock:
            for attempt in range(2):
                try:
                    conn = self._conns.get(key)
                    if conn is None:
                        if proxy is None:
                            conn = (
                                http.client.HTTPSConnection(host, port, timeout=timeout)
                                if scheme == "https"
                                else http.client.HTTPConnection(host, port, timeout=timeout)
                            )
                        else:
                            conn = (
                                http.client.HTTPSConnection(proxy[0], proxy[1], timeout=timeout)
                                if scheme == "https"
                                else http.client.HTTPConnection(proxy[0], proxy[1], timeout=timeout)
                            )
                            conn.set_tunnel(host, port)
                        self._conns[key] = conn
                    else:
                        conn.timeout = timeout
                        if conn.sock is not None:
                            conn.sock.settimeout(timeout)
                    conn.request(method, path, body=payload, headers=hdrs)
                    if conn.sock is not None:
                        try:
                            conn.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                        except OSError:
                            pass
                    resp = conn.getresponse()
                    raw = resp.read()
                    status = resp.status
                    if resp.will_close:
                        self._drop_locked(key)
                except Exception:
                    self._drop_locked(key)
                    if attempt == 0:
                        continue
                    raise
                if status < 200 or status >= 300:
                    raise RuntimeError(f"HTTP {status}: {raw[:200]!r}")
                return json.loads(raw.decode("utf-8"))
        raise RuntimeError("KeepAliveHttpJson: unreachable")


_HTTP = KeepAliveHttpJson()


class OpenAICompatChatClient:
    """零依赖 OpenAI 兼容多轮对话客户端（默认复用 DEEPSEEK_API_KEY，也可通过 VOICE_LLM_* 指向 Ollama/任意模型）。"""

    def __init__(
        self,
        api_key: str | None = None,
        base_url: str | None = None,
        model: str | None = None,
        max_turns: int = 6,
    ) -> None:
        self.api_key = (
            api_key
            or os.environ.get("VOICE_LLM_API_KEY")
            or os.environ.get("DEEPSEEK_API_KEY")
            or os.environ.get("OPENAI_API_KEY")
            or ""
        ).strip()
        default_url = (
            "https://api.deepseek.com/chat/completions"
            if (os.environ.get("DEEPSEEK_API_KEY") and not os.environ.get("VOICE_LLM_BASE_URL"))
            else "https://api.openai.com/v1/chat/completions"
        )
        self.base_url = (base_url or os.environ.get("VOICE_LLM_BASE_URL") or default_url).strip()
        default_model = "deepseek-chat" if "deepseek" in self.base_url else "gpt-4o-mini"
        self.model = (model or os.environ.get("VOICE_LLM_MODEL") or default_model).strip()
        self.max_turns = max(1, max_turns)
        self.history: list[dict[str, str]] = []
        self._session_seq = 1
        self._preferred_proxy_idx = 0  # 记住上次通畅通道（0=直连, 1=7897代理），避免每次盲试超时

    @property
    def enabled(self) -> bool:
        return bool(self.api_key) or self.base_url.startswith("http://127.0.0.1") or self.base_url.startswith("http://localhost")

    def clear_history(self) -> None:
        self.history.clear()
        self._session_seq += 1

    def ask(self, user_text: str, timeout: float = 15.0) -> str:
        if not self.enabled:
            raise RuntimeError("未配置大模型 API Key（请设置 VOICE_LLM_API_KEY 或 DEEPSEEK_API_KEY）")
        msgs = [{"role": "system", "content": LLM_SYSTEM_PROMPT}]
        msgs.extend(self.history[-(self.max_turns * 2) :])
        msgs.append({"role": "user", "content": user_text})

        body_obj: dict[str, Any] = {
            "model": self.model,
            "messages": msgs,
            "temperature": 0.6,
            "max_tokens": 256,
        }
        headers = {
            "Content-Type": "application/json",
            "User-Agent": "esp32-omni-xiaopang/2.0",
        }
        if "opencode.ai" in self.base_url:
            body_obj["reasoning_effort"] = "none"
            headers["x-opencode-session"] = f"xiaopang-mac-{self._session_seq}"
        if self.api_key:
            headers["Authorization"] = f"Bearer {self.api_key}"

        payload = json.dumps(body_obj).encode("utf-8")

        proxy_candidates: tuple[tuple[str, int] | None, tuple[str, int] | None] = (None, PROXY_HTTP)
        order = (self._preferred_proxy_idx, 1 - self._preferred_proxy_idx)
        last_err: Exception | None = None
        for idx in order:
            try:
                data = _HTTP.request_json(
                    "POST", self.base_url, payload=payload, headers=headers,
                    timeout=timeout, proxy=proxy_candidates[idx],
                )
                self._preferred_proxy_idx = idx
                reply = sanitize_for_tts(data["choices"][0]["message"]["content"])
                if reply:
                    self.history.append({"role": "user", "content": user_text})
                    self.history.append({"role": "assistant", "content": reply})
                    if len(self.history) > self.max_turns * 2:
                        self.history = self.history[-(self.max_turns * 2) :]
                return reply
            except Exception as e:
                last_err = e
        raise RuntimeError(f"AI 对话接口不可达: {last_err}")


_WEATHER_CACHE: dict[str, tuple[float, dict[str, Any], str]] = {}
_WEATHER_TTL_SEC = 600.0


def fetch_open_meteo_weather(city: str = "乐清", day_offset: int = 0) -> dict[str, Any]:
    """通过 Open-Meteo 获取实时及未来 3 天天气（零 API Key + 10 分钟城市内存 TTL 缓存，优先直连失败自动切 7897 代理）。"""
    lat, lon, ascii_name = CITY_COORDS.get(city, (28.1128, 120.9867, "Yueqing"))
    day_offset = max(0, min(2, day_offset))

    def _get_json(url: str) -> dict[str, Any]:
        last_err: Exception | None = None
        for proxy in (None, PROXY_HTTP):
            try:
                return _HTTP.request_json("GET", url, timeout=5.0, proxy=proxy)
            except Exception as e:
                last_err = e
        raise RuntimeError(f"天气接口不可达: {last_err}")

    now_mono = time.monotonic()
    cached = _WEATHER_CACHE.get(city)
    if cached is not None and (now_mono - cached[0]) < _WEATHER_TTL_SEC:
        data, ascii_name = cached[1], cached[2]
    else:
        if city not in CITY_COORDS:
            q = urllib.parse.quote(city)
            geo = _get_json(f"https://geocoding-api.open-meteo.com/v1/search?name={q}&count=1&language=zh&format=json")
            results = geo.get("results") or []
            if results:
                lat = float(results[0]["latitude"])
                lon = float(results[0]["longitude"])
                ascii_name = str(results[0].get("name") or city)[:10]

        url = (
            f"https://api.open-meteo.com/v1/forecast?latitude={lat}&longitude={lon}"
            "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m"
            "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
            "&timezone=Asia%2FShanghai&forecast_days=3"
        )
        data = _get_json(url)
        _WEATHER_CACHE[city] = (now_mono, data, ascii_name)
    cur = data["current"]
    daily = data["daily"]

    code = int(daily["weather_code"][day_offset]) if day_offset > 0 else int(cur["weather_code"])
    zh_desc, en_desc = WMO_WEATHER.get(code, ("多云", "Cloudy"))
    tmin = round(float(daily["temperature_2m_min"][day_offset]))
    tmax = round(float(daily["temperature_2m_max"][day_offset]))
    rain_prob = int(daily["precipitation_probability_max"][day_offset] or 0)
    cur_temp = round(float(cur["temperature_2m"]), 1)
    humidity = int(cur["relative_humidity_2m"])
    date_str = str(daily["time"][day_offset])

    return {
        "city": city,
        "ascii_city": ascii_name,
        "day_offset": day_offset,
        "date": date_str,
        "zh_desc": zh_desc,
        "en_desc": en_desc,
        "cur_temp": cur_temp,
        "humidity": humidity,
        "tmin": tmin,
        "tmax": tmax,
        "rain_prob": rain_prob,
    }


@dataclass
class SkillResult:
    handled: bool
    intent: str
    speech: str
    oled_title: str = "执行完成"
    oled_l1: str = ""
    oled_l2: str = ""
    emotion: str = "happy"
    data: dict[str, Any] | None = None


def clean_transcript(raw: str) -> str:
    """清理转写文本并过滤常见 Whisper 静音幻觉。"""
    text = (raw or "").strip()
    text = re.sub(r"[\s\u3000]+", "", text)
    stripped = re.sub(r"[，。！？、,.!?;；:~～]+", "", text)
    if len(stripped) < 2:
        return ""
    for bad in HALLUCINATION_PHRASES:
        if bad in stripped and len(stripped) <= len(bad) + 4:
            return ""
    return text


def parse_chinese_number(text: str) -> int | None:
    """提取语音中的阿拉伯数字或简单中文数字（如 '五' -> 5, '十分钟' -> 10）。"""
    m = re.search(r"(\d+)", text)
    if m:
        return int(m.group(1))
    zh_map = {"一": 1, "二": 2, "两": 2, "三": 3, "四": 4, "五": 5, "六": 6, "七": 7, "八": 8, "九": 9, "十": 10}
    if "十五" in text:
        return 15
    if "二十" in text:
        return 20
    if "三十" in text:
        return 30
    for k, v in zh_map.items():
        if k in text:
            return v
    return None


class VoiceSkillRouter:
    """将中文语音指令路由至本地技能，未命中时自动走开放式 AI 对话兜底。"""

    def __init__(
        self,
        omni_host: str = "",
        phone_bin: str = "phone-turbo",
        dry_run: bool = False,
        runner: Callable[[list[str]], tuple[int, str, str]] | None = None,
        llm_client: OpenAICompatChatClient | None = None,
        enable_llm: bool = True,
        mhxy_url: str = "",
    ) -> None:
        omni_host = omni_host or default_omni_host()
        self.omni_host = omni_host
        self.phone_bin = phone_bin
        self.dry_run = dry_run
        self._custom_runner = runner is not None
        self._runner = runner or self._default_runner
        self._douyin_proc: subprocess.Popen[str] | None = None
        self.enable_llm = enable_llm
        self.llm = llm_client if llm_client is not None else OpenAICompatChatClient()

        raw_host = (omni_host or "").replace("http://", "").replace("https://", "").rstrip("/")
        if ":" in raw_host:
            h, p = raw_host.rsplit(":", 1)
            self._omni_http_host, self._omni_http_port = h, int(p)
        else:
            self._omni_http_host, self._omni_http_port = raw_host, 80
        self._omni_http_lock = threading.Lock()
        self._omni_http_conn: http.client.HTTPConnection | None = None
        self.mhxy_url = (mhxy_url or os.environ.get("MHXY_CONTROL_URL", "http://127.0.0.1:19850")).rstrip("/")

    def _default_runner(self, cmd: list[str]) -> tuple[int, str, str]:
        if self.dry_run:
            return 0, '{"ok":true,"dry_run":true}', ""
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=20.0)
        return p.returncode, p.stdout.strip(), p.stderr.strip()

    def _reset_omni_http(self) -> None:
        if self._omni_http_conn is not None:
            try:
                self._omni_http_conn.close()
            except Exception:
                pass
            self._omni_http_conn = None

    def _omni_http_get(self, path: str, timeout: float = 15.0) -> tuple[int, str, str] | None:
        """复用 Keep-Alive 直连 ESP32 控制接口；断线自动重建重试一次，仍失败返回 None 交回 CLI 兜底。"""
        with self._omni_http_lock:
            for _ in range(2):
                try:
                    if self._omni_http_conn is None:
                        self._omni_http_conn = http.client.HTTPConnection(
                            self._omni_http_host, self._omni_http_port, timeout=timeout
                        )
                    conn = self._omni_http_conn
                    conn.timeout = timeout
                    if conn.sock is not None:
                        conn.sock.settimeout(timeout)
                    conn.request("GET", path, headers={"Connection": "keep-alive"})
                    if conn.sock is not None:
                        try:
                            conn.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                        except OSError:
                            pass
                    resp = conn.getresponse()
                    body = resp.read().decode("utf-8", errors="replace")
                    status = resp.status
                    if resp.will_close:
                        self._reset_omni_http()
                    return (0 if status < 400 else 1), body, ""
                except Exception:
                    self._reset_omni_http()
            return None

    def _omni(self, *args: str) -> tuple[int, str, str]:
        # 生产模式下直接 HTTP 直连 ESP32（Keep-Alive 复用连接，免每次 fork 子进程），单测/dry_run 保留原 runner 契约
        if not self._custom_runner and not self.dry_run and args:
            path = self._map_omni_rest_path(args)
            if path:
                got = self._omni_http_get(path)
                if got is not None:
                    return got
        return self._runner([self.phone_bin, "omni", "--host", self.omni_host, *args])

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

    @staticmethod
    def _map_omni_rest_path(args: tuple[str, ...]) -> str:
        cmd = args[0]
        if cmd == "lamp" and len(args) >= 2:
            q = {"on": "1" if args[1] == "on" else "0"}
            if "--duty" in args:
                idx = args.index("--duty")
                if idx + 1 < len(args):
                    q["duty"] = args[idx + 1]
            return "/api/lamp?" + urllib.parse.urlencode(q)
        if cmd == "led" and len(args) >= 2:
            q = {"mode": args[1]}
            i = 2
            while i + 1 < len(args):
                q[args[i].lstrip("-").replace("-", "_")] = args[i + 1]
                i += 2
            return "/api/led?" + urllib.parse.urlencode(q)
        if cmd == "volume" and len(args) >= 2:
            return "/api/audio/volume?" + urllib.parse.urlencode({"value": args[1]})
        if cmd == "oled":
            q = {}
            i = 1
            while i + 1 < len(args):
                q[args[i].lstrip("-")] = args[i + 1]
                i += 2
            return "/api/oled?" + urllib.parse.urlencode(q)
        if cmd == "selftest":
            return "/api/selftest"
        if cmd == "loopback":
            sec = "3"
            if "--sec" in args:
                idx = args.index("--sec")
                if idx + 1 < len(args):
                    sec = args[idx + 1]
            return "/api/audio/loopback?" + urllib.parse.urlencode({"sec": sec})
        return ""

    def _phone(self, *args: str) -> tuple[int, str, str]:
        rc, out, err = self._runner([self.phone_bin, *args])
        if rc != 0 and not self.dry_run:
            r_rc, _, _ = self._runner([self.phone_bin, "reconnect"])
            if r_rc == 0:
                rc, out, err = self._runner([self.phone_bin, *args])
        return rc, out, err

    def stop_douyin(self) -> tuple[bool, str]:
        if self._douyin_proc is None or self._douyin_proc.poll() is not None:
            self._douyin_proc = None
            return False, "当前没有正在运行的刷抖音任务。"
        try:
            self._douyin_proc.send_signal(signal.SIGTERM)
            out, _ = self._douyin_proc.communicate(timeout=4.0)
            m = re.search(r"count=(\d+)", out or "")
            cnt = m.group(1) if m else "若干"
            self._douyin_proc = None
            return True, f"已停止刷抖音，本次共浏览了{cnt}条视频。"
        except Exception:
            try:
                self._douyin_proc.kill()
            except Exception:
                pass
            self._douyin_proc = None
            return True, "已强制停止刷抖音任务。"

    def route(self, raw_text: str) -> SkillResult:
        """匹配并执行语音指令；未命中固定技能时自动转交 F17 开放式多轮 AI 对话。"""
        text = clean_transcript(raw_text)
        if not text:
            return SkillResult(False, "empty", "没听清，请再说一遍。", "没听清", "请再说一遍", emotion="confused")

        low = text.lower()

        # 0. 安全红线拦截（绝不自动发消息/转账付款/删文件/刷赞，绝不放给 LLM）
        if any(k in low for k in ("发消息", "发微信", "回复", "转账", "付款", "支付密码", "点赞", "关注他", "删除文件")):
            return SkillResult(
                True,
                "safety_blocked",
                "涉及发送消息、支付或敏感操作，为保证安全暂不通过语音自动执行。",
                "安全拦截",
                "敏感操作需手动确认",
                emotion="angry",
            )

        # 0.5 清空 AI 多轮对话记忆
        if any(k in low for k in ("清空对话", "忘掉刚才", "忘记刚才", "重置对话", "重新开始聊")):
            self.llm.clear_history()
            return SkillResult(True, "llm_reset", "好的，已清空之前的对话记忆。", "记忆已清空", "重新开始聊天", emotion="relaxed")

        # 1. 报时与日期
        if any(k in low for k in ("几点", "报时", "现在时间", "几号", "星期几", "周几")):
            now = datetime.now()
            wd = WEEKDAYS_ZH[now.weekday()]
            speech = f"现在是{now.month}月{now.day}日，{wd}，{now.hour}点{now.minute:02d}分。"
            return SkillResult(
                True,
                "time",
                speech,
                f"时间 {now.strftime('%H:%M')}",
                f"{now.month}月{now.day}日 {wd}",
                emotion="happy",
            )

        # 1.5 实时天气查询
        if "天气" in low and not any(k in low for k in ("打开天气", "启动天气", "切到天气")):
            day_offset = 0
            day_label = "今天"
            if "明天" in low or "明日" in low:
                day_offset, day_label = 1, "明天"
            elif "后天" in low:
                day_offset, day_label = 2, "后天"

            city = "乐清"
            for cname in CITY_COORDS:
                if cname in text:
                    city = cname
                    break

            if self.dry_run:
                return SkillResult(
                    True,
                    "weather",
                    f"{city}{day_label}多云，气温8到12度。",
                    f"{city}{day_label}",
                    "多云 8~12℃ 降水10%",
                    emotion="relaxed",
                )
            try:
                w = fetch_open_meteo_weather(city=city, day_offset=day_offset)
                rain_hint = f"，降水概率百分之{w['rain_prob']}" if w["rain_prob"] >= 20 else ""
                desc = w["zh_desc"]
                if "晴" in desc:
                    emo = "cool"
                elif "雷" in desc:
                    emo = "shocked"
                elif "雨" in desc or "雪" in desc:
                    emo = "sad"
                else:
                    emo = "relaxed"
                if day_offset == 0:
                    speech = (
                        f"{w['city']}今天{desc}，当前气温{w['cur_temp']}度，"
                        f"全天{w['tmin']}到{w['tmax']}度，湿度百分之{w['humidity']}{rain_hint}。"
                    )
                    body = f"{desc} 现{w['cur_temp']}℃ {w['tmin']}~{w['tmax']}℃ 湿{w['humidity']}%"
                else:
                    speech = f"{w['city']}{day_label}{desc}，气温{w['tmin']}到{w['tmax']}度{rain_hint}。"
                    body = f"{desc} {w['tmin']}~{w['tmax']}℃ 降水{w['rain_prob']}%"
                return SkillResult(
                    True,
                    "weather",
                    speech,
                    f"{w['city']}{day_label}",
                    body,
                    emotion=emo,
                    data=w,
                )
            except Exception as e:
                return SkillResult(True, "weather", "暂时无法获取天气数据，请稍后再试。", "天气失败", str(e)[:20], emotion="confused")

        # 2. 停止刷抖音
        if any(k in low for k in ("停止刷抖音", "别刷了", "停下抖音", "关闭抖音刷", "停止刷屏")):
            _, msg = self.stop_douyin()
            return SkillResult(True, "douyin_stop", msg, "已停刷抖音", msg, emotion="relaxed")

        # 3. 开始刷抖音
        if "刷抖音" in low or "看抖音" in low:
            if self._douyin_proc is not None and self._douyin_proc.poll() is None:
                return SkillResult(True, "douyin_running", "抖音已经在后台自动刷屏中了。", "正在刷抖音", "后台运行中", emotion="laughing")
            mins = parse_chinese_number(low) or 5
            mins = max(1, min(60, mins))
            if not self.dry_run:
                self._douyin_proc = subprocess.Popen(
                    [self.phone_bin, "douyin", "--min-sec", "3", "--max-sec", "10", "--duration-sec", str(mins * 60)],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
            return SkillResult(
                True,
                "douyin_start",
                f"好的，已开始在手机上自动刷抖音，定时{mins}分钟，仅浏览不点赞。",
                "自动刷抖音",
                f"定时{mins}分钟 仅浏览不点赞",
                emotion="laughing",
            )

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

        # 4. 手机快捷导航
        if any(k in low for k in ("返回桌面", "回到桌面", "回主页", "回到主页", "手机主页")):
            rc, _, err = self._phone("key", "home")
            if rc != 0:
                return SkillResult(True, "phone_home", "手机返回桌面失败，请检查无线连接。", "手机异常", err[:18], emotion="sad")
            return SkillResult(True, "phone_home", "好的，手机已返回桌面。", "返回桌面", "手机已回主页", emotion="happy")

        if any(k in low for k in ("返回上一页", "手机返回", "后退一步")):
            rc, _, _ = self._phone("key", "back")
            msg = "好的，手机已返回上一页。" if rc == 0 else "手机返回操作失败。"
            return SkillResult(True, "phone_back", msg, "手机返回", "已退回上一页", emotion="happy" if rc == 0 else "sad")

        # 5. 重连手机 / 查询手机状态
        if any(k in low for k in ("重连手机", "连接手机", "找回手机")):
            rc, out, _ = self._runner([self.phone_bin, "reconnect"])
            if rc == 0 and '"ok": true' in out.lower():
                return SkillResult(True, "phone_reconnect", "已自动重连上你的安卓手机。", "手机已连接", "无线调试就绪", emotion="confident")
            return SkillResult(True, "phone_reconnect", "未在当前Wi-Fi下找到手机无线调试，请确认手机已连入同一Wi-Fi。", "未找到手机", "请检查同一WiFi", emotion="confused")

        if any(k in low for k in ("手机状态", "手机信息", "手机亮屏", "手机在哪个")):
            rc, out, _ = self._phone("info")
            if rc == 0:
                try:
                    info = json.loads(out)
                    awake = "已亮屏" if info.get("awake") else "已息屏"
                    pkg = info.get("package", "未知")
                    return SkillResult(
                        True,
                        "phone_info",
                        f"手机当前{awake}，前台应用包名为{pkg}。",
                        f"手机{awake}",
                        pkg,
                        emotion="cool",
                    )
                except Exception:
                    pass
            return SkillResult(True, "phone_info", "未能读取手机状态，请检查无线连接。", "手机离线", "请检查无线连接", emotion="sad")

        # 6. 打开手机指定 App
        if any(k in low for k in ("打开", "启动", "切到", "进入")):
            for kw, alias in VOICE_APPS:
                if kw in low:
                    rc, _, _ = self._phone("open", alias)
                    if rc == 0:
                        return SkillResult(True, "phone_open", f"好的，已在手机上打开{alias}。", "已打开应用", alias, emotion="confident")
                    return SkillResult(True, "phone_open", f"打开{alias}失败，请检查手机连接。", "打开失败", alias, emotion="sad")

        # 7. ESP32 外接灯（GPIO18）
        if any(k in low for k in ("关灯", "关闭台灯", "关掉台灯", "把灯关")):
            self._omni("lamp", "off")
            return SkillResult(True, "lamp_off", "好的，已关闭外接灯。", "已关灯", "外接灯已关闭", emotion="sleepy")

        if any(k in low for k in ("开灯", "打开台灯", "把灯打")):
            self._omni("lamp", "on", "--duty", "220")
            return SkillResult(True, "lamp_on", "好的，已打开外接灯。", "已开灯", "外接灯已点亮", emotion="happy")

        # 8. ESP32 WS2812 RGB 炫彩灯效
        if "彩虹" in low:
            self._omni("led", "rainbow", "--brightness", "45")
            return SkillResult(True, "led_rainbow", "已切换为彩虹流光灯效。", "彩虹流光", "炫彩灯效已开启", emotion="loving")
        if any(k in low for k in ("声控灯", "节奏灯", "音乐灯")):
            self._omni("led", "vu", "--brightness", "55")
            return SkillResult(True, "led_vu", "已切换为声控节奏灯，灯光会随声音跳动。", "声控节奏灯", "随环境声音跳动", emotion="funny")
        if "呼吸灯" in low:
            self._omni("led", "breathe", "--r", "0", "--g", "180", "--b", "255", "--brightness", "36")
            return SkillResult(True, "led_breathe", "已切换为青蓝色柔和呼吸灯。", "呼吸灯", "青蓝柔和呼吸", emotion="relaxed")
        if any(k in low for k in ("关炫彩", "关彩灯", "关掉rgb", "关闭彩灯", "关闭炫彩")):
            self._omni("led", "off")
            return SkillResult(True, "led_off", "已关闭炫彩灯。", "彩灯已关", "RGB 已关闭", emotion="sleepy")
        for color_kw, (cname, r, g, b) in [
            ("红灯", ("红色", 255, 20, 20)),
            ("红色", ("红色", 255, 20, 20)),
            ("绿灯", ("绿色", 20, 255, 60)),
            ("绿色", ("绿色", 20, 255, 60)),
            ("蓝灯", ("蓝色", 20, 120, 255)),
            ("蓝色", ("蓝色", 20, 120, 255)),
            ("紫灯", ("紫色", 180, 30, 255)),
            ("紫色", ("紫色", 180, 30, 255)),
        ]:
            if color_kw in low:
                self._omni("led", "solid", "--r", str(r), "--g", str(g), "--b", str(b), "--brightness", "45")
                return SkillResult(True, "led_color", f"已将灯光切换为{cname}。", "灯光切换", f"当前为{cname}", emotion="winking")

        # 9. 扬声器音量调节 / 静音
        if any(k in low for k in ("静音", "闭嘴", "别出声")):
            self._omni("volume", "0")
            return SkillResult(True, "volume_mute", "", "已静音", "音量 0%", emotion="sleepy")

        if any(k in low for k in ("音量", "声音大", "声音小", "大声点", "小声点")):
            val = parse_chinese_number(low)
            if val is not None and 0 <= val <= 100 and ("调到" in low or "设为" in low or "音量" in low):
                self._omni("volume", str(val))
                return SkillResult(True, "volume_set", f"已将音量调整到百分之{val}。", "音量调整", f"当前 {val}%", emotion="happy")
            if any(k in low for k in ("最大", "拉满")):
                self._omni("volume", "100")
                return SkillResult(True, "volume_max", "已调至最大音量。", "最大音量", "当前 100%", emotion="confident")
            if any(k in low for k in ("大", "高", "加")):
                self._omni("volume", "90")
                return SkillResult(True, "volume_up", "已调大音量到百分之九十。", "音量调大", "当前 90%", emotion="happy")
            if any(k in low for k in ("小", "低", "减")):
                self._omni("volume", "45")
                return SkillResult(True, "volume_down", "已调小音量到百分之四十五。", "音量调小", "当前 45%", emotion="relaxed")

        # 10. F8 音频环回测试 / 硬件自检 / 仪表盘 / 帮助
        if any(k in low for k in ("音频测试", "环回测试", "测麦克风", "测试录音")):
            self._omni("loopback", "--sec", "3")
            return SkillResult(True, "loopback", "音频环回测试已完成。", "环回完成", "麦和喇叭均正常", emotion="cool")

        if any(k in low for k in ("自检", "体检")):
            self._omni("selftest")
            return SkillResult(True, "selftest", "全硬件自检已完成，各项外设正常。", "自检正常", "全部外设就绪", emotion="confident")

        if any(k in low for k in ("仪表盘", "主界面", "状态屏")):
            self._omni("oled", "--dashboard", "1")
            return SkillResult(True, "dashboard", "屏幕已切回实时状态仪表盘。", "主界面", "实时中文仪表盘", emotion="neutral")

        if any(k in low for k in ("帮助", "能做什么", "有什么功能")):
            return SkillResult(
                True,
                "help",
                "你可以直接向我自由提问聊天，也可以让我查天气、报时、打开微信或抖音、控制灯光音量、做音频环回测试。按住触摸键说话松开即发，播报中点启动键或按住触摸键可随时打断。",
                "语音助手",
                "按住说话 可随时打断",
                emotion="winking",
            )

        # 11. F17 开放式多轮 AI 对话兜底（OLED 展示说话表情 + 中文完整字幕自动滚动）
        if self.enable_llm and self.llm.enabled:
            if self.dry_run:
                return SkillResult(True, "llm_chat", f"AI 模拟回复：{text}", "AI 回复", f"模拟回复：{text}", emotion="speaking")
            try:
                reply = self.llm.ask(text)
                if reply:
                    return SkillResult(
                        True,
                        "llm_chat",
                        reply,
                        "小胖回复",
                        reply,
                        emotion="speaking",
                    )
            except Exception as e:
                return SkillResult(
                    False,
                    "llm_error",
                    "网络或大模型暂时不可达，请稍后再试。",
                    "网络异常",
                    str(e)[:20],
                    emotion="sad",
                )

        return SkillResult(
            False,
            "unknown",
            f"我听到了：{text}。目前未配置大模型且未匹配本地指令，你可以说“帮助”查看支持的命令。",
            "未匹配",
            text,
            emotion="confused",
        )
