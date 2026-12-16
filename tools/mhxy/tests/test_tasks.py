import json
import tempfile
import unittest
from pathlib import Path

from tools.mhxy.tasks import TaskInfo, load_tasks, resolve_task


class TestTasks(unittest.TestCase):
    def setUp(self) -> None:
        self._td = tempfile.TemporaryDirectory()
        self.addCleanup(self._td.cleanup)
        self.repo = Path(self._td.name)
        tasks = self.repo / "tasks"
        tasks.mkdir()
        (tasks / "shimen.json").write_text(
            json.dumps({"task": [{"name": "师门任务", "entry": "shimen_renwu"}]}, ensure_ascii=False),
            encoding="utf-8",
        )
        (tasks / "zhuogui.json").write_text(
            json.dumps({"task": [{"name": "捉鬼任务", "entry": "zhuogui_hundui"}]}, ensure_ascii=False),
            encoding="utf-8",
        )

    def test_load_tasks(self) -> None:
        tasks = load_tasks(self.repo)
        self.assertIn(TaskInfo(name="师门任务", entry="shimen_renwu"), tasks)
        self.assertEqual(len(tasks), 2)

    def test_resolve_by_entry_name_and_substring(self) -> None:
        self.assertEqual(resolve_task(self.repo, "shimen_renwu"), "shimen_renwu")
        self.assertEqual(resolve_task(self.repo, "师门任务"), "shimen_renwu")
        self.assertEqual(resolve_task(self.repo, "师门"), "shimen_renwu")
        self.assertEqual(resolve_task(self.repo, "捉鬼"), "zhuogui_hundui")

    def test_resolve_ambiguous_and_unknown(self) -> None:
        with self.assertRaises(ValueError):
            resolve_task(self.repo, "任务")
        with self.assertRaises(ValueError):
            resolve_task(self.repo, "不存在的任务")
        with self.assertRaises(ValueError):
            resolve_task(self.repo, "  ")

    def test_resolve_prefix_tie_break(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td)
            tasks = repo / "tasks"
            tasks.mkdir()
            (tasks / "baotu.json").write_text(
                json.dumps({"task": [{"name": "宝图任务", "entry": "baotu_renwu"}]}, ensure_ascii=False),
                encoding="utf-8",
            )
            (tasks / "wabaotu.json").write_text(
                json.dumps({"task": [{"name": "挖宝图", "entry": "wabaotu_qingli"}]}, ensure_ascii=False),
                encoding="utf-8",
            )
            self.assertEqual(resolve_task(repo, "宝图"), "baotu_renwu")


@unittest.skipUnless(
    (Path(__file__).resolve().parents[3] / "third_party" / "Maa_MHXY_MG" / "tasks").exists(),
    "需要 third_party/Maa_MHXY_MG",
)
class TestRealTasks(unittest.TestCase):
    def test_real_entries(self) -> None:
        repo = Path(__file__).resolve().parents[3] / "third_party" / "Maa_MHXY_MG"
        self.assertEqual(resolve_task(repo, "师门"), "shimen_renwu")
        self.assertEqual(resolve_task(repo, "宝图"), "baotu_renwu")
        self.assertEqual(resolve_task(repo, "帮派签到"), "bangpai_qiandao")
