"""用当前 SC2336 官方菜单和 Windows Gamma 标度生成只读表，省去逐帧幂运算。"""
from pathlib import Path
import re, sys
# 由 isp_camera.cmake 按顺序提供 SC2336 驱动 .c 路径、绝对增益上限（1000 对应 1 倍）、
# 构建目录内的输出头文件。菜单结构变化时中止生成，防止同一滑块档位写到错误的增益。
# 输出数组的第一个下标分别对应增益档位 0～192 和伽马档位减 1。
sensor=Path(sys.argv[1]).read_text(encoding='utf-8')
section=sensor.split('#elif CONFIG_CAMERA_SC2336_DIG_GAIN_PRIORITY')[1].split('sc2336_total_gain_val_map[] = {')[1].split('};')[0]
values=list(map(int,re.findall(r'^\s*(\d+),',section,re.M)))
# 驱动把首个超过上限的 i 减 1 填到 enumeration.count。esp_video 最大序号再减 1。
n=next(i for i,g in enumerate(values) if g>int(sys.argv[2]))-1
if n!=193 or values[0]!=1000 or values[n-1]!=64000 or sorted(set(values))!=values:
    raise ValueError('SC2336 gain menu differs from IQ3, review UVC endpoints')
out=['/* 由 tools/iq_tables.py 生成，数值来自本构建的 SC2336 驱动和 Gamma 倍率。 */',
     'static const uint32_t iq_gain_milli[] = {'+','.join(map(str,values[:n]))+'};',
     'static const uint8_t iq_gamma_lut[500][256] = {']
# gamma=100 恒等。非零节点保持在 1..255。RGB 的 X 坐标完全沿用当前 IPA 输出。
for gamma in range(1,501):
    lut=[0]+[max(1,min(255,int(255*(y/255)**(100/gamma)+0.5))) for y in range(1,256)]
    out.append('{'+','.join(map(str,lut))+'},')
out.append('};\n')
dest=Path(sys.argv[3])
content='\n'.join(out)
if not dest.exists() or dest.read_text(encoding='utf8')!=content:
    dest.write_text(content,encoding='utf8',newline='\n')
