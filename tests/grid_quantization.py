"""合成灰面、暗线与亮线。按实拍 JPEG 的亮度量化表验证数值模型，不生成实拍图片。"""
import json, sys
from pathlib import Path
import numpy as np
from PIL import Image
from grid_model import split, combine
from grid_metrics import measure, grade

Q = np.array([14,10,9,14,21,35,45,54,11,11,12,17,23,51,53,48,
              12,11,14,21,35,50,61,49,12,15,19,26,45,77,70,55,
              16,19,33,49,60,96,91,68,21,31,48,56,71,92,99,81,
              43,56,69,77,91,106,106,89,63,81,84,86,99,88,91,87]).reshape(8,8)

def quantize(y,table):
    """正交 DCT、量化和反变换。只做亮度数值试验，不代表硬件 JPEG 的取整。"""
    k = np.arange(8)
    dct = .5*np.cos(np.pi*k[:,None]*(k+.5)/8)
    dct[0] /= np.sqrt(2)
    blocks = (y-128.).reshape(135,8,240,8).transpose(0,2,1,3)
    q = np.rint((dct @ blocks @ dct.T)/table)
    values = (dct.T @ (q*table) @ dct).transpose(0,2,1,3).reshape(1080,1920)
    return np.clip(np.rint(values+128),0,255)

def main():
    """将旧版与待测版放到相同输入下，覆盖中心、角落、两种极性和各增益档。"""
    def params(path):
        return json.loads(Path(path).read_bytes())["SC2336"]["aen"]["sharpen"]
    old,new = map(params,sys.argv[1:3])
    table=Q
    for i,name in enumerate(sys.argv[3:]):
        with Image.open(name) as photo:
            if i==0:table=np.array(photo.quantization[0]).reshape(8,8)
            assert np.array_equal(photo.quantization[0],table.flatten())
    print("JPEG luma Q first row",table[0].tolist(),"source samples",len(sys.argv[3:]),"simulation only")
    rng=np.random.default_rng(1218)
    i,j=np.ogrid[:1080,:1920]
    grid=(1-j/1919)**2*(1-2*i/1079)*((i%2)-(j%2))
    for row,ref in zip(new,old,strict=True):
        assert row["gain"]==ref["gain"]
        p=row["param"]
        for level,amp,noise in [(86,16,3),(128,-24,6),(160,32,8)]:
            flat=level + amp*grid + rng.normal(0.,noise,grid.shape)
            def run(param):
                return measure(quantize(combine(*split(flat,param),param),table))
            b=run(ref["param"])
            a=run(p)
            state,why=grade(a,b)
            print(f'{state} gain={row["gain"]}x gray={level} amp={amp} noise={noise} span96 {b["span96"]:.2f} -> {a["span96"]:.2f} cluster48={a["cluster48"]:.2f} p99={a["p99_local"]:.2f} center drift={a["center_mean"]-b["center_mean"]:.3f}')
            if state!="PASS":raise ValueError(why)
        for width in [1,2,3,4]:
            peaks=[]
            for sign in [-1,1]:
                for ripple in [0,16,-32]:
                    y,x=np.indices((96,96))
                    y0=128+ripple*((x%2)-(y%2))
                    y0[:,42:42+width]+=sign*40
                    z=combine(*split(y0,p),p)
                    peaks.append(((z.mean(axis=0)-128)*sign)[42:42+width].max()/40)
            print(f'  weak line width {width}px worst peak {min(peaks)*100:.2f}%')
            if width>=3:assert min(peaks)>=.95
    print('PASS synthetic flat + JPEG DCT numerical model. Weak 1px/2px line loss reported separately.')

if __name__=='__main__':main()
