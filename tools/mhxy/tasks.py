from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class TaskInfo:
    name: str
    entry: str


def load_tasks(repo_dir: Path) -> list[TaskInfo]:
    out: list[TaskInfo] = []
    for p in sorted((Path(repo_dir) / "tasks").glob("*.json")):
        data = json.loads(p.read_text(encoding="utf-8"))
        for item in data.get("task", []):
            name = str(item.get("name", "")).strip()
            entry = str(item.get("entry", "")).strip()
            if name and entry:
                out.append(TaskInfo(name=name, entry=entry))
    return out


def resolve_task(repo_dir: Path, query: str) -> str:
    q = query.strip()
    if not q:
        raise ValueError("任务名不能为空")
    tasks = load_tasks(repo_dir)
    for t in tasks:
        if t.entry == q:
            return t.entry
    for t in tasks:
        if t.name == q:
            return t.entry
    hits = [t for t in tasks if q in t.name or q in t.entry]
    entries = sorted({t.entry for t in hits})
    if len(entries) == 1:
        return entries[0]
    if not entries:
        raise ValueError(f"未找到任务: {q}")
    # 多个子串命中时，优先名称/入口以查询词开头的任务（如“宝图”->“宝图任务”，而非“挖宝图”）
    prefix_entries = sorted({t.entry for t in hits if t.name.startswith(q) or t.entry.startswith(q)})
    if len(prefix_entries) == 1:
        return prefix_entries[0]
    names = ", ".join(f"{t.name}={t.entry}" for t in hits[:8])
    raise ValueError(f"任务名不唯一: {q}（候选: {names}）")
