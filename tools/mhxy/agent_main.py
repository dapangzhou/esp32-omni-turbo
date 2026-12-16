#!/usr/bin/env python3
"""Maa_MHXY_MG AgentServer 启动包装：复用第三方 agent，仅把师门点击后的 7s 等待压缩到 1.2s。"""
from __future__ import annotations

import os
import sys
from pathlib import Path

REPO = Path(os.environ.get("MHXY_AGENT_REPO", "")).resolve()
AGENT_DIR = REPO / "agent"
os.chdir(REPO)
sys.path.insert(0, str(AGENT_DIR))

from utils import logger  # noqa: E402

try:
    from maa.toolkit import Toolkit

    try:
        Toolkit.init_option("./")
    except Exception:
        pass
except Exception:
    pass

import custom  # noqa: E402,F401

# 仅压缩 shimen_renwu_decide 点击后的大等待，其他 time 行为保持不变
for _name, _mod in list(sys.modules.items()):
    if _name.endswith("shimen_renwu") and hasattr(_mod, "time"):
        _real_time = _mod.time

        class _FastTime:
            def sleep(self, sec: float) -> None:
                return _real_time.sleep(1.2 if sec >= 5 else sec)

            def __getattr__(self, item: str):
                return getattr(_real_time, item)

        _mod.time = _FastTime()

from maa.agent.agent_server import AgentServer  # noqa: E402

socket_id = sys.argv[-1]
AgentServer.start_up(socket_id)
logger.info("AgentServer 启动 (fast wrapper)")
AgentServer.join()
AgentServer.shut_down()
