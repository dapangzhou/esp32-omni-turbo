import json
import sys
import tempfile
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from tools.mhxy.control import ControlService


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
        self.svc = ControlService(
            self.repo,
            port=0,
            cmd_builder=lambda entry: [
                sys.executable, "-u", "-c",
                "import sys,time; print('run', sys.argv[1], flush=True); time.sleep(10)", entry,
            ],
        )
        self.svc.start_http()
        self.addCleanup(self.svc.shutdown)
        self.base = f"http://127.0.0.1:{self.svc.port}"

    def _get(self, path: str) -> tuple[int, dict]:
        try:
            with urllib.request.urlopen(self.base + path, timeout=3) as r:
                return r.status, json.loads(r.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read().decode("utf-8"))

    def _wait_state(self, target: str, timeout: float = 5.0) -> dict:
        deadline = time.time() + timeout
        st = {}
        while time.time() < deadline:
            _, st = self._get("/status")
            if st.get("state") == target:
                return st
            time.sleep(0.05)
        self.fail(f"state != {target}: {st}")

    def test_health_and_tasks(self) -> None:
        code, data = self._get("/health")
        self.assertEqual((code, data["ok"]), (200, True))
        code, data = self._get("/tasks")
        self.assertEqual(code, 200)
        self.assertEqual(data["tasks"], [{"name": "师门任务", "entry": "shimen_renwu"}])

    def test_start_status_stop_lifecycle(self) -> None:
        code, data = self._get("/start?task=" + urllib.parse.quote("师门"))
        self.assertEqual(code, 200)
        self.assertEqual(data["task"], "shimen_renwu")
        self._wait_state("running")
        code, data = self._get("/start?task=shimen_renwu")
        self.assertEqual(code, 409)
        self.assertFalse(data["ok"])
        code, data = self._get("/stop")
        self.assertEqual(code, 200)
        self.assertTrue(data["stopped"])
        st = self._wait_state("idle")
        self.assertIsNotNone(st["returncode"])

    def test_unknown_task_returns_400(self) -> None:
        code, data = self._get("/start?task=" + urllib.parse.quote("不存在"))
        self.assertEqual(code, 400)
        self.assertFalse(data["ok"])


if __name__ == "__main__":
    unittest.main()
