"""复核原始 MJPEG。只用 52 复拍组的前半帧定位，留出后半帧检查漂移。
各帧最多作两像素整数平移，不插值。对照失败仍保留诊断量，不输出增幅。
"""
# 先确定区域再看复拍差异。固定取样位置能避免把镜头位移造成的纹理变化计入锐化效果。
import argparse
import json
from pathlib import Path

import numpy as np

from grid_metrics import image_y
from uvc_image_evidence import frame_groups
from uvc_scene_metrics import blocks


# 内部静态台架筛选值，亮度单位为 8 bit Y。可比性与产品画质验收分开。
LIMITS = dict(shift_px=2, delta_y=3, coarse_mae=3, registration_rmse=8, drift_pct=7)
SCALES = (1, 2, 4)
KEYS = ('0', '52', '128', '192', '255', '52_repeat')


def validate_capture(record, groups):
    """读回值、自动状态和 JPEG 压缩条件必须可比，检查复拍组与首拍是否独立。"""
    issues = []
    meta = record['capture']
    if (not record['sha_checked'] or meta.get('source') != 'hardware_uvc_directshow'
            or meta.get('exit_code') != 0 or not meta.get('restoration_verified')
            or 'sharpness' not in (meta.get('passed_cases') or [])):
        issues.append('missing or unsuccessful capture proof')
    state52 = groups['52']['state']
    others = lambda state: {k: v for k, v in state.items() if k != 'sharpness'}
    tables = set()
    for name, group in groups.items():
        state = group['state']
        if (state.get('sharpness', {}).get('value') != int(name.split('_')[0])
                or others(state) != others(state52)
                or any(state.get(k, {}).get('flags') != 2 for k in ('exposure', 'gain', 'wb'))):
            issues.append(name + ' control mismatch or automatic gain/exposure/WB')
        if group['unique'] < 2:
            issues.append(name + ' insufficient unique frames')
        tables.update((f['quant_sha256'], str(f['sampling'])) for f in group['frames'])
    if len(tables) != 1:
        issues.append('JPEG quantization or sampling changed')
    ref = {f['sha256'] for f in groups['52_repeat']['frames']}
    if any(f['sha256'] in ref for k, g in groups.items() if k != '52_repeat' for f in g['frames']):
        issues.append('reused reference frame')
    return issues


def registration(reference):
    """按参考强边附近的 4×4 均值估计平移，外圈 ±3 用来拒绝过大位移。"""
    q = blocks(reference, 4)
    strength = np.hypot(q[1:-1, 2:] - q[1:-1, :-2], q[2:, 1:-1] - q[:-2, 1:-1])
    iy, ix = np.where(strength >= max(np.percentile(strength, 94), 6.))
    if iy.size < 16:
        return None
    y, x = 4 * (iy + 1), 4 * (ix + 1)
    target = q[iy + 1, ix + 1]

    def match(frame):
        integral = np.pad(frame.cumsum(0, dtype=np.float64).cumsum(1), ((1, 0), (1, 0)))
        def loss(j, i):
            y1, x1 = y + j, x + i
            sums = (integral[y1+4, x1+4] - integral[y1+4, x1]
                    - integral[y1, x1+4] + integral[y1, x1])
            return float(np.var(sums / 16 - target))
        radius = LIMITS['shift_px'] + 1
        offsets = range(-radius, radius + 1)
        error, _, dx, dy = min((loss(j, i), i*i+j*j, i, j) for j in offsets for i in offsets)
        return dx, dy, error ** .5
    return match


def crop(y, dx=0, dy=0):
    """所有组使用同一块有效视野，固定裁掉四边各 12 像素。"""
    return y[12+dy:dy-12, 12+dx:dx-12]


def masks(reference, scale):
    """参考图独立决定亮暗方向和均匀区域。被测档位不参与挑选强边。"""
    h, w = reference.shape
    areas = blocks(reference, 4).reshape(h//24, 6, w//24, 6)
    avg = areas.mean((1, 3))
    flat = (avg >= 35) & (avg <= 220) & (np.ptp(areas, axis=(1, 3)) <= 12)
    # 平坦区去掉每块边沿一圈，保证计算四邻域残差时不跨入未知区域。
    side = 24 // scale
    inside = np.ones((side, side), dtype=bool)
    inside[[0, -1], :] = inside[:, [0, -1]] = False
    noise = np.kron(flat, inside)[1:-1, 1:-1]
    q = blocks(reference, scale)
    gx = q[1:-1, 2:] - q[1:-1, :-2]
    gy = q[2:, 1:-1] - q[:-2, 1:-1]
    mag = np.hypot(gx, gy)
    edge = (mag >= max(np.percentile(mag, 98), 6.)) & ~noise
    if edge.sum() < 32 or noise.sum() < 32:
        return None
    return edge, gx[edge] / mag[edge], gy[edge] / mag[edge], noise


def metrics(frames, mask, scale):
    """计算固定方向有符号梯度，以及平坦区多帧亮度、高通残差的时域标准差。"""
    edge, nx, ny, noise = mask
    scores, luma, residual = [], [], []
    for frame in frames:
        z = blocks(frame, scale) if scale != 1 else frame
        gx = z[1:-1, 2:] - z[1:-1, :-2]
        gy = z[2:, 1:-1] - z[:-2, 1:-1]
        scores.append(float((gx[edge]*nx + gy[edge]*ny).mean()))
        center = z[1:-1, 1:-1]
        luma.append(center[noise])
        residual.append((center - .25*(z[1:-1, 2:]+z[1:-1, :-2]+z[2:, 1:-1]+z[:-2, 1:-1]))[noise])
    def rms(values):
        return float(np.sqrt(np.var(values, axis=0, ddof=1).mean())) if len(values) >= 2 else None
    return dict(edge=float(np.mean(scores)), per_frame=scores, noise_y=rms(luma),
                noise_highpass=rms(residual), flat_pixels=int(noise.sum()))


def analyze(groups, initial_issues=()):
    """只比较 52 和 255 两个实拍组。复拍组后半帧验证相机是否回到初始状态。"""
    issues = list(initial_issues)
    out = dict(status='inconclusive', issues=issues, limits=LIMITS, gain_pct=None,
               groups={}, reference_edges={}, reference='52_repeat first half', drift_pct={})
    if not {'52', '52_repeat', '255'} <= groups.keys() or min(map(len, groups.values())) < 2:
        issues.append('missing group or fewer than two frames')
        return out
    cut = len(groups['52_repeat']) // 2
    out['reference_frames'] = cut
    reference = np.mean(groups['52_repeat'][:cut], axis=0, dtype=np.float32)
    match = registration(reference)
    roi = crop(reference)
    fixed = {f'{s}x': masks(roi, s) for s in SCALES}
    if match is None or any(mask is None for mask in fixed.values()):
        issues.append('insufficient edges or flat pixels')
        return out
    out['reference_edges'] = {s: int(mask[0].sum()) for s, mask in fixed.items()}
    baseline = blocks(roi, 24)
    for name, frames in groups.items():
        aligned, shifts = [], []
        for i, frame in enumerate(frames):
            dx, dy, rmse = match(frame)
            arr = crop(frame, dx, dy).astype(np.float32, copy=False)
            delta = blocks(arr, 24) - baseline
            dy_mean, mae = float(delta.mean()), float(np.abs(delta).mean())
            shifts.append(dict(dx=dx, dy=dy, rmse=rmse, delta_y=dy_mean, coarse_mae=mae))
            if max(abs(dx), abs(dy)) > LIMITS['shift_px'] or rmse > LIMITS['registration_rmse']:
                issues.append(f'{name}[{i+1}] displacement or scene change')
            if abs(dy_mean) > LIMITS['delta_y'] or mae > LIMITS['coarse_mae']:
                issues.append(f'{name}[{i+1}] illumination or layout change')
            if name != '52_repeat' or i >= cut:
                aligned.append(arr)
            elif dx or dy:
                issues.append('motion within reference')
        group = dict(registration=shifts, scored_frames=len(aligned))
        for s in SCALES:
            key = f'{s}x'
            group[key] = metrics(aligned, fixed[key], s)
        out['groups'][name] = group
    gains = {}
    for s in fixed:
        base = out['groups']['52'][s]['edge']
        if base <= 1.:
            issues.append(s + ' insufficient baseline response')
            continue
        drift = 100 * (out['groups']['52_repeat'][s]['edge'] / base - 1)
        out['drift_pct'][s] = drift
        if abs(drift) > LIMITS['drift_pct']:
            issues.append(s + ' baseline drift')
        gains[s] = 100 * (out['groups']['255'][s]['edge'] / base - 1)
    if not issues:
        out.update(status='comparable', gain_pct=gains)
    return out


def inspect_run(folder):
    """按采集日志复核每张图的 SHA-256。复读亮度时再次比对以防文件更换。"""
    record, _ = frame_groups(folder)
    groups = {k: record['groups']['sharpness_'+k] for k in KEYS if 'sharpness_'+k in record['groups']}
    if not {'52', '52_repeat', '255'} <= groups.keys():
        return analyze({})
    issues = validate_capture(record, groups)
    samples = {}
    for name, g in groups.items():
        samples[name] = []
        for row in g['frames']:
            y, digest = image_y(folder / row['file'])
            if row['sha256'] != digest:
                raise ValueError('frame changed during analysis ' + row['file'])
            samples[name].append(y.astype(np.float32))
    result = analyze(samples, issues)
    result.update(folder=str(folder.resolve()), capture=record['capture'], sha_checked=record['sha_checked'],
                  controls=groups['52']['state'],
                  frames={k: [f['file'] for f in g['frames']] for k, g in groups.items()})
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', type=Path)
    parser.add_argument('--out', type=Path)
    args = parser.parse_args()
    report = inspect_run(args.folder)
    content = json.dumps(report, allow_nan=False, ensure_ascii=False, indent=2)
    if args.out:
        args.out.write_text(content + '\n', encoding='utf-8')
    else:
        print(content)
