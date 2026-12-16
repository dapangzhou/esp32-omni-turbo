import json
import tempfile
import unittest
from pathlib import Path

from tools.mhxy.config import mhxy_repo_dir
from tools.mhxy.tuning import build_fast_overrides


class TestFastOverrides(unittest.TestCase):
    def test_clamps_delays_and_patches_shimen(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            repo = Path(td)
            pdir = repo / "resource" / "base" / "pipeline"
            pdir.mkdir(parents=True)
            (pdir / "a.json").write_text(
                json.dumps(
                    {
                        "slow": {"pre_delay": 1000, "post_delay": 7000, "next": ["x"]},
                        "fast": {"pre_delay": 100},
                        "shimen_renwu2_dianji": {"expected": ["师门任务"], "pre_delay": 500},
                        "师门任务单次点击-坐标-15秒10次": {
                            "recognition": "Custom",
                            "attach": {"mode": "duration", "sec": 15},
                        },
                    },
                    ensure_ascii=False,
                ),
                encoding="utf-8",
            )
            ov = build_fast_overrides(repo)
            self.assertEqual(ov["slow"]["pre_delay"], 200)
            self.assertEqual(ov["slow"]["post_delay"], 200)
            self.assertNotIn("fast", ov)
            self.assertEqual(ov["shimen_renwu2_dianji"]["expected"], ["师门任务", "师门历练"])
            self.assertEqual(ov["shimen_renwu2_dianji"]["pre_delay"], 200)
            self.assertEqual(ov["师门任务单次点击-坐标-15秒10次"]["attach"], {"mode": "duration", "sec": 2.0})
            self.assertEqual(ov["shimen_renwu"]["next"], ["shimen_renwu_new"])
            self.assertFalse(ov["师门完成-九转天阶遮挡"]["enabled"])

    def test_real_resource_accepts_overrides(self) -> None:
        repo = mhxy_repo_dir()
        if not (repo / "resource" / "base").exists():
            self.skipTest("需要 third_party/Maa_MHXY_MG")
        from maa.resource import Resource

        res = Resource()
        self.assertTrue(res.post_bundle(repo / "resource" / "base").wait().succeeded)
        self.assertTrue(res.override_pipeline(build_fast_overrides(repo)))


if __name__ == "__main__":
    unittest.main()
