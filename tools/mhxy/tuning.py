from __future__ import annotations

import json
from pathlib import Path

DEFAULT_MAX_DELAY_MS = 200
DEFAULT_COORDINATE_SEC = 2.0


def build_fast_overrides(
    repo_dir: Path,
    *,
    max_delay_ms: int = DEFAULT_MAX_DELAY_MS,
    coordinate_sec: float = DEFAULT_COORDINATE_SEC,
) -> dict:
    overrides: dict[str, dict] = {}
    pipe_dir = Path(repo_dir) / "resource" / "base" / "pipeline"
    for path in sorted(pipe_dir.glob("*.json")):
        data = json.loads(path.read_text(encoding="utf-8"))
        for name, node in data.items():
            if not isinstance(node, dict):
                continue
            patch: dict = {}
            for field in ("pre_delay", "post_delay"):
                val = node.get(field)
                if isinstance(val, (int, float)) and val > max_delay_ms:
                    patch[field] = max_delay_ms
            if patch:
                overrides.setdefault(name, {}).update(patch)
    overrides.setdefault("shimen_renwu", {})["next"] = ["shimen_renwu_new"]
    for name in ("shimen_renwu2_dianji", "点击师门任务失败-再次点击"):
        overrides.setdefault(name, {})["expected"] = ["师门任务", "师门历练"]
    overrides.setdefault("师门任务单次点击-坐标-15秒10次", {})["attach"] = {
        "mode": "duration",
        "sec": coordinate_sec,
    }
    overrides.setdefault("师门完成-九转天阶遮挡", {})["enabled"] = False
    return overrides
