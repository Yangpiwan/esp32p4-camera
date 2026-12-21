"""离线核对 live 场景的 JPEG、连续旋转方向、低照开关和颜色。由 uvc_scene_metrics.py 调用。
只对同一固定场景下的原始亮度做数值比较。时间为主机测得，不能当作感光时刻或 AMCAP 显示延迟。
"""
import numpy as np
from grid_metrics import image_y


def reduced(folder, entry):
    """保持完整视野，统计 8×8 JPEG 亮度块均值。"""
    y, digest = image_y(folder / entry["file"])
    if digest != entry["sha256"].lower():
        raise ValueError("连续样本的原始 JPEG 校验已改变")
    return y.reshape(135,8,240,8).mean(axis=(1,3)).astype(np.float32)


def project(reference, angle):
    """以 100 档的原取景为参考，按旋转后的外接矩形等比居中。图像坐标顺时针为正。"""
    r = np.deg2rad(angle)
    c, s = np.cos(r), np.sin(r)
    scale = min(1920/(1920*abs(c)+1080*abs(s)),1080/(1920*abs(s)+1080*abs(c)))
    x = np.arange(240,dtype=np.float32)-119.5
    y = np.arange(135,dtype=np.float32)[:,None]-67.
    u = (c*x+s*y)/scale+119.5
    v = (-s*x+c*y)/scale+67.
    mask = (u>=-.5)&(u<239.5)&(v>=-.5)&(v<134.5)
    u = np.clip(u,0,239)
    v = np.clip(v,0,134)
    i, j = u.astype(np.int32), v.astype(np.int32)
    k, m = np.minimum(i+1,239), np.minimum(j+1,134)
    dx, dy = u-i, v-j
    model = ((1-dx)*reference[j,i]+dx*reference[j,k])*(1-dy) + ((1-dx)*reference[m,i]+dx*reference[m,k])*dy
    model[~mask]=0
    return model.astype(np.float32), mask


def normalized(x):
    x = x.ravel().astype(np.float32)
    x -= x.mean()
    return x/max(float(np.sqrt(np.sum(x*x))),1.e-6)


def identify(reference, observations):
    """独立盲搜 360 个整度候选。再核对有效图像区域，避免仅根据黑框判断方向。"""
    if not observations:
        return []
    bank = np.empty((360,reference.size),dtype=np.float32)
    for i in range(360):
        bank[i] = normalized(project(reference,i-180)[0])
    scores = np.stack([normalized(v) for v in observations]) @ bank.T
    results = []
    for y, row in zip(observations,scores):
        i = int(row.argmax())
        deg = i-180
        distant = (np.arange(360)-i+180)%360-180
        margin = float(row[i]-row[np.abs(distant)>=6].max())
        model, mask = project(reference,deg)
        # 忽略距黑边一块以内的亮度，避免 PPA 取整和 JPEG 交界混色。
        inner = mask & np.roll(mask,1,0) & np.roll(mask,-1,0) & np.roll(mask,1,1) & np.roll(mask,-1,1)
        active = float(np.sum(normalized(y[inner])*normalized(model[inner])))
        usable = float(np.std(y[inner]))>=3 and row[i]>=.80 and active>=.75 and margin>=.01
        results.append(dict(estimated_deg=deg if usable else None,candidate_deg=deg,whole_corr=float(row[i]),
                            active_corr=active,margin_over_6deg=margin))
    return results


def rotation(folder, groups, events):
    if "live_reference" not in groups:
        return {}
    ref = np.median([reduced(folder,f) for f in groups["live_reference"]["frames"]],axis=0)
    commands = [dict(e["data"]) for e in events if e["action"]=="sweep_set"]
    burst = [e["data"] for e in events if e["action"]=="original_mjpeg" and e["data"].get("burst")]
    steady = [k for k in groups if k.startswith("angle_") or k=="sweep_stop"]
    windows = {e["data"]["name"]:e["data"]["fps"] for e in events if e["action"]=="fps_window"}
    shots = [reduced(folder,f) for f in burst]
    shots += [np.median([reduced(folder,f) for f in groups[k]["frames"]],axis=0) for k in steady]
    decoded = identify(ref,shots)
    keys = {}
    for name,row in zip(steady,decoded[len(burst):]):
        expected = groups[name]["state"]["roll"]["value"]
        angle = row["estimated_deg"]
        error = abs((expected-angle+180)%360-180) if angle is not None else None
        keys[name] = dict(row,readback_deg=expected,error_deg=error,fps=windows.get(name),
                          status="inconclusive" if error is None else "consistent" if error<=1 else "different_angle")
    # 一条命令可能被下一条覆盖。分别记录回读与观测，不将未在视频中辨认的命令归为执行成功。
    timeline = []
    for entry,row in zip(burst,decoded):
        t = entry["received_ms"]
        prior = [cmd for cmd in commands if cmd["written_ms"]<=t]
        timeline.append(dict(row,file=entry["file"],received_ms=t,last_request_deg=prior[-1]["angle"] if prior else None))
    for cmd in commands:
        cmd["readback_match"] = (cmd["hr"]==cmd["get_hr"]=="00000000" and cmd["flags"]==2 and cmd["value"]==cmd["angle"])
        seen = [r["received_ms"] for r in timeline if r["estimated_deg"]==cmd["angle"] and r["received_ms"]>=cmd["written_ms"]]
        cmd["first_exact_after_write_ms"] = seen[0]-cmd["written_ms"] if seen else None
    mid = [] if not commands else [r["estimated_deg"] for r in timeline if r["estimated_deg"] is not None
                                   and commands[0]["start_ms"]<=r["received_ms"]<=commands[-1]["written_ms"]]
    return dict(steady=keys,commands=commands,frames=timeline,received_count=len(timeline),
                initially_matched=sum(1 for r in commands if r["readback_match"]),
                commands_seen_exact=sum(1 for r in commands if r["first_exact_after_write_ms"] is not None),
                distinct_during_sweep=len(set(mid)),estimated_during_sweep=mid,
                reverse_steps_over_1deg=sum(1 for a,b in zip(mid,mid[1:]) if b<a-1))


def shadow_detail(folder, groups, names):
    """按两次关闭时相同位置的平均亮度分区，在同一分区量测开启变化及关前后漂移。"""
    off,on,end = [np.median([reduced(folder,f) for f in groups[name]["frames"]],axis=0) for name in names]
    base = (off+end)/2
    out = {}
    for label,lo,hi in (("dark",0,6),("shadow",6,65),("mid",65,181),("light",181,256)):
        mask = (base>=lo)&(base<hi)
        if mask.any():
            out[label] = dict(blocks=int(mask.sum()),off_mean=float(base[mask].mean()),
                              on_mean=float(on[mask].mean()),delta_on_y=float((on-base)[mask].mean()),
                              off_repeat_mae=float(np.abs(end-off)[mask].mean()))
    return out


def live_metrics(folder, groups, events):
    """用关、开、复拍关的实际三组观测值分离开关响应和环境漂移，失败也保留实际读数。"""
    def rows(action):
        return [e["data"] for e in events if e["action"]==action]
    windows = {e["name"]:e["fps"] for e in rows("fps_window")}
    checks = {e["name"]:e for e in rows("live_priority")}
    light = {}
    for mode in ("manual10","manual6","automatic"):
        names = [mode+"_"+phase for phase in ("off","on","repeat")]
        if not all(k in checks and k in groups for k in names):
            continue
        samples = []
        for name in names:
            group = groups[name]
            ys = [f["metrics"]["mean_y"] for f in group["frames"]]
            samples.append(dict(checks[name],fps=windows.get(name),mean_y=group["median"]["mean_y"],
                                inner_y=group["median"]["inner_y"],dark_pct=group["median"]["dark_pct"],
                                spread_y=float(np.ptp(ys)),unique=group["unique"]))
        a,b,c = samples
        delta = b["mean_y"]-(a["mean_y"]+c["mean_y"])/2
        drift = abs(c["mean_y"]-a["mean_y"])
        same_settings = len({(s["flags"],s["exposure"],s["gain"]) for s in samples})==1
        toggled = all(s["actual"]==s["requested"] and not s["error"] for s in samples)
        stable = drift<=3 and all(s["spread_y"]<=3 and s["unique"]>1 for s in samples)
        light[mode] = dict(samples=samples,readback_cycle=toggled,off_repeat_abs_y=drift,
                           delta_on_vs_off_average_y=delta,stable_controls=same_settings,
                           by_luma_band=shadow_detail(folder,groups,names),
                           status="readback_failed" if not toggled else "inconclusive" if not stable else
                           "auto_observation" if mode=="automatic" else "measured" if same_settings else "inconclusive")
    colors = {name:dict(chroma=g["median"]["chroma"],mean_y=g["median"]["mean_y"],
                        readback=g["state"].get(name.split("_")[0])) for name,g in groups.items()
              if name in ("color_0","color_1","saturation_0","saturation_128")}
    return dict(initial=rows("live_plan"),color_support=rows("color_enable_support"),colors=colors,
                rotation=rotation(folder,groups,events),low_light=light,mode_reset=rows("live_mode_reset"))
