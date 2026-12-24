"""离线合成帧只验证计算逻辑，不作为相机成像证据。"""
# 只改变已知的噪声、位置或对照条件，用来检查统计逻辑是否拒绝不可靠的对比。
import unittest
import numpy as np

from sharp_independent import analyze, validate_capture


class IndependentSharpnessTest(unittest.TestCase):
    def setUp(self):
        # 交错明暗方块同时提供水平边、垂直边和平坦区。
        yy, xx = np.indices((240, 288))
        z = (((xx + 3) // 48 + (yy + 5) // 48) % 2).astype('f')
        self.target = 110 + 20 * z
        self.groups = {key: np.repeat(self.target[None], 4, 0)
                       for key in ('52', '255', '52_repeat')}

    def test_independent_signed_gain(self):
        self.groups['255'] += (self.groups['255'] - 120) / 4
        result = analyze(self.groups)
        self.assertEqual(result['status'], 'comparable', result['issues'])
        for scale in ('1x', '2x', '4x'):
            self.assertAlmostEqual(result['gain_pct'][scale], 25., places=3)
        self.groups['255'] = 240 - self.groups['52']
        reversed_result = analyze(self.groups)
        self.assertEqual(reversed_result['status'], 'inconclusive')
        self.assertEqual(result['reference_edges'], reversed_result['reference_edges'])

    def test_integer_shift_and_rejection(self):
        self.groups['255'] = np.roll(self.groups['255'], (1, -1), axis=(1, 2))
        result = analyze(self.groups)
        self.assertEqual(result['status'], 'comparable', result['issues'])
        self.assertAlmostEqual(result['gain_pct']['1x'], 0.)
        self.groups['255'] = np.roll(self.groups['255'], 6, axis=1)
        self.assertIsNone(analyze(self.groups)['gain_pct'])

    def test_light_drift_and_insufficient_texture(self):
        self.groups['255'][0] += 8
        self.assertIsNone(analyze(self.groups)['gain_pct'])
        self.groups['255'][0] -= 8
        self.groups['52_repeat'][-2:] += (self.groups['52_repeat'][-2:] - 120) / 5
        self.assertIsNone(analyze(self.groups)['gain_pct'])
        self.groups['52_repeat'].fill(100)
        self.assertIsNone(analyze(self.groups)['gain_pct'])

    def test_flat_noise(self):
        rng = np.random.default_rng(1)
        self.groups['255'] += rng.standard_normal(self.groups['255'].shape)
        result = analyze(self.groups)
        self.assertAlmostEqual(result['groups']['255']['1x']['noise_y'], 1., delta=.04)
        self.assertAlmostEqual(result['groups']['255']['2x']['noise_y'], .5, delta=.04)

    def test_metadata_mismatch(self):
        record = {'capture': {'source': 'hardware_uvc_directshow', 'exit_code': 0,
                              'restoration_verified': True, 'passed_cases': ['sharpness']},
                  'sha_checked': True}
        groups = {}
        for key in self.groups:
            state = {k: {'value': 1, 'flags': 2} for k in ('exposure', 'gain', 'wb')}
            state['sharpness'] = {'value': int(key.split('_')[0]), 'flags': 2}
            groups[key] = {'state': state, 'unique': 4,
                           'frames': [{'quant_sha256': 'q', 'sampling': [1], 'sha256': f'{key}_{i}'}
                                      for i in range(4)]}
        self.assertFalse(validate_capture(record, groups))
        groups['255']['frames'][1]['quant_sha256'] = 'r'
        self.assertTrue(validate_capture(record, groups))
        groups['255']['frames'][1]['quant_sha256'] = 'q'
        groups['52']['state']['gain']['flags'] = 1
        self.assertTrue(validate_capture(record, groups))


if __name__ == '__main__':
    unittest.main()
