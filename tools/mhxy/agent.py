from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path


class AgentError(RuntimeError):
    pass


class AgentBridge:
    """启动 Maa_MHXY_MG 的 AgentServer 子进程并连接到当前 Resource/Tasker。"""

    def __init__(self, repo_dir: Path, *, client=None, popen=subprocess.Popen, log_path: Path | None = None) -> None:
        self.repo_dir = Path(repo_dir)
        self._client = client
        self._popen = popen
        self.log_path = Path(log_path) if log_path else Path.home() / ".cache" / "phone-turbo" / "mhxy_agent.log"
        self.agent_client = None
        self.proc = None

    def start(self, resource, controller, tasker):
        from maa.agent_client import AgentClient

        cfg_dir = self.repo_dir / "config"
        cfg_dir.mkdir(exist_ok=True)
        cfg = cfg_dir / "pip_config.json"
        if not cfg.exists():
            cfg.write_text(
                json.dumps({"enable_pip_install": False, "last_version": "external-venv"}), encoding="utf-8"
            )
        client = self._client or AgentClient()
        socket_id = client.identifier
        if not socket_id:
            raise AgentError("AgentClient identifier 为空")
        if not client.bind(resource):
            raise AgentError("AgentClient.bind 失败")
        if not client.register_sink(resource, controller, tasker):
            raise AgentError("AgentClient.register_sink 失败")

        self.log_path.parent.mkdir(parents=True, exist_ok=True)
        log_file = open(self.log_path, "ab")
        wrapper = Path(__file__).resolve().with_name("agent_main.py")
        env = os.environ.copy()
        env["MHXY_AGENT_REPO"] = str(self.repo_dir)
        try:
            proc = self._popen(
                [sys.executable, str(wrapper), socket_id],
                cwd=str(self.repo_dir),
                env=env,
                stdin=subprocess.DEVNULL,
                stdout=log_file,
                stderr=subprocess.STDOUT,
            )
        finally:
            log_file.close()
        self.agent_client = client
        self.proc = proc
        if not client.connect():
            self.close()
            raise AgentError("AgentClient 连接 AgentServer 失败")
        recos = client.custom_recognition_list
        if "coordinate" not in recos:
            self.close()
            raise AgentError(f"Agent 未注册 coordinate: {recos}")
        return client

    def close(self) -> None:
        if self.agent_client is not None:
            try:
                self.agent_client.disconnect()
            except Exception:
                pass
            self.agent_client = None
        proc = self.proc
        self.proc = None
        if proc is not None:
            try:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=2)
            except Exception:
                pass
