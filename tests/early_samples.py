"""复算原机留存的第一批 MJPEG 亮度及奇偶差，分目录报告不同场景，不推断成因。"""
from pathlib import Path
import sys,csv,json
import numpy as np
from PIL import Image
from grid_metrics import measure, image_y

def record(p,sha):
    y,d=image_y(p)
    if sha!=d:raise ValueError(str(p))
    m=measure(y)
    with Image.open(p) as im:q=im.quantization[0][0]
    return dict(group=p.parent.name,name=p.name,sha256=d,dc=q,mean=y.mean(),
        tl=m['tl_delta'],bl=m['bl_delta'],center=m['center_span'],span96=m['span96'],
        cluster48=m['cluster48'],p99=m['p99_local'],max_x=m['span_x'],max_y=m['span_y'])

def main(first,clarity,out):
    result=[]
    for r in json.loads((first/'FINAL_20_JPEG_DECODE_CHECK.json').read_text(encoding='utf-8-sig'))['frames']:
        result.append(record(first/r['folder']/r['file'],r['sha256']))
    if len(result)!=20:raise ValueError("20 samples required")
    for name in ['still_r2_power','probe_green','probe_sharp_2']:
        folder=clarity/name
        for row in json.loads((folder/'frames.json').read_text(encoding='utf-8-sig'))['frames']:
            result.append(record(folder/row['file'],row['sha256']))
    with out.open('w',encoding='utf-8-sig',newline='') as f:
        w=csv.DictWriter(f,list(result[0]));w.writeheader()
        w.writerows(result)
    for group in dict.fromkeys(r['group'] for r in result):
        data=[r for r in result if r['group']==group]
        print(group,len(data),"Qdc",sorted({r['dc'] for r in data}))
        for key in ['mean','span96','cluster48','p99','center']:
            v=[r[key] for r in data]
            print(f"{key} min={min(v):.2f} median={np.median(v):.2f} max={max(v):.2f}")
    print("PASS verified sample SHA256 values",len(result),". Different scenes and exposure. Not a paired test.")
if __name__=='__main__':main(*map(Path,sys.argv[1:]))
