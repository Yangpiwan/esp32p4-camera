"""用合成亮度矩阵验证高光、边缘、临时噪点与持续网纹的判别。"""
import unittest

import numpy as np

from uvc_highlight_grid import frame_metrics, persistent_grid


class HighlightGridTests(unittest.TestCase):
    def setUp(self):
        self.y = np.full((1080, 1920), 100., dtype=np.float32)

    def test_bright_plateau_and_line(self):
        self.y[456:626, 812:1116] = 250
        self.y[460:610, 830:1080] = 255
        self.y[888, :] = 230
        m, tile = frame_metrics(self.y)
        self.assertAlmostEqual(m["central60_bright_pct"], 100 * 170 * 304 / (648 * 1152))
        self.assertAlmostEqual(m["y255_pct"], 100 * 150 * 250 / self.y.size)
        self.assertEqual(persistent_grid([tile]*3)["windows_ge5"], 0)

    def test_stable_corner_only(self):
        self.y += np.linspace(-15, 15, 1920, dtype=np.float32)
        original = self.y.copy()
        clean = frame_metrics(original)[1]
        self.y[984::2, 1:96:2] += 8
        self.y[985::2, :96:2] -= 8
        grid = frame_metrics(self.y)[1]
        reverse = frame_metrics(2*original - self.y)[1]
        result = persistent_grid([grid]*3)
        self.assertEqual(result["windows_ge5"], 9)
        self.assertAlmostEqual(result["peak48"], 16, places=4)
        self.assertEqual(result["sign"], 1)
        for control in (clean, reverse, frame_metrics(self.y+20)[1]):
            self.assertEqual(persistent_grid([grid, grid, control])["windows_ge5"], 0)

    def test_unusable(self):
        tile = frame_metrics(self.y*0)[1]
        self.assertEqual(persistent_grid([tile]*2)["status"], "TOO_FEW_FRAMES")
        self.assertEqual(persistent_grid([tile]*3)["status"], "NO_FLAT_SUPPORT")

    def test_strong_texture(self):
        self.y[:, 0::8] += 100
        self.y[:, 1::8] += 100
        tile = frame_metrics(self.y)[1]
        self.assertEqual(persistent_grid([tile]*5)["status"], "NO_FLAT_SUPPORT")


if __name__ == "__main__":
    unittest.main()
