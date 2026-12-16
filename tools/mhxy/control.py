from __future__ import annotations

import json
import signal
import threading
import time
import urllib.parse
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from tools.mhxy.tasks import load_tasks, resolve_task

POLL_INTERVAL = 0.01


class ControlService:
    def __init__(
        self,
        repo_dir: Path,
        *,
        host: str = "127.0.0.1",
        port: int = 19850,
        server: str = "官方混服",
        input_mode: str = "daemon",
        session_factory=None,
    ) -> None:
        self.repo_dir = Path(repo_dir)
        self.host = host
        self.port = port
        self.server_name = server
        self.input_mode = input_mode
        self._session_factory = session_factory
        self._lock = threading.Lock()
        self._session_lock = threading.Lock()
        self._session = None
        self._closed = False
        self._state = "idle"
        self._task = ""
        self._started_at = 0.0
        self._finished_at = 0.0
        self._returncode: int | None = None
        self._job = None
        self._stop_requested = threading.Event()
        self._log: deque[str] = deque(maxlen=40)
        self._httpd: ThreadingHTTPServer | None = None
        self._thread: threading.Thread | None = None

    def _make_session(self):
        if self._session_factory is not None:
            return self._session_factory()
        from tools.mhxy.runner import MhxySession

        return MhxySession(self.repo_dir, server=self.server_name, input_mode=self.input_mode)

    def _ensure_session(self):
        with self._session_lock:
            if self._closed:
                raise RuntimeError("control service closed")
            if self._session is None:
                sess = self._make_session()
                try:
                    sess.open()
                except Exception:
                    try:
                        sess.close()
                    except Exception:
                        pass
                    raise
                self._session = sess
            return self._session

    def prewarm(self) -> threading.Thread:
        def worker() -> None:
            try:
                self._ensure_session()
            except Exception as e:
                with self._lock:
                    self._log.append(f"prewarm failed: {e}")

        t = threading.Thread(target=worker, daemon=True, name="mhxy-prewarm")
        t.start()
        return t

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
                "session_open": self._session is not None,
                "log_tail": list(self._log),
            }

    def start(self, task_query: str) -> tuple[int, dict]:
        try:
            entry = resolve_task(self.repo_dir, task_query)
        except ValueError as e:
            return 400, {"ok": False, "error": str(e)}
        with self._lock:
            if self._state == "running":
                return 409, {
                    "ok": False,
                    "error": f"任务正在运行: {self._task}",
                    "state": self._state,
                    "task": self._task,
                }
        try:
            sess = self._ensure_session()
        except Exception as e:
            with self._lock:
                self._state = "error"
                self._finished_at = time.time()
                self._log.append(f"session open failed: {e}")
            return 500, {"ok": False, "error": str(e)}
        with self._lock:
            if self._state == "running":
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
            self._stop_requested.clear()
            self._log.clear()
            try:
                job = sess.start_task(entry)
            except Exception as e:
                self._state = "error"
                self._finished_at = time.time()
                self._log.append(f"start task failed: {e}")
                return 500, {"ok": False, "error": str(e)}
            self._job = job
        threading.Thread(target=self._watch, args=(sess, job), daemon=True, name="mhxy-task-watch").start()
        return 200, {"ok": True, "state": "running", "task": entry}

    def _watch(self, sess, job) -> None:
        ok = False
        try:
            while not job.done:
                if self._stop_requested.is_set():
                    sess.stop_task(3.0)
                    deadline = time.monotonic() + 3.0
                    while not job.done and time.monotonic() < deadline:
                        time.sleep(POLL_INTERVAL)
                    break
                time.sleep(POLL_INTERVAL)
            ok = (not self._stop_requested.is_set()) and bool(job.succeeded)
        except Exception as e:
            with self._lock:
                self._log.append(f"watch error: {e}")
        with self._lock:
            if self._job is job:
                self._finished_at = time.time()
                if self._stop_requested.is_set():
                    self._returncode = -15
                    self._state = "idle"
                else:
                    self._returncode = 0 if ok else 1
                    self._state = "idle" if ok else "error"
                self._job = None
        stop_fn = getattr(sess, "stop_assistant", None)
        if callable(stop_fn):
            try:
                stop_fn()
            except Exception:
                pass

    def stop(self) -> tuple[int, dict]:
        with self._lock:
            if self._state != "running" or self._job is None:
                return 200, {"ok": True, "state": self._state, "stopped": False}
            task = self._task
            self._stop_requested.set()
        deadline = time.monotonic() + 8.0
        while time.monotonic() < deadline:
            with self._lock:
                if self._state != "running":
                    return 200, {"ok": True, "state": self._state, "stopped": True, "task": task}
            time.sleep(POLL_INTERVAL)
        with self._lock:
            self._state = "idle"
            self._finished_at = time.time()
            self._returncode = -15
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
        try:
            self.stop()
        finally:
            with self._session_lock:
                self._closed = True
                sess = self._session
                self._session = None
            if sess is not None:
                try:
                    sess.close()
                except Exception as e:
                    with self._lock:
                        self._log.append(f"session close failed: {e}")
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

    def _stop(signum, frame):
        raise KeyboardInterrupt

    old_term = signal.signal(signal.SIGTERM, _stop)
    svc.start_http()
    svc.prewarm()
    print(json.dumps({"ok": True, "url": f"http://{host}:{svc.port}"}, ensure_ascii=False), flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
    finally:
        signal.signal(signal.SIGTERM, old_term)
        svc.shutdown()
