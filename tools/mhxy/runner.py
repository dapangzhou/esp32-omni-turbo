from __future__ import annotations

import argparse
import json
import os
import signal
import sys
import time
from pathlib import Path

from tools.mhxy.config import DEFAULT_CONTROL_PORT, mhxy_repo_dir, phone_turbo_bin
from tools.mhxy.tasks import load_tasks, resolve_task

POLL_INTERVAL = 0.01

SERVER_PATHS = {
    "官方混服": ["resource/base"],
    "官服": ["resource/base", "resource/NeteaseServer"],
    "官服-刘海屏": ["resource/base", "resource/NeteaseServer", "resource/notch"],
    "九游": ["resource/base", "resource/9game"],
}


def resource_paths(repo_dir: Path, server: str, native_view: bool = False) -> list[Path]:
    if server not in SERVER_PATHS:
        raise ValueError(f"未知区服资源: {server}")
    paths = [Path(repo_dir) / rel for rel in SERVER_PATHS[server]]
    if native_view:
        notch = Path(repo_dir) / "resource" / "notch"
        if notch.exists() and notch not in paths:
            paths.append(notch)
    return paths


class MhxySession:
    def __init__(
        self,
        repo_dir: Path,
        *,
        server: str = "官方混服",
        input_mode: str = "daemon",
        omni_host: str = "",
        native_view: bool = True,
        phone_bin: str | None = None,
        l5=None,
        backend=None,
        device=None,
        controller=None,
        agent_bridge=None,
    ) -> None:
        self.repo_dir = Path(repo_dir)
        self.server = server
        self.input_mode = input_mode
        self.omni_host = omni_host
        self.native_view = native_view
        self.phone_bin = phone_bin or phone_turbo_bin()
        self._l5 = l5
        self._backend = backend
        self._device = device
        self._controller = controller
        self._agent_bridge = agent_bridge
        self._agent = None
        self._assistant_device = None
        self._assistant = None
        self.controller = None
        self.resource = None
        self.tasker = None
        self._l5_client = None

    def open(self) -> "MhxySession":
        from tools.mhxy.backends import AutoFallbackBackend, DaemonBackend, Esp32HidBackend
        from tools.mhxy.config import default_omni_host
        from tools.mhxy.controller import MhxyController
        from tools.mhxy.device import PhoneDevice
        from tools.mhxy.l5 import L5Client, ensure_phone_ready
        from tools.mhxy.native_view import NativeViewAdapter

        ensure_phone_ready()
        try:
            if self._l5 is None:
                l5 = L5Client()
                self._l5_client = l5
            else:
                l5 = self._l5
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
            if self.native_view:
                device = NativeViewAdapter(device)
            self._assistant_device = device

            from maa.resource import Resource
            from maa.tasker import Tasker

            if os.environ.get("MHXY_DEBUG_LOG") == "1":
                try:
                    from maa.define import LoggingLevelEnum

                    Tasker.set_stdout_level(LoggingLevelEnum.Info)
                except Exception:
                    pass

            controller = self._controller or MhxyController(device)
            if not controller.post_connection().wait().succeeded:
                raise RuntimeError("MhxyController 连接手机失败")
            self.controller = controller

            resource = Resource()
            for p in resource_paths(self.repo_dir, self.server, native_view=self.native_view):
                if not resource.post_bundle(p).wait().succeeded:
                    raise RuntimeError(f"加载 Maa 资源失败: {p}")
            from tools.mhxy.tuning import build_fast_overrides

            overrides = build_fast_overrides(self.repo_dir)
            if not resource.override_pipeline(overrides):
                raise RuntimeError("应用快速时延覆盖失败")
            self.resource = resource
            tasker = Tasker()
            if not tasker.bind(resource, controller):
                raise RuntimeError("Tasker 绑定 Resource/Controller 失败")
            self.tasker = tasker
            from tools.mhxy.agent import AgentBridge

            bridge = self._agent_bridge if self._agent_bridge is not None else AgentBridge(self.repo_dir)
            bridge.start(resource, controller, tasker)
            self._agent = bridge
            return self
        except Exception:
            self.close()
            raise

    def _start_assistant(self) -> None:
        if self._assistant is not None or self.controller is None or self._assistant_device is None:
            return
        from tools.mhxy.assistant import AutoAssistant

        self._assistant = AutoAssistant(self.controller, self._assistant_device)
        self._assistant.start()

    def stop_assistant(self) -> None:
        assistant = self._assistant
        self._assistant = None
        if assistant is not None:
            try:
                assistant.stop()
            except Exception:
                pass

    def start_task(self, entry: str):
        if self.tasker is None:
            raise RuntimeError("session 尚未 open()")
        self._start_assistant()
        try:
            return self.tasker.post_task(entry)
        except Exception:
            self.stop_assistant()
            raise

    def stop_task(self, timeout: float = 3.0) -> None:
        self.stop_assistant()
        if self.tasker is None:
            return
        try:
            stop_job = self.tasker.post_stop()
        except Exception:
            return
        deadline = time.monotonic() + max(0.05, timeout)
        while not stop_job.done and time.monotonic() < deadline:
            time.sleep(POLL_INTERVAL)

    def run(self, entry: str, timeout: float | None = None) -> dict:
        job = self.start_task(entry)
        deadline = time.monotonic() + timeout if timeout and timeout > 0 else None
        while not job.done:
            if deadline is not None and time.monotonic() >= deadline:
                self.stop_task(3.0)
                stop_deadline = time.monotonic() + 3.0
                while not job.done and time.monotonic() < stop_deadline:
                    time.sleep(POLL_INTERVAL)
                self.stop_assistant()
                return {"ok": False, "entry": entry, "status": "timeout"}
            time.sleep(POLL_INTERVAL)
        job.wait()
        self.stop_assistant()
        return {"ok": bool(job.succeeded), "entry": entry, "status": "succeeded" if job.succeeded else "failed"}

    def close(self) -> None:
        try:
            self.stop_assistant()
            self.stop_task(3.0)
        finally:
            if self._agent is not None:
                try:
                    self._agent.close()
                except Exception:
                    pass
                self._agent = None
            if self._l5_client is not None:
                try:
                    self._l5_client.close()
                except Exception:
                    pass
                self._l5_client = None

    def __enter__(self) -> "MhxySession":
        return self.open()

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


def run_session(factory, entry: str, timeout: float | None = None) -> dict:
    def _raise(signum, frame):
        raise SystemExit(128 + signum)

    old_term = signal.signal(signal.SIGTERM, _raise)
    old_int = signal.signal(signal.SIGINT, _raise)
    try:
        with factory() as sess:
            return sess.run(entry, timeout=timeout)
    finally:
        signal.signal(signal.SIGTERM, old_term)
        signal.signal(signal.SIGINT, old_int)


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
        res = run_session(
            lambda: MhxySession(
                Path(args.repo),
                server=args.server,
                input_mode=args.input,
                omni_host=args.omni_host,
                native_view=True,
            ),
            entry,
            args.timeout or None,
        )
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
