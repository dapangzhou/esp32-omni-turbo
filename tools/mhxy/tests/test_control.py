import json
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from tools.mhxy.control import ControlService


class FakeJob:
    def __init__(self) -> None:
        self.done = False
        self.succeeded = False


class FakeSession:
    def __init__(self, open_delay: float = 0.0, fail_open: bool = False) -> None:
        self.open_delay = open_delay
        self.fail_open = fail_open
        self.opened = 0
        self.closed = 0
        self.starts: list[str] = []
        self.stops = 0
        self.job: FakeJob | None = None

    def open(self):
        if self.open_delay:
            time.sleep(self.open_delay)
        if self.fail_open:
            raise RuntimeError("open boom")
        self.opened += 1
        return self

    def start_task(self, entry: str):
        self.starts.append(entry)
        self.job = FakeJob()
        return self.job

    def stop_task(self, timeout: float = 3.0) -> None:
        self.stops += 1
        if self.job is not None and not self.job.done:
            self.job.done = True

    def finish(self, ok: bool = True) -> None:
        if self.job is not None:
            self.job.succeeded = ok
            self.job.done = True

    def close(self) -> None:
        self.closed += 1


class TestControlService(unittest.TestCase):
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
        (tasks / "baotu.json").write_text(
            json.dumps({"task": [{"name": "宝图任务", "entry": "baotu_renwu"}]}, ensure_ascii=False),
            encoding="utf-8",
        )
        self.fake = FakeSession()
        self.svc = ControlService(self.repo, port=0, session_factory=lambda: self.fake)
        self.svc.start_http()
        self.addCleanup(self.svc.shutdown)
        self.base = f"http://127.0.0.1:{self.svc.port}"

    def _get(self, path: str) -> tuple[int, dict]:
        try:
            with urllib.request.urlopen(self.base + path, timeout=3) as r:
                return r.status, json.loads(r.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read().decode("utf-8"))

    def _wait(self, pred, timeout: float = 5.0) -> dict:
        deadline = time.time() + timeout
        st: dict = {}
        while time.time() < deadline:
            _, st = self._get("/status")
            if pred(st):
                return st
            time.sleep(0.02)
        self.fail(f"condition not met: {st}")

    def test_health_and_tasks(self) -> None:
        code, data = self._get("/health")
        self.assertEqual((code, data["ok"]), (200, True))
        code, data = self._get("/tasks")
        self.assertEqual(code, 200)
        self.assertIn({"name": "师门任务", "entry": "shimen_renwu"}, data["tasks"])

    def test_start_status_stop_lifecycle(self) -> None:
        code, data = self._get("/start?task=" + urllib.parse.quote("师门"))
        self.assertEqual(code, 200)
        self.assertEqual(data["task"], "shimen_renwu")
        self._wait(lambda st: st.get("state") == "running")
        code, data = self._get("/start?task=shimen_renwu")
        self.assertEqual(code, 409)
        self.assertFalse(data["ok"])
        code, data = self._get("/stop")
        self.assertEqual(code, 200)
        self.assertTrue(data["stopped"])
        st = self._wait(lambda s: s.get("state") == "idle")
        self.assertIsNotNone(st["returncode"])
        self.assertEqual(self.fake.opened, 1)
        self.assertGreaterEqual(self.fake.stops, 1)

    def test_session_reused_across_tasks_without_reopen(self) -> None:
        code, _ = self._get("/start?task=shimen_renwu")
        self.assertEqual(code, 200)
        self.fake.finish(True)
        st = self._wait(lambda s: s.get("state") == "idle")
        self.assertEqual(st["returncode"], 0)

        code, _ = self._get("/start?task=baotu_renwu")
        self.assertEqual(code, 200)
        self._wait(lambda s: s.get("state") == "running" and s.get("task") == "baotu_renwu")
        self.fake.finish(True)
        self._wait(lambda s: s.get("state") == "idle")
        self.assertEqual(self.fake.opened, 1)
        self.assertEqual(self.fake.starts, ["shimen_renwu", "baotu_renwu"])

    def test_failed_task_sets_error_state(self) -> None:
        code, _ = self._get("/start?task=shimen_renwu")
        self.assertEqual(code, 200)
        self.fake.finish(False)
        st = self._wait(lambda s: s.get("state") == "error")
        self.assertEqual(st["returncode"], 1)

    def test_unknown_task_returns_400(self) -> None:
        code, data = self._get("/start?task=" + urllib.parse.quote("不存在"))
        self.assertEqual(code, 400)
        self.assertFalse(data["ok"])

    def test_prewarm_opens_session_before_first_task(self) -> None:
        fake = FakeSession()
        svc = ControlService(self.repo, port=0, session_factory=lambda: fake)
        svc.start_http()
        self.addCleanup(svc.shutdown)
        svc.prewarm()
        deadline = time.time() + 2.0
        while fake.opened == 0 and time.time() < deadline:
            time.sleep(0.01)
        self.assertEqual(fake.opened, 1)

    def test_session_open_failure_returns_500(self) -> None:
        bad = FakeSession(fail_open=True)
        svc = ControlService(self.repo, port=0, session_factory=lambda: bad)
        svc.start_http()
        self.addCleanup(svc.shutdown)
        base = f"http://127.0.0.1:{svc.port}"
        with self.assertRaises(urllib.error.HTTPError) as cm:
            urllib.request.urlopen(base + "/start?task=shimen_renwu", timeout=3)
        self.assertEqual(cm.exception.code, 500)
        self.assertEqual(bad.closed, 1)


if __name__ == "__main__":
    unittest.main()
