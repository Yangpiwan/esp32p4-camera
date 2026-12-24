"""在已链接镜像上验证增强上限、原档恢复、纹理读数。模拟 GPIO 之外仅使用合成帧。"""
# 纹理值来自人工填入的像素，表示相邻采样点的变化，无法说明实际工作距离。
from pathlib import Path
import runpy
ctx = runpy.run_path(str(Path(__file__).with_name('sdk_ep0.py')))
globals().update({k:v for k,v in ctx.items() if not k.startswith('__')})

# 模拟器单线程运行，不执行 FreeRTOS 的双核临界区指令。
def lock(machine,pc,size,name):
    reg(A0,int(name=='xPortEnterCriticalTimeout'))
    reg(PC,rd(RA))
for name in ('xPortEnterCriticalTimeout','vPortExitCriticalMultiCore'):
    u.hook_add(UC_HOOK_CODE,lock,user_data=name,begin=address[name],end=address[name])

def detail():
    return struct.unpack_from('<I',packet(0x66),20)[0]

def feed_pattern(amplitude, stamp, size=1920*1080*2):
    # 交替的两列绿色带，平场为零。仅填中心 272 行。
    row=struct.pack('<4H',0,0,amplitude<<5,amplitude<<5)*480
    u.mem_write(pixels+1920*2*404,row*272)
    reg(SP,0x3f0000)
    reg(RA,done)
    for i,n in enumerate((pixels,size,stamp,0)): reg(A0+i,n)
    u.emu_start(address['camera_preview_detail_sample'],done,count=2200000)
    assert rd(PC)==done

failures=[]
for level in [52, 248, 255]:
    assert transfer(3,1,level)==level
    assert run('camera_clarity_toggle')
    enhanced=transfer(3,0x81)
    if enhanced!=255: failures.append(('expected limited 255',level,enhanced))
    assert run('camera_clarity_toggle') and transfer(3,0x81)==level
    print('sharpness',level,enhanced,level)
pixels=0x500000
u.mem_map(pixels,0x400000)
assert detail()==0
feed_pattern(2,1000000,100)
assert detail()==0
feed_pattern(0,1200000)
a=detail()
feed_pattern(8,1400000)
b=detail()
feed_pattern(16,1600000)
c=detail()
print('detail words',hex(a),hex(b),hex(c))
if not (a>>31 and b>>31 and c>>31 and (a&65535)==0 < (b&65535) < (c&65535)):
    failures.append('missing relative detail for centered pattern')
if (a>>24)==(b>>24): failures.append('missing sample change')
feed_pattern(63,1800000)
assert (detail()&65535) >= (c&65535)
fresh=detail()
feed_pattern(0,1810000)
assert detail()==fresh
feed_pattern(0,2000000,0)
assert detail()==0
assert not failures,failures
print('PASS limited ISP enhancement, no reduction at high sharpness, restore, valid detail response')

