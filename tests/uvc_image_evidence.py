"""对比 WindowsUvcAcceptance 保存的原始 JPEG，逐帧验证 SHA，输出网纹、亮度与色度。
仅读文件，不接触相机。实景只作诊断，必须明确提供同一均匀灰面才能请求平场判断。
"""
import argparse
import csv
import hashlib
import io
import json
from pathlib import Path
import re
import sys

import numpy as np
from PIL import Image

from grid_metrics import grade, measure, phase, usable


def check(ok, message):
    if not ok:
        raise ValueError(message)


def decode(path, expected=None):
    """直接解码亮度和色度，不应用色彩管理、缩放、裁剪、锐化或旋转。"""
    data = path.read_bytes()
    sha = hashlib.sha256(data).hexdigest()
    if expected:
        check(sha == expected["sha256"].lower(), f"SHA-256 不符 {path}")
        check(len(data) == expected.get("bytes", len(data)), f"帧长度不符 {path}")
    check(data.startswith(b"\xff\xd8") and data.endswith(b"\xff\xd9"), f"JPEG 边界错误 {path}")
    with Image.open(io.BytesIO(data)) as im:
        check(im.format == "JPEG" and im.size == (1920, 1080) and im.mode == "RGB"
              and im.getexif().get(274, 1) == 1, f"需要未经旋转的 1920×1080 彩色相机 JPEG {path}")
        tables = json.dumps(im.quantization, sort_keys=True).encode()
        fingerprint = hashlib.sha256(tables).hexdigest()
        dc = im.quantization[0][0]
        sampling = [list(x) for x in im.layer]
        im.draft("YCbCr", im.size)
        check(im.mode == "YCbCr", f"无法直接解码 YCbCr {path}")
        y, cb, cr = [np.asarray(x, dtype=np.float32) for x in im.split()]
    m = measure(y)
    x, top = m["span_x"], m["span_y"]
    four = phase(y[top:top+96, x:x+96]).tolist()
    # 分别保留全图色度幅值、色偏和中央样本。色度幅值不能用于判断牙色或色差。
    center = np.s_[486:594, 864:1056]
    m.update(mean_y=float(y.mean(dtype=np.float64)), sd_y=float(y.std(dtype=np.float64)),
             cb=float(cb.mean(dtype=np.float64)), cr=float(cr.mean(dtype=np.float64)),
             center_cb=float(cb[center].mean()), center_cr=float(cr[center].mean()),
             chroma=float(np.hypot(cb-128, cr-128).mean()),
             inner_y=float(y[216:864, 384:1536].mean()))
    # 对应 5×5 AE 中间九格及其外围，便于检查逆光时主体和背景的变化。
    m["outer_y"] = (25*m["mean_y"] - 9*m["inner_y"]) / 16
    # 先对齐原有 2×2 奇偶周期求均值，再看 60×60 区域亮度，减少网纹对场景比对的影响。
    coarse = y.reshape(18, 60, 32, 60).mean((1, 3), dtype=np.float64)
    return dict(file=path.name, sha256=sha, bytes=len(data), quant_sha256=fingerprint, dc=dc,
                sampling=sampling, phase_at_peak=four, metrics=m, flat_screen=bool(usable(m))), coarse


def frame_groups(directory):
    """用原始采集日志核对帧名、长度、摘要和该组拍摄前的实际读回值。"""
    manifest, states, groups, coarse = {}, {}, {}, {}
    log = directory / "events.jsonl"
    if log.is_file():
        for line in log.read_text(encoding="utf-8-sig").splitlines():
            event = json.loads(line)
            action, data = event["action"], event["data"]
            if action == "original_mjpeg":
                check(data["file"] not in manifest, f"重复帧记录 {data['file']}")
                manifest[data["file"]] = data
            if action.endswith("_state") and isinstance(data, dict):
                states[action[:-6]] = data
    files = sorted(p for p in directory.iterdir() if p.is_file() and p.suffix.lower() in (".jpeg", ".jpg"))
    check(files, f"未发现原始 JPEG {directory}")
    if log.is_file():
        check({p.name for p in files} == set(manifest), f"采集日志和帧集合不符 {directory}")
    for path in files:
        name = re.sub(r"_\d+$", "", path.stem)
        rec, y = decode(path, manifest.get(path.name))
        groups.setdefault(name, []).append(rec)
        coarse.setdefault(name, []).append(y)
    summary, maps = {}, {}
    for name, frames in groups.items():
        median = {k: float(np.median([f["metrics"][k] for f in frames]))
                  for k in frames[0]["metrics"] if not re.fullmatch(r"(span|peak|local|cluster)_[xy]", k)}
        maps[name] = np.median(coarse[name], axis=0)
        summary[name] = dict(frames=frames, count=len(frames), state=states.get(name, {}), median=median,
                             unique=len({r["sha256"] for r in frames}))
    report = directory / "report.json"
    meta = json.loads(report.read_text(encoding="utf-8-sig")) if report.is_file() else {}
    controls = {}
    changes = [(name[:-7], name, name[:-7] + "_after") for name in groups if name.endswith("_before")]
    changes.append(("frequency_60_minus_50", "frequency_50Hz", "frequency_60Hz"))
    for key, first, second in changes:
        before, after = summary.get(first), summary.get(second)
        if before and after:
            controls[key] = {k: after["median"][k]-before["median"][k] for k in
                             ("mean_y", "sd_y", "inner_y", "outer_y", "cb", "cr", "chroma", "span96", "cluster48", "p99_local")}
    return dict(path=str(directory), sha_checked=bool(manifest), capture={
        k: meta.get(k) for k in ("source", "exit_code", "restoration_verified", "passed_cases", "reception")
    }, groups=summary, control_delta=controls), maps


def compare(old, new, old_map, new_map, assume_flat):
    """同名组对照，先判读回、量化和亮度条件。两个自动模式读值相同也不能当作固定曝光。"""
    a, b = old["median"], new["median"]
    controls = ("brightness", "contrast", "saturation", "sharpness", "gamma", "hue", "wb", "exposure", "gain")
    issues = []
    if not all(k in g["state"] for g in (old, new) for k in controls):
        issues.append("缺拍摄参数")
    differences = [k for k in controls if old["state"].get(k) != new["state"].get(k)]
    if old["state"].get("backlight", {}).get("value", 0) != new["state"].get("backlight", {}).get("value", 0):
        differences.append("backlight")
    if differences:
        issues.append("读回不同 " + ",".join(differences))
    if any(g["state"].get(k, {}).get("flags", 0) & 1 for g in (old, new) for k in ("wb", "exposure")):
        issues.append("自动模式未锁定")
    if len({(r["quant_sha256"], str(r["sampling"])) for r in old["frames"]+new["frames"]}) != 1:
        issues.append("JPEG 量化或采样不同")
    if min(old["unique"], new["unique"]) < 2:
        issues.append("不足两张不同帧")
    corners = max(abs(a[k+"_mean"]-b[k+"_mean"]) for k in ("center", "tl", "tr", "bl", "br"))
    block_mae = float(np.abs(old_map-new_map).mean())
    if corners > 3 or block_mae > 3:
        issues.append("亮度分布不同")
    if max(abs(a[k]-b[k]) for k in ("center_cb", "center_cr", "cb", "cr")) > 3:
        issues.append("色度不同")
    if any(np.ptp([r["metrics"][k] for r in g["frames"]]) > 3
           for g in (old, new) for k in ("mean_y", "center_mean")):
        issues.append("组内亮度变化")
    if not all(r["flat_screen"] for r in old["frames"]+new["frames"]):
        issues.append("非全幅均匀灰面")
    verdict, reason = "DIAGNOSTIC", "实景只作诊断"
    if assume_flat:
        verdict, reason = ("INCONCLUSIVE", "、".join(issues)) if issues else grade(b, a)
        if verdict == "PASS":
            # 中位数不能掩盖单帧不合格。每张新帧都须通过旧版中位数参照。
            for f in new["frames"]:
                verdict, reason = grade(f["metrics"], a)
                if verdict != "PASS":
                    break
    return dict(state=verdict, reason=reason, issues=issues, max_center_corner_y_shift=corners,
                coarse_y_mae=block_mae, delta_y=b["mean_y"]-a["mean_y"], delta_chroma=b["chroma"]-a["chroma"],
                span96_before=a["span96"], span96_after=b["span96"],
                cluster48_before=a["cluster48"], cluster48_after=b["cluster48"],
                p99_before=a["p99_local"], p99_after=b["p99_local"])


def historical(summary, directory):
    """按上一轮原始表逐张复核用户帧，保留独立来源，不并入当前版本的配对组。"""
    records = []
    with summary.open(encoding="utf-8-sig", newline="") as f:
        for row in csv.DictReader(f):
            name = row["file"]
            check(Path(name).name == name, "历史表应只记录图像文件名")
            rec, _ = decode(directory / name, row)
            check(abs(rec["metrics"]["span96"]-float(row["span96"])) < .001, f"历史口径不符 {name}")
            records.append(rec)
    check(records, "历史表为空")
    return records


def table(data):
    for run in ("baseline", "candidate"):
        if run not in data:
            continue
        result = data[run]
        print(run, result["path"], "SHA-256", "已核对" if result["sha_checked"] else "无采集清单")
        print("组名                       帧数    Y均值   Y标准差    Cb      Cr    色度    96峰值  48同向  局部P99  平坦块%")
        for key, group in result["groups"].items():
            m = group["median"]
            print(f"{key:25} {group['count']:3}", " ".join(f"{m[k]:7.2f}" for k in
                  ("mean_y", "sd_y", "cb", "cr", "chroma", "span96", "cluster48", "p99_local", "flat_pct")))
        print("各操作后减前                 Y均值  Y标准差  中部Y   外围Y    Cb      Cr     色度    96峰值  48同向  局部P99")
        for key, values in result["control_delta"].items():
            print(f"{key:26}", " ".join(f"{v:+7.2f}" for v in values.values()))
    for group, rec in data.get("pairs", {}).items():
        print(f"{group:25} 96峰值 {rec['span96_before']:.2f} → {rec['span96_after']:.2f}  "
              f"亮度偏差 {rec['delta_y']:+.2f}  分区MAE {rec['coarse_y_mae']:.2f}  "
              f"{rec['state']} {'、'.join(rec['issues']) or rec['reason']}")
    if data.get("unpaired"):
        print("无法配对", ", ".join(data["unpaired"]))
    for rec in data.get("historical", []):
        m = rec["metrics"]
        print(f"历史参考 {rec['file']} Y={m['mean_y']:.2f} 96峰值={m['span96']:.2f} "
              f"48同向={m['cluster48']:.2f} 色度={m['chroma']:.2f}")
    print(data["scope"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", nargs="?", type=Path)
    parser.add_argument("--historical", type=Path, help="旧版 grid_metrics.py 输出的用户原图 summary.csv")
    parser.add_argument("--originals", type=Path, help="历史表对应的原始 JPEG 文件夹")
    parser.add_argument("--flat", action="store_true", help="明确确认两次都拍摄相同均匀满幅灰面时才启用")
    parser.add_argument("--json", action="store_true", help="以 JSON 输出逐张结果、实际参数、变化和对照")
    args = parser.parse_args()
    if args.flat and not args.candidate:
        parser.error("--flat 需要两次实拍目录")
    if bool(args.historical) != bool(args.originals):
        parser.error("--historical 与 --originals 同时提供")
    old, maps = frame_groups(args.baseline)
    data = {"baseline": old, "scope": "原始 JPEG 直接解码。数值为组内中位数，色度为 Cb/Cr 对中性的平均距离。"
            "光照筛查按中心和四角、60×60 分区均差、色度差各 3 级预警，不能证明光源相同。"
            "实景纹理、边缘和压缩会影响奇偶相位，不能将实景峰值当作平场通过、比色或单一故障定因。"
            "工频差为 60 Hz 减 50 Hz，少量静帧不能验证灯光防闪效果。"}
    if args.candidate:
        new, new_maps = frame_groups(args.candidate)
        data["candidate"] = new
        data["pairs"] = {k: compare(old["groups"][k], new["groups"][k], maps[k], new_maps[k], args.flat)
                         for k in sorted(maps.keys() & new_maps.keys())}
        data["unpaired"] = sorted(maps.keys() ^ new_maps.keys())
        check(data["pairs"], "两次采集没有同名组，无法比较")
    if args.historical:
        data["historical"] = historical(args.historical, args.originals)
    if args.json:
        print(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False))
    else:
        table(data)
    if args.flat and (data["unpaired"] or any(r["state"] != "PASS" for r in data["pairs"].values())):
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
