"""只读检查 WindowsUvcSceneTest 保存的原始 JPEG 和逐项回读，输出 JSON 供两轮比对。
只评价静态场景中的变化，不判定牙色、标定精度或灰卡验收。依赖项目现有的 NumPy 和 Pillow。
"""
import argparse
from pathlib import Path
import json
import numpy as np

from grid_metrics import image_y
from uvc_image_evidence import frame_groups


def median_y(folder, group):
    """逐帧解码亮度，原图不写回。先做时间中位数，减少随机噪声对读数的影响。"""
    ys = []
    for row in group["frames"]:
        y, digest = image_y(folder / row["file"])
        if digest != row["sha256"]:
            raise ValueError("采样文件在复核时有变动")
        ys.append(y.astype(np.float32))
    return np.median(ys, axis=0)


def blocks(y, n):
    h, w = y.shape
    return y.reshape(h // n, n, w // n, n).mean((1, 3))


def corr(a, b):
    """去均值归一相关，平坦区域没有可用于判断方向的纹理。"""
    a = a.astype(np.float64) - a.mean()
    b = b.astype(np.float64) - b.mean()
    d = np.sqrt((a*a).mean() * (b*b).mean())
    return None if d < 1.e-6 else float((a*b).mean() / d)


def slope(y):
    # 先做 2x2 亮度均值，避免把 Bayer 奇偶纹路当成真实边缘。
    z = blocks(y, 2)
    return np.hypot(z[2:, 1:-1] - z[:-2, 1:-1], z[1:-1, 2:] - z[1:-1, :-2])


def high_frequency(folder, group, pooled_y, pooled_edges):
    """原始亮度的四邻域残差。平坦区用多帧方差估计随时间变化的噪声，避免把窗外场景细节算进去。"""
    areas = blocks(pooled_y, 4).reshape(45, 6, 80, 6)
    avg = areas.mean((1, 3))
    flat = (avg >= 35) & (avg <= 220) & (np.ptp(areas, axis=(1, 3)) <= 15)
    mask = np.repeat(np.repeat(flat, 24, axis=0), 24, axis=1)[1:-1, 1:-1]
    # 以合并图中真实亮暗交界挑选位置和方向，比较同位置同方向的边缘响应，降低噪声对绝对值的抬高。
    dx = pooled_y[1:-1, 2:] - pooled_y[1:-1, :-2]
    dy = pooled_y[2:, 1:-1] - pooled_y[:-2, 1:-1]
    mag = np.hypot(dx, dy)
    threshold = np.percentile(mag, 98)
    use_edge = (mag >= max(1., threshold)) & ~mask
    nx, ny = dx[use_edge] / mag[use_edge], dy[use_edge] / mag[use_edge]
    temporal, temporal_y, edge_y, coarse = [], [], [], []
    for f in group["frames"]:
        y, digest = image_y(folder / f["file"])
        if digest != f["sha256"]:
            raise ValueError("采样文件在复核时有变动")
        center = y[1:-1, 1:-1]
        residual = center - .25*(y[:-2, 1:-1]+y[2:, 1:-1]+y[1:-1, :-2]+y[1:-1, 2:])
        temporal.append(residual[mask])
        temporal_y.append(center[mask])
        gx = y[1:-1, 2:] - y[1:-1, :-2]
        gy = y[2:, 1:-1] - y[:-2, 1:-1]
        if nx.size:
            edge_y.append(float((nx*gx[use_edge]+ny*gy[use_edge]).mean()))
        coarse.append(float(slope(y)[pooled_edges].mean()))
    out = dict(flat_pixels=int(mask.sum()), edge_pixels=int(nx.size), edge_per_frame=edge_y,
               projected_edge_mean=float(np.mean(edge_y)) if edge_y else None,
               block_edge_per_frame=coarse)
    if len(temporal)>1 and mask.any():
        hp = np.asarray(temporal)
        sigma2 = np.var(hp, axis=0, ddof=1).mean()
        out.update(flat_temporal_noise_y=float(np.sqrt(np.var(temporal_y,axis=0,ddof=1).mean())),
                   flat_temporal_noise_highpass=float(np.sqrt(sigma2)),
                   flat_total_highpass_rms=float(np.sqrt((hp**2).mean())),
                   flat_stationary_highpass_rms=float(np.sqrt(max(0.,(hp.mean(axis=0)**2).mean()-sigma2/len(hp)))))
    return out


def sharpness(folder, groups):
    """用 0、52、255 三档构建固定边缘，128、192 和复拍只在相同区域量测，不改变旧版基准。"""
    anchors = ["sharpness_0", "sharpness_52", "sharpness_255"]
    names = [k for k in anchors+["sharpness_128", "sharpness_192", "sharpness_52_repeat"] if k in groups]
    if any(name not in groups for name in anchors):
        return None
    gradients, maps = {}, {}
    pooled_y = np.zeros((1080,1920),dtype=np.float32)
    for name in names:
        y = median_y(folder, groups[name])
        if name in anchors:
            pooled_y += y / len(anchors)
        gradients[name] = slope(y)
        maps[name] = blocks(y, 12)
    pooled = np.mean([gradients[k] for k in anchors], axis=0)
    high = pooled >= np.percentile(pooled, 98)
    low = pooled <= np.percentile(pooled, 50)
    result = {}
    for name in names:
        g = gradients[name]
        result[name] = dict(detail=high_frequency(folder,groups[name],pooled_y,high),
                            edge_mean=float(g[high].mean()), weak_mean=float(g[low].mean()),
                            p98=float(np.percentile(g, 98)), scene_corr=corr(maps[names[1]], maps[name]))
    return result


# 竖幅为 PPA 1/16 倍率取整后的输入裁切、输出尺寸。横向 175 的末列补齐由板端完成。
PORTRAIT = {
    0: (1920,1080,337,600), 25: (1920,1080,405,720), 50: (1920,1080,472,840),
    75: (1920,1080,540,960), 100: (1920,1080,607,1080), 125: (1571,884,607,1080),
    150: (1235,694,607,1080), 175: (1080,607,607,1080), 200: (960,540,607,1080)
}


def rects(zoom, ax=0, ay=0, angle=0):
    """返回采集区域与输出区域，均按左、上、宽、高的像素数表示，输入先平移后旋转。"""
    if abs(angle)==90:
        iw, ih, ow, oh = PORTRAIT[zoom]
    elif zoom<100:
        iw, ih, ow, oh = 1920, 1080, 1920*(100+zoom)//200, 1080*(100+zoom)//200
    else:
        iw, ih, ow, oh = 192000//zoom, (108000+zoom-1)//zoom, 1920, 1080
    x, y = ((1920-iw)*(1+ax)+1)//2, ((1080-ih)*(1-ay)+1)//2
    return (x,y,iw,ih), ((1920-ow)//2,(1080-oh)//2,ow,oh)


def predicted(source, zoom, ax=0, ay=0, angle=0):
    """各 12×12 块按中心反投影，再插值求亮度。正 90° 为顺时针。"""
    (ix,iy,iw,ih), (ox,oy,ow,oh) = rects(zoom,ax,ay,angle)
    h,w = source.shape
    u = ((np.arange(w)+.5)*1920/w-ox)/ow
    v = ((np.arange(h)+.5)*1080/h-oy)/oh
    if abs(angle)==90:
        # 正转时输出 x 与输入 y 反向，输出 y 与输入 x 同向。
        a,b = (v,1.-u) if angle>0 else (1.-v,u)
    elif abs(angle)==180:
        a,b = 1.-u,1.-v
    else:
        a,b = u,v
    xs,ys = (ix+a*iw)*w/1920-.5, (iy+b*ih)*h/1080-.5
    first = np.array([np.interp(xs,np.arange(w),row) for row in source])
    out = np.array([np.interp(ys,np.arange(h),col) for col in first.T]).T
    if abs(angle)==90:
        out = out.T
    out[:,(u<0)|(u>=1)] = 0
    out[(v<0)|(v>=1)] = 0
    return out


def bars(y, bounds):
    """检查真实黑边与推定有效区，留 8 像素余量避开 JPEG 交界块。暗场无法确定边界时不判失败。"""
    x,t,w,h = bounds
    if (w,h)==(1920,1080):
        return dict(status="full_frame")
    height,width = y.shape
    xx,yy = np.arange(width),np.arange(height)[:,None]
    outside = (xx < x-8) | (xx >= x+w+8) | (yy<t-8) | (yy>=t+h+8)
    ext = y[outside]
    black,p99 = np.percentile(ext,[50,99])
    # 兼容全幅黑 0 与限幅黑 16，两种均应空间均匀。只报告亮区边界，不能反推出黑色物体边缘。
    leak = float(np.mean(np.abs(ext-black)>6))
    bright = np.abs(y-black)>8
    rows = np.flatnonzero(bright.sum(axis=1)>.025*w)
    cols = np.flatnonzero(bright.sum(axis=0)>.025*h)
    observed,error = None,None
    if len(rows) and len(cols):
        observed = [int(cols[0]),int(rows[0]),int(cols[-1]+1),int(rows[-1]+1)]
        error = int(np.max(np.abs(np.array(observed)-[x,t,x+w,t+h])))
    uniform = black<=20 and p99<=25 and leak<.01
    status = "consistent" if uniform and error is not None and error<=8 else "inconclusive"
    if not uniform and (black>25 or leak>.05):
        status = "nonblack_exterior"
    return dict(status=status, median_y=float(black), p99_y=float(p99), outside_fraction_over_6=leak,
                observed_lit_box_exclusive=observed, max_lit_edge_error_px=error)


def geometry(folder, groups):
    """亮度归一后的全图相关与有效区相关分开计算，防止大面积黑边掩盖旋转错误。"""
    keys = {"zoom_"+str(n):(n,) for n in range(0,201,25)}
    keys.update(pan_minus10=(200,-1,0),pan_plus10=(200,1,0),
                tilt_minus10=(200,0,-1),tilt_plus10=(200,0,1),
                roll_180=(100,0,0,180),pan_autozoom=(125,1,0),
                roll_90=(100,0,0,90),roll_minus90=(100,0,0,-90))
    keys.update({"portrait_"+str(n):(n,0,0,90) for n in PORTRAIT if n!=100})
    aliases = {"roll_0":"zoom_100", "roll_minus180":"roll_180"}
    base = "zoom_100" if "zoom_100" in groups else "roll_0"
    if base not in groups:
        return {}
    source = blocks(median_y(folder,groups[base]),12)
    candidates = {name:predicted(source,*args) for name,args in keys.items()}
    for n in PORTRAIT:
        if n!=100 and "portrait_"+str(n) in groups:
            candidates["opposite_"+str(n)] = predicted(source,n,0,0,-90)
    result = {}
    for name in [*keys,*aliases]:
        if name not in groups:
            continue
        expected = aliases.get(name,name)
        full = median_y(folder,groups[name])
        observed = blocks(full,12)
        crop,bounds = rects(*keys[expected])
        x,y,w,h = bounds
        xs,ys = np.arange(160)*12+6,np.arange(90)[:,None]*12+6
        inner = (xs>x+8) & (xs<x+w-8) & (ys>y+8) & (ys<y+h-8)
        active = corr(observed[inner],candidates[expected][inner])
        scores = {k:corr(observed,v) for k,v in candidates.items()}
        order = sorted((k for k in scores if scores[k] is not None),key=scores.get,reverse=True)
        border = bars(full,bounds)
        row = dict(expected=expected, reference=base, input_xywh=crop, display_xywh=bounds,
                   bars=border, active_corr=active, expected_corr=scores[expected],
                   unchanged_corr=scores["zoom_100"], observed_sd=float(observed[inner].std()))
        row.update(status="inconclusive",best=None)
        if len(order)>1 and active is not None and row["observed_sd"]>=3:
            margin = scores[order[0]]-scores[order[1]]
            row.update(best=order[0],next_candidate=order[1],margin=margin)
            if name==base:
                row["status"]="reference"
            elif order[0]==expected and margin>.01 and active>=.8 and border["status"] in ("consistent","full_frame"):
                row["status"]="consistent"
            elif order[0]!=expected and margin>.03 and scores[order[0]]>.9:
                row["status"]="different_transform"
        result[name]=row
    return result


def comparison_guard(values, maps, prefix):
    """仅为静态场景的可比性提示。灯光或构图变化时保留读数，不用它们给画质下结论。"""
    names = [k for k in values if k.startswith(prefix+"_")]
    if not names:
        return None
    anchor = prefix+("_52" if prefix=="sharpness" else "_0")
    repeat = anchor+"_repeat"
    issues = []
    if anchor not in values:
        return dict(status="inconclusive",issues=["missing anchor"])
    reference = values[anchor]
    def other_settings(v):
        return {k:n for k,n in v["controls"].items() if k!=prefix}
    if repeat not in values:
        issues.append("no closing reference")
    diffs = {}
    for k in names:
        v = values[k]
        cc = corr(maps[k],maps[anchor])
        dy = v["mean_y"]-reference["mean_y"]
        mae = float(np.abs(maps[k]-maps[anchor]).mean())
        diffs[k] = dict(delta_y=dy, coarse_mae=mae, corr=cc)
        if v["unique"]<2 or v["spread_y"]>3:
            issues.append(k+" unstable or insufficient frames")
        if v["dark_pct"]+v["bright_pct"]>80 or cc is None:
            issues.append(k+" insufficient scene texture")
        if prefix=="sharpness":
            if any(v["controls"].get(i,{}).get("flags")!=2 for i in ("exposure","wb","gain")):
                issues.append(k+" not locked")
            if other_settings(v)!=other_settings(reference):
                issues.append(k+" other controls changed")
        if prefix=="sharpness" or k==repeat:
            if abs(dy)>3 or mae>3 or (cc is not None and cc<.995):
                issues.append(k+" scene or illumination changed")
            if max(abs(v[c]-reference[c]) for c in ("cb","cr"))>3:
                issues.append(k+" chroma changed")
    return dict(status="inconclusive" if issues else "comparable",
                issues=issues,reference=anchor,differences=diffs)


def transitions(events, values):
    """拼接实际采样间隔、回读与对应未经重编码的 JPEG 亮度/色度；主机时间不代表传感器时序。"""
    series = {}
    for row in events:
        if row["action"]!="auto_sample":
            continue
        item = row["data"]
        frame = values[item["group"]]
        observations = series.setdefault(item["name"],[])
        if observations and observations[-1]["received_after_set_ms"]>=item["received_after_set_ms"]:
            raise ValueError("自动测试时间顺序错误")
        observations.append(dict(item,mean_y=frame["mean_y"],chroma=frame["chroma"],
                                 cb=frame["cb"],cr=frame["cr"],before_frame=frame["controls"][item["control"]]))
    return series


def read_run(folder):
    data, maps = frame_groups(folder)
    report = json.loads((folder/"report.json").read_text(encoding="utf-8-sig"))
    if not data["sha_checked"]:
        raise ValueError("需要原始采集清单 events.jsonl")
    groups = data["groups"]
    values = {}
    for key, group in groups.items():
        med = group["median"]
        metrics = {k: med[k] for k in ("mean_y", "inner_y", "outer_y", "chroma", "cb", "cr", "span96", "cluster48",
                                       "tl_span","tr_span","bl_span","br_span","center_span","p99_local",
                                       "dark_pct","bright_pct","flat_pct")}
        # 保留每组亮度波动，用来辨别取样期间的曝光或灯光跳动。
        ys = [f["metrics"]["mean_y"] for f in group["frames"]]
        values[key] = dict(metrics, controls=group["state"], count=len(ys), unique=group["unique"],
                           spread_y=float(np.ptp(ys)))
    result = dict(folder=str(folder), readback=data["capture"], skipped=report.get("skipped",[]),
                errors=report.get("errors",[]), recovery_errors=report.get("recovery_or_cleanup_errors",[]),
                frames_sha_verified=sum(g["count"] for g in values.values()),
                auto=[x for x in report.get("events",[]) if x["action"] in
                      ("ae_gain_transition", "wb_tracking", "exposure_tracking", "manual_clears_priority")],
                comparison={k:comparison_guard(values,maps,k) for k in ("sharpness","backlight")},
                transitions=transitions(report.get("events",[]),values),
                fps=[x["data"] for x in report.get("events",[]) if x["action"]=="fps_window"],
                groups=values, sharpness=sharpness(folder,groups), geometry=geometry(folder,groups))
    if report.get("only")=="live":
        from uvc_live_metrics import live_metrics
        result["live"]=live_metrics(folder,groups,report.get("events",[]))
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("directories", type=Path, nargs="+")
    args = p.parse_args()
    print(json.dumps([read_run(f) for f in args.directories], ensure_ascii=True, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()
