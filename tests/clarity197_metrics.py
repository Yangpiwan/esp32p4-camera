"""只读 1080p 原始 MJPEG 和台架日志。把中暗调提亮与轮廓响应分开，输出 JSON。"""
# 输入需要成组拍摄。画面变亮会影响边缘统计，因此单独记录亮度，避免把它当作合焦证据。
import argparse
import json
from pathlib import Path

import numpy as np

from grid_metrics import image_y
from sharp_independent import analyze, crop, masks, metrics
from uvc_image_evidence import frame_groups

PHASES = {"52": "base", "255": "enhanced", "52_repeat": "repeat"}


def load_frames(folder):
    """复用原有 SHA、JPEG 边界及控制状态校验。仅比较同一开机的锁定参数片段。"""
    rec, _ = frame_groups(folder)
    meta = rec["capture"]
    if not (rec["sha_checked"] and meta.get("source") == "hardware_uvc_directshow"
            and meta.get("exit_code") == 0 and meta.get("restoration_verified")
            and {"physical_SW2", "J15_test_clarity"}.intersection(meta.get("passed_cases", []))):
        raise ValueError("缺少硬件采集、按键切换或恢复证据")
    events = [json.loads(r) for r in (folder/"events.jsonl").read_text(encoding="utf-8-sig").splitlines()]
    keys = {e["data"]["phase"]: e["data"] for e in events if e["action"] == "key_read"}
    controls = rec["groups"]["base"]["state"]
    unchanged = {k: v for k, v in controls.items() if k != "sharpness"}
    data, summary, issues = {}, {}, []
    signatures, tables = set(), set()
    for i, (label, phase) in enumerate(PHASES.items()):
        group = rec["groups"][phase]
        state, key = group["state"], keys[phase]
        level = 255 if i == 1 else 52
        if (key["boot"] != keys["base"]["boot"] or key["on"] != (i == 1)
                or key["counter"] != (keys["base"]["counter"]+i) % 256 or key["level"] != level
                or state.get("sharpness", {}).get("value") != level):
            issues.append(phase + " 开机号、增强序号或清晰度读回不一致")
        if any(state.get(k, {}).get("flags") != 2 for k in ("exposure", "gain", "wb")):
            issues.append(phase + " 曝光、增益、白平衡未全部锁定")
        if {k: v for k, v in state.items() if k != "sharpness"} != unchanged:
            issues.append(phase + " 其他参数发生变化")
        frames = []
        for record in group["frames"]:
            y, digest = image_y(folder/record["file"])
            if digest != record["sha256"] or digest in signatures:
                raise ValueError("检测到重复帧或文件内容在核对期间发生改变")
            signatures.add(digest)
            tables.add((record["quant_sha256"], str(record["sampling"])))
            frames.append(y.astype(np.float32))
        if len(frames) < 4:
            raise ValueError("每组至少需要 4 张独立原图")
        data[label] = frames
        m = group["median"]
        summary[phase] = dict(count=len(frames), mean_y=m["mean_y"], cb=m["cb"], cr=m["cr"],
                              span96=m["span96"], key=key)
    if len(tables) != 1:
        issues.append("JPEG 量化表或采样不同，不能单独归因于 ISP")
    return data, summary, issues


def measure(data, summary, issues, tone):
    """先以预先定义的亮度逆映射检查位移、场景和漂移，再测同一位置的原始输出。"""
    # ISP 作用在 RGB 的 16 个节点上，Y 平面逆变换仅近似。禁止按现场结果拟合参数。
    normalized = dict(data)
    if tone:
        inverse = np.interp(np.arange(256), [0,114,146,224,255], [0,96,128,224,255]).astype(np.float32)
        normalized["255"] = [inverse[y.astype(np.uint8)] for y in data["255"]]
    check = analyze(normalized, issues)
    report = dict(status=check["status"], issues=check["issues"], compensate_tone=tone,
                  limits=check["limits"], groups=summary, drift_pct=check["drift_pct"],
                  normalized_edge_gain_pct=check["gain_pct"],
                  scope="实拍输出变化含 Gamma、ISP 及 JPEG 影响。Y 逆映射为近似，不能证明光学对焦。")
    if not check["groups"]:
        return report
    cut = check["reference_frames"]
    ref = crop(np.mean(data["52_repeat"][:cut], axis=0, dtype=np.float32))
    mask = masks(ref, 1)
    dark = (ref >= 16) & (ref < 96)
    for label, phase in PHASES.items():
        batch = check["groups"][label]
        shifts = batch["registration"]
        roi = [crop(frame, move["dx"], move["dy"]) for frame, move in zip(data[label], shifts)]
        if label == "52_repeat":
            roi = roi[cut:]
        raw = metrics(roi, mask, 1)
        def mean_ratio(selector):
            return 100*float(np.mean([selector(y).mean() for y in roi]))
        summary[phase].update(
            dark_y=float(np.mean([y[dark].mean() for y in roi])) if dark.any() else None,
            dark_area_pct=float(dark.mean()*100), near_white_pct=mean_ratio(lambda y: y >= 250),
            near_black_pct=mean_ratio(lambda y: y <= 5), raw_edge=raw["edge"],
            noise_y=raw["noise_y"], noise_highpass=raw["noise_highpass"],
            max_shift_px=max(max(abs(r["dx"]), abs(r["dy"])) for r in shifts),
            max_normalized_mae=max(r["coarse_mae"] for r in shifts))
    if check["status"] == "comparable":
        normal, enhanced, restored = (summary[k] for k in PHASES.values())
        report.update(delta_y=enhanced["mean_y"]-normal["mean_y"],
                      delta_dark_y=enhanced["dark_y"]-normal["dark_y"] if dark.any() else None,
                      delta_near_white_pp=enhanced["near_white_pct"]-normal["near_white_pct"],
                      restored_delta_y=restored["mean_y"]-normal["mean_y"],
                      raw_edge_gain_pct=100*(enhanced["raw_edge"]/normal["raw_edge"]-1))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--plain", action="store_true", help="对照旧版 1.9.6，不应用亮度补偿")
    args = parser.parse_args()
    print(json.dumps(measure(*load_frames(args.folder), tone=not args.plain),
                     ensure_ascii=False, indent=2, allow_nan=False))

