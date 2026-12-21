"""在静止实景中分开量化高光和两像素网纹。输入 WindowsUvcAcceptance 保存的原始 JPEG 与事件清单，输出诊断 JSON。"""
import argparse
import hashlib
import json
from pathlib import Path
import re

import numpy as np
from PIL import Image

from grid_metrics import image_y, measure


def frame_metrics(y):
    """统计 JPEG 亮度高端的面积。Y 达到 250 提示细节压缩，不能据此判定传感器饱和。"""
    rows = []
    m = measure(y, rows)
    central = y[216:864, 384:1536]  # 画面中央 60% 宽、60% 高
    m.update(y255_pct=float((y == 255).mean() * 100),
             central60_bright_pct=float((central >= 250).mean() * 100),
             central60_y255_pct=float((central == 255).mean() * 100),
             central60_mean=float(central.mean()), mean_y=float(y.mean()))
    # 与 grid_metrics 共用 24×24 局部四相定义及亮度、边缘排除条件。
    tiles = np.array([(r["mean"], r["delta"], r["flat"]) for r in rows])
    return m, tiles.T.reshape(3, 45, 80)


def persistent_grid(frames):
    """只找至少三帧同位置同符号的局部网纹候选。静止的细密实物纹理仍需平场复核。"""
    if len(frames) < 3:
        return {"status": "TOO_FEW_FRAMES"}
    mean, delta, flat = np.stack(frames, axis=1)
    valid = flat.all(axis=0) & (np.ptp(mean, axis=0) <= 10)
    # 每帧均达到的交替幅度下界。符号翻转、闪烁、明暗变化过大都不能作为固定网纹。
    score = np.where(valid, np.maximum(delta.min(axis=0), -delta.max(axis=0)), 0)
    signed = np.sign(delta[0]) * np.maximum(score, 0)
    # 48×48 中至少三个相邻平坦块同号，单点和孤立细线均不入选。
    windows = np.lib.stride_tricks.sliding_window_view(signed, (2, 2)).reshape(44, 79, 4)
    ordered = np.sort(windows, axis=-1)
    strength = np.maximum(0, np.maximum(ordered[..., 1], -ordered[..., 2]))
    cover = np.lib.stride_tricks.sliding_window_view(valid, (2, 2)).sum(axis=(-1, -2)) >= 3
    result = {"status": "DIAGNOSTIC" if cover.any() else "NO_FLAT_SUPPORT",
              "eligible_windows": int(cover.sum()), "windows_ge5": int((strength >= 5).sum())}
    if cover.any():
        result["peak48"] = float(strength.max())
        if strength.max() > 0:
            i, j = np.unravel_index(strength.argmax(), strength.shape)
            result.update(x=int(j*24), y=int(i*24), sign=1 if ordered[i, j, 1] > 0 else -1)
    return result


def inspect(directory):
    """逐帧比对采集事件、长度和 SHA-256。把一组的首尾控制值与诊断数值一并保存。"""
    records, states, groups = {}, {}, {}
    with (directory / "events.jsonl").open(encoding="utf-8-sig") as log:
        for line in log:
            event = json.loads(line)
            action, data = event["action"], event["data"]
            if action == "original_mjpeg":
                name = data["file"]
                if Path(name).name != name or name in records:
                    raise ValueError(f"采集清单文件名异常或重复 {name}")
                records[name] = data
                groups.setdefault(re.sub(r"_\d+$", "", Path(name).stem), []).append(name)
            elif action.endswith(("_state", "_end")):
                states[action] = data
    if not records:
        raise ValueError(f"清单没有相机原帧 {directory}")
    actual = {f.name for f in directory.iterdir() if f.suffix.lower() in (".jpg", ".jpeg") and f.is_file()}
    if actual != set(records):
        raise ValueError(f"目录与采集清单不符 {directory}")
    result = {}
    for key, files in groups.items():
        frames, maps, seen = [], [], set()
        for name in files:
            path = directory / name
            y, digest = image_y(path)
            if (path.stat().st_size != records[name]["bytes"]
                    or digest != records[name]["sha256"].lower()):
                raise ValueError(f"与采集清单不符 {path}")
            m, tiles = frame_metrics(y)
            # 预览可能因 USB 载荷降档。换固件后先核对量化表与采样，再比较锐度和网纹。
            with Image.open(path) as photo:
                quant = hashlib.sha256(json.dumps(photo.quantization, sort_keys=True).encode()).hexdigest()
                m.update(quant_sha256=quant, dc=photo.quantization[0][0], sampling=photo.layer)
            frames.append(dict(file=name, sha256=digest, **m))
            if digest not in seen:
                seen.add(digest)
                maps.append(tiles)
        avg = {k: float(np.mean([f[k] for f in frames])) for k in (
            "mean_y", "bright_pct", "y255_pct", "central60_bright_pct", "central60_y255_pct",
            "central60_mean", "span96", "center_span", "bl_delta", "bl_mean", "bl_flat_pct")}
        grid = persistent_grid(maps)
        result[key] = dict(start=states.get(key+"_state"), end=states.get(key+"_end"),
                           frames=frames, distinct_frames=len(maps), mean=avg, persistent=grid)
        peak = format(grid["peak48"], ".2f") if "peak48" in grid else "n/a"
        print(f"{directory.name}/{key} n={len(maps)} Y>=250={avg['bright_pct']:.3f}% "
              f"central60={avg['central60_bright_pct']:.3f}% max96={avg['span96']:.2f} "
              f"BL={avg['bl_delta']:+.2f} C={avg['center_span']:.2f} "
              f"persistent48={peak} windows>=5={grid.get('windows_ge5', 'n/a')}")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", type=Path, nargs="+", help="每次采集所在目录")
    parser.add_argument("--out", type=Path, required=True, help="新建 JSON，不能覆盖已有记录")
    args = parser.parse_args()
    data = {str(directory.resolve()): inspect(directory) for directory in args.runs}
    with args.out.open("x", encoding="utf-8") as dst:
        json.dump(dict(scope="DIAGNOSTIC_ONLY", runs=data), dst, indent=2, ensure_ascii=False)


if __name__ == "__main__":
    main()
