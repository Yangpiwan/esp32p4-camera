"""读取 SC2336 的 1080p 原始 JPEG，按整帧坐标分析亮度奇偶相位。绝不改写照片。"""
from pathlib import Path
import argparse
import csv
import hashlib
import io
import sys

import numpy as np
from PIL import Image


def image_y(path):
    """直接解码 JPEG 的 Y 平面。防止缩放、自动旋转或二次 RGB 转换改变像素相位。"""
    data = path.read_bytes()
    with Image.open(io.BytesIO(data)) as img:
        if (img.format != "JPEG" or img.size != (1920, 1080)
                or img.mode not in ("L", "RGB") or img.getexif().get(274, 1) != 1):
            raise ValueError(f"{path.name} 请使用未经旋转、编辑的 1920×1080 相机 JPEG")
        img.draft("L", img.size)
        if img.mode != "L":
            raise ValueError(f"{path.name} 无法直接解码 JPEG 亮度")
        return np.array(img, dtype=np.float64), hashlib.sha256(data).hexdigest()


def phase(y):
    """从偶数坐标开始，依次返回偶偶、偶奇、奇偶、奇奇四组均值。"""
    return np.array([y[i::2, j::2].mean() for i in (0, 1) for j in (0, 1)])


def local_phase(tiles):
    """24×24 内四相等重心，避免把斜坡当成交替。返回偶奇减奇偶相位差。"""
    w = np.array([1, 3] + [4] * 20 + [3, 1], dtype=float)
    w /= w[::2].sum()
    a = np.einsum("i,j,abij->ab", w[::2], w[1::2], tiles[:, :, ::2, 1::2])
    b = np.einsum("i,j,abij->ab", w[1::2], w[::2], tiles[:, :, 1::2, ::2])
    return a - b


def extremum(grid, x_key, y_key, value_key):
    """以左上角像素坐标返回绝对值最大的有符号窗口。"""
    row, col = np.unravel_index(abs(grid).argmax(), grid.shape)
    return {x_key: int(col)*24, y_key: int(row)*24, value_key: float(grid[row, col])}


def measure(y, rows=None):
    """汇总整幅图和各区域指标。可选的 rows 接收每块 24×24 局部指标。"""
    y = np.asarray(y, dtype=np.float64)
    if y.shape != (1080, 1920) or not (0 <= y.min() and y.max() <= 255):
        raise ValueError("只分析未经缩放的 1920×1080、0–255 亮度矩阵")
    tiles = y.reshape(45, 24, 80, 24).transpose(0, 2, 1, 3)
    tile_y = tiles.mean((2, 3))
    tile_spread = np.ptp(tiles.reshape(45, 80, 6, 4, 6, 4).mean((3, 5)), axis=(2, 3))
    flat = (tile_y >= 35) & (tile_y <= 220) & (tile_spread <= 30)
    delta = local_phase(tiles)
    # 96×96 以 24 像素滑动，使用与固定角落相同的无权四相定义。
    raw = np.stack([tiles[:, :, i::2, j::2].mean((2, 3))
                    for i in (0, 1) for j in (0, 1)])
    p = np.lib.stride_tricks.sliding_window_view(raw, (4, 4), (1, 2)).mean((-2, -1))
    signed = p[1] - p[2]
    # 相邻 2×2 个小块中至少三块同向，补查面积小于 96×96 的局部网纹。
    group = np.lib.stride_tricks.sliding_window_view(delta, (2, 2)).reshape(44, 79, 4)
    ordered = np.sort(group, axis=-1)
    cluster = np.maximum(0, np.maximum(ordered[:, :, 1], -ordered[:, :, 2]))
    center = phase(y[486:594, 864:1056])
    r = {}
    r.update(extremum(np.ptp(p, axis=0), "span_x", "span_y", "span96"))
    r.update(extremum(signed, "peak_x", "peak_y", "peak_delta96"))
    r.update(extremum(delta, "local_x", "local_y", "max_local_delta"))
    r.update(extremum(cluster, "cluster_x", "cluster_y", "cluster48"))
    r.update(center_span=float(np.ptp(center)), center_mean=float(center.mean()),
             center_delta=float(center[1]-center[2]),
             dark_pct=float((y <= 5).mean()*100), bright_pct=float((y >= 250).mean()*100),
             flat_pct=float(flat.mean()*100), p99_local=float(np.percentile(abs(delta), 99)))
    for name, i, j in (("tl", 0, 0), ("tr", 0, -1), ("bl", -1, 0), ("br", -1, -1)):
        r[name + "_delta"] = float(signed[i, j])
        r[name + "_span"] = float(np.ptp(p[:, i, j]))
        r[name + "_mean"] = float(p[:, i, j].mean())
        ry = slice(0, 4) if i == 0 else slice(-4, None)
        rx = slice(0, 4) if j == 0 else slice(-4, None)
        r[name + "_flat_pct"] = float(flat[ry, rx].mean()*100)
    if rows is not None:
        for i, j in np.ndindex(delta.shape):
            rows.append(dict(x=j*24, y=i*24, mean=tile_y[i,j], delta=delta[i,j],
                             spread4=tile_spread[i,j], flat=int(flat[i,j])))
    return r


def usable(m):
    """只给覆盖全幅、曝光合适的灰面评分。实景或无效曝光保留指标供诊断。"""
    return (60 <= m["center_mean"] <= 200 and m["dark_pct"] + m["bright_pct"] <= 0.2
            and m["flat_pct"] >= 95 and min(m[k+"_flat_pct"] for k in ("tl","tr","bl","br")) >= 90)


def grade(m, ref=None):
    """按独立绝对门槛和可选的同机位对照判断网纹。不作临床比色或清晰度判断。"""
    if not usable(m):
        return "INCONCLUSIVE", "请用曝光合适、铺满视场的均匀灰面复查"
    if ref is not None:
        if not usable(ref) or ref["span96"] < 5:
            return "INCONCLUSIVE", "旧版平场不满足对照条件或未复现网纹"
        if any(abs(m[k+"_mean"]-ref[k+"_mean"]) > 3 for k in ("center","tl","tr","bl","br")):
            return "INCONCLUSIVE", "两次曝光或照明不匹配"
    if m["span96"] >= 5 or m["cluster48"] >= 5 or m["p99_local"] >= 5:
        return "FAIL", "局部交替仍达 5 级"
    if ref is not None and m["span96"] >= .25 * ref["span96"]:
        return "FAIL", "最大四相差未降到对照的四分之一以下"
    return "PASS", "通过本次平场网纹筛查"


def save(path, data):
    """汇总表使用带 BOM 的 UTF-8，供 Windows 表格工具读取。"""
    with path.open("w", encoding="utf-8-sig", newline="") as file:
        out = csv.DictWriter(file, fieldnames=list(data[0]))
        out.writeheader()
        for row in data:
            out.writerow({k: round(v, 5) if isinstance(v, (float,np.floating)) else v
                          for k,v in row.items()})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("images", type=Path, nargs="+", help="原始 JPEG 或只包含待测 JPEG 的目录")
    parser.add_argument("--out", type=Path, required=True, help="新建或空的输出目录")
    parser.add_argument("--flat", action="store_true", help="仅在确认全幅均匀灰面时启用")
    parser.add_argument("--reference", type=Path, help="旧固件同场景全幅灰面 JPEG，仅搭配 --flat")
    args = parser.parse_args()
    if args.reference and not args.flat:
        parser.error("对照需 --flat")
    paths = []
    for p in args.images:
        if p.is_dir():
            paths += sorted(q for q in p.iterdir() if q.is_file() and q.suffix.lower() in (".jpg", ".jpeg"))
        else:
            paths.append(p)
    if not paths:
        parser.error("无 JPEG 输入")
    if args.out.exists() and (not args.out.is_dir() or any(args.out.iterdir())):
        parser.error("结果目录已存在文件，请换用新目录")
    args.out.mkdir(parents=True, exist_ok=True)
    result = []
    ref = None
    status = 0
    for n, p in enumerate(([args.reference] if args.reference else []) + paths):
        y, digest = image_y(p)
        rows = []
        m = measure(y, rows)
        if n == 0 and args.reference:
            ref = m
            state, why = "REFERENCE", "旧版平场"
        elif args.flat:
            state, why = grade(m, ref)
            status = max(status, {"PASS": 0, "FAIL": 1, "INCONCLUSIVE": 2}[state])
        else:
            state, why = "DIAGNOSTIC", "实景只作诊断"
        table = f"tiles_{n+1:02}.csv"
        save(args.out/table, rows)
        result.append(dict(file=p.name, sha256=digest, state=state, reason=why, tiles=table, **m))
        print(f"{state} {p.name} max96={m['span96']:.2f} TL={m['tl_delta']:+.2f} BL={m['bl_delta']:+.2f} C={m['center_span']:.2f}")
    save(args.out/"summary.csv", result)
    return status


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError) as e:
        print(f"无法完成分析 {e}", file=sys.stderr)
        sys.exit(2)
