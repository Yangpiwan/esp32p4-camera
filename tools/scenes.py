"""从锁定的乐鑫 SC2336 ECO5 表生成三种试验配置。仅操作项目 cfg，未实测的光学表不拟造。"""
import hashlib
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = ROOT/"managed_components/espressif__esp_cam_sensor/sensors/sc2336/cfg/sc2336_default_p4_eco5.json"
SHA = "ed7d9673e44cfb0bb6ec6d00169cbc128e9292c1172b54b5b820394c3922927b"
SCENES = {"base":"default","dental":"dental_standard","detail":"dental_detail","face":"face_observation"}

def freeze_color(acc):
    """按 5700 K 线性内插原厂 CCM。锁定各色温和暗光表，避免满幅红色时色彩来回变。"""
    cm = acc["ccm"]
    tab = {e["color_temp"]:e["matrix"] for e in cm["table"]}
    ratio = (5700-5625)/(6113-5625)
    matrix = [round(a+(b-a)*ratio,6) for a,b in zip(tab[5625],tab[6113])]
    assert all(abs(sum(matrix[k:k+3])-1)<0.001 for k in (0,3,6))
    cm["low_luma"]["matrix"] = matrix
    cm["table"] = [dict(color_temp=k,matrix=matrix) for k in tab]
    # 5650 K 是最近的官方镜头表。换成最终窗口、光源后需用均匀靶重测。
    tables = acc["lsc"]["table"]
    ref = next(t for t in tables if t["ct"]==5650)
    acc["lsc"]["table"] = [dict(ref,ct=t["ct"]) for t in tables]
    for e in acc["saturation"]:
        e["value"] = 128

# 左侧每隔 128 像素一个控制点，纵向为 LSC 行号（每格 64 像素）。
# 表值是 100 × (Gr-Gb)/(Gr+Gb)，有正负，表示增益差，不能直接当作亮度差。
# 用 ED6325 的纸面分区对照估算。换镜头或光源后，须用平场和牙片重新核对。
GREEN_PROFILE = (
    # 行号    x=0   128   256   384   512   640
    (0,      (6.2,  5.6,  4.2,  2.9,  2.1,  1.4)),
    (2,      (5.0,  4.2,  3.0,  1.9,  1.3,  1.0)),
    (4,      (2.7,  2.0,  1.4,  1.1,  0.8,  0.7)),
    (6,      (0.8,  0.6,  0.4,  0.3,  0.3,  0.2)),
    (8,      (-1.0, -0.9, -0.8, -0.6, -0.5, -0.4)),
    (10,     (-3.6, -3.0, -2.2, -1.5, -1.1, -0.8)),
    (12,     (-5.7, -5.2, -3.9, -2.6, -1.7, -1.1)),
    (14,     (-7.3, -7.1, -5.5, -3.6, -2.2, -1.3)),
    (16,     (-8.6, -8.8, -7.7, -5.8, -3.5, -1.8)),
    (17,     (-9.4, -9.0, -8.6, -7.1, -4.7, -2.5)),
)


def green_ratio(x, y, original):
    """在相邻行与列间线性插值。到第 12 列时平滑接回原厂标定。"""
    if x >= 12:
        return original
    i = min(y // 2, len(GREEN_PROFILE)-2)
    y0, top = GREEN_PROFILE[i]
    y1, bottom = GREEN_PROFILE[i+1]
    col = min(x // 2, len(top)-1)
    def sample(j):
        return (top[j] + (bottom[j] - top[j]) * (y-y0)/(y1-y0)) / 100
    left = sample(col)
    right = sample(col+1) if col+1 < len(top) else original
    return (left+right)/2 if x % 2 else left


def balance_green(lsc):
    """在 ISP 镜头阴影表平衡两路绿色，保持每点平均增益和全部红蓝增益。"""
    assert (lsc["img_w"], lsc["img_h"]) == (1920, 1080)
    for node in lsc["table"]:
        gr, gb = node["calibrations_gr_tbl"], node["calibrations_gb_tbl"]
        assert len(gr) == len(gb) == 31 * 18
        # 各色温可能共用同一原表，独立建立输出，防止重复修正。
        red_row, blue_row = gr.copy(), gb.copy()
        for i, (a, b) in enumerate(zip(gr, gb)):
            y, x = divmod(i, 31)
            if x >= 12:
                continue
            mean = (a+b)/2
            limit = max(0, min(mean*0.125, mean-1.0, 2.9-mean))
            delta = mean * green_ratio(x, y, (a-b)/(a+b))
            delta = max(-limit, min(limit, delta))
            red_row[i], blue_row[i] = mean+delta, mean-delta
        node.update(calibrations_gr_tbl=red_row, calibrations_gb_tbl=blue_row)


def render(data, name):
    """口内标准采用硬件网纹抑制。其余三个历史场景保持原值。"""
    if name=="base":
        return data
    payload = json.loads(data)
    p = payload["SC2336"]
    ae, en = p["agc"], p["aen"]
    oral = name in ("dental","detail")
    if oral:
        freeze_color(p["acc"])
        ae["luma_adjust"].update(target_low=48, target=52, target_high=58, high_threshold=228, high_regions=2,
                                  weight=[1,1,1,1,1, 1,2,2,2,1, 1,2,3,2,1, 1,2,2,2,1, 1,1,1,1,1])
        for node in ae["luma_pwl"]["table"]:
            node["luma_shift"]=max(-16,min(0,node["luma_shift"]))
        for g in en["gamma"]["table"]:
            g["gamma_param"]=0.585
        for c in en["contrast"]:
            c["value"]=128
        high=[1.625,1.5,1.375,1.25] if name=="dental" else [2,1.875,1.625,1.25]
        mid=[1.375,1.25,1.125,1] if name=="dental" else [1.625,1.5,1.25,1]
    else:
        ae["luma_adjust"].update(target_low=56,target=60,target_high=66,
                                  weight=[1,1,1,1,1, 1,2,3,2,1, 1,3,4,3,1, 1,2,3,2,1, 1,1,1,1,1])
        high,mid=[1.375,1.25,1.125,1.0],[1.25,1.125,1.0,0.875]
    assert len(en["sharpen"])==len(mid)==len(high)
    for e,h,m in zip(en["sharpen"],high,mid):
        e["param"].update(h_coeff=h,m_coeff=m)
    if name=="dental":
        balance_green(p["acc"]["lsc"])
        # 硬件先做 3×3 低通，再把分段缩放的高频加回去。模板权重总和 16。
        # 隔行或隔列交替时低通响应为 -1/4，Q3.5 的 6/32 使合成响应约为 -1/64。
        # 高增益时改用可分离二项式模板，不再放大周期为两像素的高频噪声。
        # 16 倍约束同时传给官方 AGC 配置，热切换与首次启动使用同一上限。
        ae["gain"]["max"]=16
        rows = en["sharpen"]
        assert [row["gain"] for row in rows] == [1,8,12,65]
        # 高增益用零中频回加消除两像素交替。强边阈值 58 保留亮度差 120 的窄线。
        for row,threshold,strong in zip(rows,[68,68,58,58],[36,35,34,32]):
            noisy=row["gain"]>=12
            kernel=[1,2,1,2,4,2,1,2,1] if noisy else [2,1,2,1,4,1,2,1,2]
            row["param"].update(matrix=kernel,l_thresh=2,h_thresh=threshold,
                                m_coeff=(0 if noisy else 6)/32,h_coeff=strong/32)
    return (json.dumps(payload,indent=2,ensure_ascii=False,allow_nan=False)+"\n").encode()

def main():
    """默认校验四份文件。显式 --generate 才写出，避免编译时覆盖后续标定成果。"""
    source=SRC.read_bytes()
    if hashlib.sha256(source).hexdigest()!=SHA:
        raise SystemExit("ECO5 source changed, review needed")
    for name, label in SCENES.items():
        dst=ROOT/"cfg"/("sc2336_"+label+".json")
        content=render(source,name)
        if sys.argv[1:]==["--generate"]:
            dst.write_bytes(content)
        if dst.read_bytes()!=content:
            raise SystemExit("Review profile "+str(dst))
        print(name, dst.name, hashlib.sha256(content).hexdigest())

if __name__=="__main__":
    main()
