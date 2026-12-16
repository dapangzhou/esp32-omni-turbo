import json
import tempfile
import unittest
from pathlib import Path

from tools.mhxy.config import REPO_ROOT, mhxy_repo_dir
from tools.mhxy.runner import MhxySession, main, resource_paths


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

    def test_session_run_with_fake_tasker(self) -> None:
        sess = MhxySession(Path("/tmp/mhxy"), screen_mode=False)
        sess.tasker = FakeTasker()
        res = sess.run("shimen_renwu")
        self.assertEqual(res, {"ok": True, "entry": "shimen_renwu", "status": "succeeded"})
        sess.close()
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
