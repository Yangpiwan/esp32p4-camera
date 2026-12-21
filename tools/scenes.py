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

def balance_green(lsc):
    """用邻域的双绿相对差校正 220D 边角。保持每点双绿总和、R/B 和中央近中性区域。"""
    width,height=31,18  # 1920×1080，64 像素间距，含右边界和底边界
    assert (lsc["img_w"],lsc["img_h"])==(1920,1080)
    for node in lsc["table"]:
        gr,gb=node["calibrations_gr_tbl"],node["calibrations_gb_tbl"]
        assert len(gr)==len(gb)==width*height
        ratio=[(a-b)/(a+b) for a,b in zip(gr,gb)]
        red_row,blue_row=[],[]
        for i,(a,b) in enumerate(zip(gr,gb)):
            y,x=divmod(i,width)
            # 3×3 平滑相对差，避免把孤立的原厂标定误差扩展成固定斑点。
            local=0
            for dy,wy in [(-1,1),(0,2),(1,1)]:
                for dx,wx in [(-1,1),(0,2),(1,1)]:
                    row=min(height-1,max(0,y+dy))
                    col=min(width-1,max(0,x+dx))
                    local+=wx*wy*ratio[row*width+col]/16
            mean=(a+b)/2
            # 当两路差小于均值的 1.6% 时保留原表。两侧对称限幅，避免改变平均绿增益。
            scale=min(1,max(0,(abs(local)-0.008)/0.010))
            limit=max(0,min(mean*0.125,mean-1.0,2.9-mean))
            delta=max(-limit,min(limit,mean*4.0*local))
            shift=scale*(delta-(a-b)/2)
            red_row.append(a+shift)
            blue_row.append(b-shift)
        node.update(calibrations_gr_tbl=red_row,calibrations_gb_tbl=blue_row)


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
        for row,threshold,strong in zip(rows,[68,68,70,72],[36,35,34,32]):
            noisy=row["gain"]>=12
            kernel=[1,2,1,2,4,2,1,2,1] if noisy else [2,1,2,1,4,1,2,1,2]
            row["param"].update(matrix=kernel,l_thresh=2,h_thresh=threshold,
                                m_coeff=(1 if noisy else 6)/32,h_coeff=strong/32)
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
