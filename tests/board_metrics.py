"""读取相机原始 MJPEG 单帧，不改变像素或文件。亮度、色差、固定字区梯度分别检查。"""
from pathlib import Path
from PIL import Image
import sys,numpy as np,csv,hashlib
p=Path(sys.argv[1])
rows={};seen=set()
for f in sorted(p.glob('*.jpg')):
    key=f.stem.rsplit('-',1)[0]
    with Image.open(f) as im:
        assert im.format=='JPEG' and im.size==(1920,1080)
        a=np.asarray(im.convert('RGB'),dtype=np.float32)
    seen.add(hashlib.sha256(f.read_bytes()).digest())
    r,g,b=a.transpose(2,0,1)
    y=.299*r+.587*g+.114*b
    # 固定视野中右侧 C6-MINI-1 字样，另测整幅 99% 分位，保持噪声与边缘指标分开。
    t=y[120:710,965:1400]
    gy,gx=np.gradient(t)
    mag=np.hypot(gy,gx)
    mask=(y>35)&(y<220)
    m=np.mean
    stats=[m(y),np.std(y),m(np.hypot(r-g,b-g)),m((r-g)[mask]),m((b-g)[mask]),m(r[mask])/m(b[mask]),np.percentile(mag,95),np.percentile(mag,99),np.std(y[450:610,560:680]),100*m(y>=250)]
    rows.setdefault(key,[]).append(stats)
with p.with_suffix('.csv').open('w',encoding='utf-8-sig',newline='') as o:
    w=csv.writer(o)
    w.writerow('setting,n,Y,contrastSD,chroma,R-G,B-G,R/B,edgeP95,edgeP99,flatSD,clipPct'.split(','))
    for k,v in rows.items():
        q=[k,len(v),*np.median(v,axis=0).round(3)]
        w.writerow(q)
        print(k,*[round(float(z),2) for z in q[2:]])
print("groups",len(rows),"frames",sum(len(v) for v in rows.values()),"unique",len(seen))
assert len(rows)==23 and all(len(v)==5 for v in rows.values()) and len(seen)>100
