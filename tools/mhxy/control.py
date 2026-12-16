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
                self._finished_at = time.time()
                self._proc = None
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
                        if self._proc is not proc:
                            return
                        self._log.append(line.rstrip("\n"))
            rc = proc.wait()
        except Exception as e:
            rc = -1
            with self._lock:
                if self._proc is not proc:
                    return
                self._log.append(f"watch error: {e}")
        with self._lock:
            if self._proc is not proc:
                return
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
