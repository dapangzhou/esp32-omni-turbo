import unittest
from pathlib import Path

import cv2
import numpy as np

from tools.mhxy.assistant import ASSETS_DIR, AutoAssistant


class FakeDevice:
    def __init__(self) -> None:
        self.clicks: list[tuple[int, int]] = []

    def click(self, x: int, y: int) -> None:
        self.clicks.append((x, y))


def canvas_with(template_name: str, x: int, y: int) -> np.ndarray:
    img = np.zeros((720, 1280, 3), dtype=np.uint8)
    tpl = cv2.imread(str(ASSETS_DIR / template_name))
    h, w = tpl.shape[:2]
    img[y : y + h, x : x + w] = tpl
    return img


class TestAutoAssistant(unittest.TestCase):
    def setUp(self) -> None:
        self.dev = FakeDevice()
        self.assistant = AutoAssistant(controller=None, device=self.dev)

    def test_blank_screen_does_nothing(self) -> None:
        self.assertEqual(self.assistant.poll_once(np.zeros((720, 1280, 3), dtype=np.uint8)), "")
        self.assertEqual(self.dev.clicks, [])

    def test_battle_attack_click_and_cooldown(self) -> None:
        img = canvas_with("attack_btn_full.png", 1088, 625)
        self.assertEqual(self.assistant.poll_once(img), "battle_attack")
        self.assertEqual(self.dev.clicks, [(1122, 684)])
        self.assertEqual(self.assistant.poll_once(img), "")
        self.assertEqual(len(self.dev.clicks), 1)

    def test_pet_panel_priority_clicks_pet_attack(self) -> None:
        img = canvas_with("pet_title.png", 985, 275)
        tpl = cv2.imread(str(ASSETS_DIR / "attack_btn_full.png"))
        img[625 : 625 + tpl.shape[0], 1088 : 1088 + tpl.shape[1]] = tpl
        self.assertEqual(self.assistant.poll_once(img), "pet_auto_attack")
        self.assertEqual(self.dev.clicks, [(992, 516)])

    def test_skip_story_confirm_click(self) -> None:
        img = canvas_with("skip_confirm.png", 735, 482)
        self.assertEqual(self.assistant.poll_once(img), "skip_story")
        self.assertEqual(self.dev.clicks, [(776, 507)])


if __name__ == "__main__":
    unittest.main()
