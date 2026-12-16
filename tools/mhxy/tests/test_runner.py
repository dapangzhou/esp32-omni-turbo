import json
import os
import signal
import tempfile
import threading
import time
import unittest
from pathlib import Path

from tools.mhxy.config import mhxy_repo_dir
from tools.mhxy.runner import MhxySession, main, resource_paths, run_session


class FakeJob:
    def __init__(self, ok: bool = True) -> None:
        self.done = True
        self.succeeded = ok

    def wait(self):
        return self


class FakeTasker:
    def __init__(self) -> None:
        self.entries: list[str] = []
        self.stop_called = False

    def post_task(self, entry):
        self.entries.append(entry)
        return FakeJob(True)

    def post_stop(self):
        self.stop_called = True
        return FakeJob(True)


class TestRunnerHelpers(unittest.TestCase):
    def test_resource_paths(self) -> None:
        repo = Path("/tmp/mhxy")
        self.assertEqual(resource_paths(repo, "官方混服"), [repo / "resource/base"])
        self.assertEqual(
            resource_paths(repo, "官服"),
            [repo / "resource/base", repo / "resource/NeteaseServer"],
        )
        with self.assertRaises(ValueError):
            resource_paths(repo, "不存在")

    def test_resource_paths_native_adds_notch_overlay(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td)
            notch = repo / "resource" / "notch"
            notch.mkdir(parents=True)
            self.assertIn(notch, resource_paths(repo, "官方混服", native_view=True))
            self.assertNotIn(notch, resource_paths(repo, "官方混服", native_view=False))

    def test_session_run_with_fake_tasker(self) -> None:
        sess = MhxySession(Path("/tmp/mhxy"))
        sess.tasker = FakeTasker()
        res = sess.run("shimen_renwu")
        self.assertEqual(res, {"ok": True, "entry": "shimen_renwu", "status": "succeeded"})
        sess.close()
        self.assertTrue(sess.tasker.stop_called)

    def test_session_start_task_and_stop_task(self) -> None:
        sess = MhxySession(Path("/tmp/mhxy"))
        sess.tasker = FakeTasker()
        job = sess.start_task("shimen_renwu")
        self.assertTrue(job.done)
        self.assertEqual(sess.tasker.entries, ["shimen_renwu"])
        sess.stop_task(0.1)
        self.assertTrue(sess.tasker.stop_called)

    def test_cli_list(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tasks = Path(td) / "tasks"
            tasks.mkdir()
            (tasks / "a.json").write_text(
                json.dumps({"task": [{"name": "师门任务", "entry": "shimen_renwu"}]}, ensure_ascii=False),
                encoding="utf-8",
            )
            import io
            from contextlib import redirect_stdout

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = main(["list", "--repo", td])
            self.assertEqual(rc, 0)
            payload = json.loads(buf.getvalue())
            self.assertEqual(payload["tasks"], [{"name": "师门任务", "entry": "shimen_renwu"}])

    def test_sigterm_unwinds_session_and_closes(self) -> None:
        class FakeSession:
            def __init__(self) -> None:
                self.closed = False

            def __enter__(self):
                return self

            def __exit__(self, exc_type, exc, tb) -> None:
                self.closed = True

            def run(self, entry: str, timeout=None) -> dict:
                for _ in range(100):
                    time.sleep(0.02)
                return {"ok": True, "entry": entry, "status": "succeeded"}

        fake = FakeSession()
        timer = threading.Timer(0.05, lambda: os.kill(os.getpid(), signal.SIGTERM))
        timer.start()
        try:
            with self.assertRaises(SystemExit) as cm:
                run_session(lambda: fake, "x")
            self.assertEqual(cm.exception.code, 128 + signal.SIGTERM)
            self.assertTrue(fake.closed)
        finally:
            timer.cancel()

    def test_run_timeout_posts_stop(self) -> None:
        class PendingJob:
            def __init__(self) -> None:
                self.done = False
                self.succeeded = False

            def wait(self):
                return self

        class TimeoutTasker:
            def __init__(self) -> None:
                self.entries: list[str] = []
                self.stop_called = False
                self.job = PendingJob()

            def post_task(self, entry: str):
                self.entries.append(entry)
                return self.job

            def post_stop(self):
                self.stop_called = True
                self.job.done = True
                return self.job

        tasker = TimeoutTasker()
        sess = MhxySession(Path("/tmp/mhxy"))
        sess.tasker = tasker
        res = sess.run("shimen_renwu", timeout=0.05)
        self.assertEqual(res, {"ok": False, "entry": "shimen_renwu", "status": "timeout"})
        self.assertTrue(tasker.stop_called)
        self.assertEqual(tasker.entries, ["shimen_renwu"])


@unittest.skipUnless(
    (mhxy_repo_dir() / "resource" / "base").exists(),
    "需要 third_party/Maa_MHXY_MG",
)
class TestRealResourceBundle(unittest.TestCase):
    def test_bundles_load_in_maafw(self) -> None:
        from maa.resource import Resource

        res = Resource()
        for p in resource_paths(mhxy_repo_dir(), "官服"):
            self.assertTrue(res.post_bundle(p).wait().succeeded, str(p))
