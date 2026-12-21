"""验证 1920×1080 相机原始 JPEG 中的奇偶网纹。只读照片，结果另写 CSV。"""
import unittest
import numpy as np
import grid_metrics as gm


class GridMetricsTests(unittest.TestCase):
    def setUp(self):
        self.y = np.full((1080, 1920), 130., dtype=np.float32)

    def test_flat_is_not_a_proof_of_improvement(self):
        current = gm.measure(self.y)
        self.assertEqual(gm.grade(current)[0], "PASS")
        self.assertEqual(gm.grade(current, current)[0], "INCONCLUSIVE")
        self.assertAlmostEqual(current["span96"], 0)

    def test_signed_pattern_and_reference(self):
        # 保持每 2×2 块平均亮度不变，分别在左上和左下叠加反向网纹。
        self.y[:96:2, 1:96:2] += 14
        self.y[1:96:2, :96:2] -= 14
        self.y[-96::2, 1:96:2] -= 9
        self.y[-95::2, :96:2] += 9
        ref = gm.measure(self.y)
        self.assertEqual(ref["tl_delta"], 28)
        self.assertEqual(ref["bl_delta"], -18)
        self.assertEqual(ref["span96"], 28)
        self.assertEqual(ref["center_span"], 0)
        self.assertEqual(gm.grade(ref)[0], "FAIL")
        self.assertEqual(gm.grade(gm.measure(self.y*0 + 130), ref)[0], "PASS")
        self.assertEqual(gm.grade(gm.measure(self.y*0 + 135), ref)[0], "INCONCLUSIVE")

    def test_reject_black_white_and_texture(self):
        for index in (0,255):
            self.assertEqual(gm.grade(gm.measure(self.y * 0 + index))[0], "INCONCLUSIVE")
        self.y[:, 0::8] -= 100
        self.y[:, 1::8] -= 100
        self.assertEqual(gm.grade(gm.measure(self.y))[0], "INCONCLUSIVE")

    def test_local_cluster_and_slope(self):
        self.y += np.linspace(-20., 20., self.y.shape[1], dtype=np.float32)
        self.assertLess(abs(gm.measure(self.y)["max_local_delta"]), .001)
        self.y[48:96:2, 49:96:2] += 7
        self.y[49:96:2, 48:96:2] -= 7
        m = gm.measure(self.y)
        self.assertLess(m["span96"], 5)
        self.assertEqual(gm.grade(m)[0], "FAIL")

    def test_bad_image_size_and_bad_values(self):
        for y in (self.y[:, ::2], self.y + 200, self.y * np.nan):
            with self.assertRaises(ValueError):
                gm.measure(y)

    def test_must_meet_relative_gate(self):
        self.y[:240:2, 1:240:2] += 6
        self.y[1:240:2, :240:2] -= 6
        ref = gm.measure(self.y)
        self.assertEqual(gm.grade(gm.measure(130 + .3 * (self.y - 130)), ref)[0], "FAIL")
        self.assertEqual(gm.grade(gm.measure(130 + .2 * (self.y - 130)), ref)[0], "PASS")


if __name__ == "__main__":
    unittest.main()
