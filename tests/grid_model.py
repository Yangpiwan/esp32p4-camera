"""用实际配置中的锐化参数检查交替亮度响应。这里是数字模型，无 ISP 或 JPEG 硬件。"""
import sys, json
from pathlib import Path
import numpy as np
from grid_metrics import image_y, measure

def split(y, param):
    """按 3×3 模板归一化估算低频，边界镜像。芯片内部舍入方式仍需实测。"""
    k = np.array(param["matrix"]).reshape(3,3)
    pad = np.pad(y, 1, mode="reflect")
    low = sum(k[i,j]*pad[i:i+len(y), j:j+y.shape[1]] for i,j in np.ndindex(3,3))/k.sum()
    return low, y-low

def combine(low, high, param):
    """依据 ESP32-P4 TRM 第 39 章对高频分段，再与低频相加。"""
    h, m = [int(param[n+"_coeff"]*32)/32 for n in ("h","m")]
    a = abs(high)
    f = np.where(a >= param["h_thresh"], h, np.where(a >= param["l_thresh"], m, 0))
    return np.clip(np.rint(low + high*f), 0, 255)

def validate(cfg, files):
    """分析配置本身和合成靶标，再将已有 JPEG 的 Y 分量作为压力输入。"""
    scene = json.loads(cfg.read_bytes())["SC2336"]
    table = scene["aen"]["sharpen"]
    assert [e["gain"] for e in table]==[1,8,12,65]
    matrices = {}
    errors = []
    for item in table:
        p = item["param"]
        w = np.array(p["matrix"]).reshape(3,3)
        assert np.array_equal(w,w.T) and np.array_equal(w,w[::-1])
        r = (w[:,1].sum() - w[:,::2].sum()) / w.sum()
        m = int(p["m_coeff"]*32)/32
        response = r+(1-r)*m
        print(f'gain {item["gain"]}x kernel sum {w.sum()} | axis response at Nyquist {r:.6f} | mid band {response:.6f}')
        if abs(response)>0.025: errors.append("period-two response")
        matrices[tuple(w.flat)]=w
        # 标记真实的弱线限制，避免把仅预览算法的保边数字套用到硬件方案。
        for contrast in (40,120,160):
            line = np.full((64,64),40.0)
            line[:,32] += contrast
            out = combine(*split(line,p),p)
            peak=(out[32,32]-40)/contrast
            print(f'  synthetic 1px contrast {contrast} peak {peak*100:.2f}%')
            if contrast>=120 and peak <.90: errors.append("strong line")
        for period,limit in [(8,.80),(16,.94)]:
            x=np.arange(128)
            s=np.cos(2*np.pi*x/period)
            target=np.tile(128+48*s,(32,1))
            wave=combine(*split(target,p),p)[8,16:-16]
            ratio=np.dot(wave-128,s[16:-16])/np.dot(48*s[16:-16],s[16:-16])
            print(f'  synthetic {period}px sinusoid {ratio:.3f}')
            if ratio<limit: errors.append("medium detail")
        y,x=np.indices((64,64))
        for level in (48,128,200):
            for amplitude in (4,12,26,32):
                image=level+amplitude*((x%2)-(y%2))
                out=combine(*split(image,p),p)
                if np.ptp(out)>2 or abs(out.mean()-level)>.5: errors.append("grating")
        flat=np.full((64,64),128.)
        assert np.array_equal(combine(*split(flat,p),p),flat)
    # 来自旧固件的 JPEG 已经锐化和量化。实机输入是 JPEG 之前的 ISP 亮度，二者不能等同。
    print("Previous JPEG Y as stress input only. No sensor, ISP silicon or new JPEG measured.")
    for i,path in enumerate(files):
        y,sha = image_y(path)
        actual = measure(y)
        peak = np.zeros(4)
        for k in matrices:
            levels = split(y,{"matrix":k})
            for entry in table:
                p=entry["param"]
                if tuple(p["matrix"])!=k: continue
                z=combine(*levels,p)
                b=measure(z)
                peak = np.maximum(peak,[b["span96"],b["cluster48"],b["p99_local"],abs(b["center_mean"]-actual["center_mean"])])
        print(f'#{i+1} {sha} input span96={actual["span96"]:.3f} cluster48={actual["cluster48"]:.3f} worst model span96={peak[0]:.3f} cluster48={peak[1]:.3f} p99={peak[2]:.3f} center drift={peak[3]:.3f}')
        if max(peak[:3])>=5 or peak[3]>=1: errors.append("stress "+str(i+1))
    if errors: raise SystemExit("FAILED "+str(sorted(set(errors))))
    print("PASS frequency, uniform, strong lines, period-2 targets and",len(files),"stress inputs. Offline approximation only.")

if __name__=="__main__":
    validate(Path(sys.argv[1]), [Path(s) for s in sys.argv[2:]])
