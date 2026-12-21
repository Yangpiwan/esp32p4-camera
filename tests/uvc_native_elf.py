"""在配套 P4 ELF 中跑 UVC。模拟端点、IPA 重建和遥测输入，错误必须传回主机。"""
from pathlib import Path
import runpy
import struct
import sys

s=runpy.run_path(str(Path(__file__).with_name("run_linked_elf.py")))
globals().update({k:v for k,v in s.items() if not k.startswith("__")})
state["refuse"]=False
import re
rev=tuple(map(int,re.match(r"sc2336-j15-v(\d+)\.(\d+)\.(\d+)",lut["scene"]).groups()))
live=rev>=(1,8,2)
color_memory=rev>=(1,8,6)

# 固定 esp_video 2.5.0 结构，配置切换由固件完成，只模拟官方重新初始化结果。
def dependency(cpu,pc,size,which):
    a,b,c,d=[rd(A0+i) for i in range(4)]
    result=0
    if which=="esp_ipa_pipeline_set_config":
        assert a==pipe and c==isp+988
        result=int(state["refuse"])
        if not result:
            write(a+4,b)
            state["applied"]=state.get("applied",0)+1
    elif which=="chip_temperature_health": result=0xa11ab000
    elif which=="profile_flags": result=0x64
    elif which=="power_read":
        assert a==0
        u.mem_write(b,struct.pack("<16I",0x31525750,1,*([0]*14)))
    reg(A0,result)
    reg(PC,rd(RA))

# 保留实际 USB 实体分派和长度校验。
for f in ("esp_ipa_pipeline_set_config","config_isp_and_camera","chip_temperature_health","profile_flags","power_read"):
    addr=address[f]
    u.hook_add(UC_HOOK_CODE,dependency,user_data=f,begin=addr,end=addr)

def entity(e,id,q,n,v=0,short=False):
    u.mem_write(req,struct.pack("<BBHHH",0x21 if q==1 else 0xa1,q,id<<8,e<<8,n))
    state.pop("payload",None)
    if not run("videod_control_xfer_cb",0,1,req):return None
    buf=state["payload"]
    if q==1:u.mem_write(buf,v.to_bytes(n,"little"))
    write(address["_usbd_dev"]+14,n-int(short),"H")
    if not run("videod_control_xfer_cb",0,2,req):return None
    assert run("videod_control_xfer_cb",0,3,req)
    return int.from_bytes(u.mem_read(buf,n),"little")

def pair(x,y):
    return int.from_bytes(struct.pack("<ii",x,y),"little")

# 在真实 ELF 的 TinyUSB 分派、相机终端及 PTZ 发布函数中验证。两根指针只模拟
# 启动时成功分配的资源；模拟器不执行 DMA，也不把控制回读当作画面已经变换。
def test_terminal():
    zoom,pan_tilt,roll,priority=11,13,15,3
    extended=lut["scene"].startswith("sc2336-j15-v1.8.")
    zoom_min,roll_min,roll_step=(0,-180,1 if live else 90) if extended else (100,0,180)
    zoom_levels=range(zoom_min,201,25)
    roll_levels=range(roll_min,181,roll_step)
    original=bytes.fromhex(lut["usb"])
    without_ppa=bytearray(original)
    assert without_ppa[54:57]==b"\x0e\x2a\0"
    without_ppa[55]=0
    assert u.mem_read(run("tud_descriptor_configuration_cb",0),len(original))==without_ppa
    for control in (zoom,pan_tilt,roll):
        assert entity(1,control,0x86,1) is None
    write(address["ptz_engine"],0x250000)
    write(address["ptz_output"],0x300000)
    assert u.mem_read(run("tud_descriptor_configuration_cb",0),len(original))==original
    for control,n,lo,hi,step,initial,info in [
        (priority,1,0,1,1,0,11),(zoom,2,zoom_min,200,25,100,11),
        (pan_tilt,8,pair(-36000,-36000),pair(36000,36000),pair(3600,3600),0,11),
        (roll,2,roll_min & 0xffff,180,roll_step,0,3)]:
        for q,width,v in [(0x81,n,initial),(0x82,n,lo),(0x83,n,hi),(0x84,n,step),
                          (0x85,2,n),(0x86,1,info),(0x87,n,initial)]:
            assert entity(1,control,q,width)==v,(control,q,width,v)
            assert entity(1,control,q,width+1) is None
        assert entity(1,control,1,n+1,hi) is None
        assert entity(1,control,1,n,hi,True) is None
        assert entity(1,control,0x81,n)==initial
    for control in (12,14,16):
        assert entity(1,control,0x86,1) is None
    for v in (1,24,99,110,201,225,65535): assert entity(1,zoom,1,2,v) is None
    for v in (-32768,-270,-181,-91,-1,1,45,181,270,32767):
        if live and -180<=v<=180: continue
        assert entity(1,roll,1,2,v & 0xffff) is None
    if not extended:
        for v in (0,25,50,75): assert entity(1,zoom,1,2,v) is None
        for v in (-180,-90,90): assert entity(1,roll,1,2,v & 0xffff) is None
    assert entity(1,zoom,0x81,2)==100 and entity(1,roll,0x81,2)==0
    for x,y in ((1,0),(0,-1),(-39600,0),(0,39600),(-2147483648,2147483647)):
        assert entity(1,pan_tilt,1,8,pair(x,y)) is None
    assert entity(1,pan_tilt,1,4,3600) is None and entity(1,pan_tilt,0x81,8)==0
    assert entity(1,pan_tilt,1,8,pair(-36000,36000))==pair(-36000,36000)
    assert entity(1,zoom,0x81,2)==125
    assert state["ct_events"][-2:]==[(zoom,125,0),(pan_tilt,(-36000)&0xffffffff,36000)]
    assert entity(1,zoom,1,2,100)==100 and entity(1,pan_tilt,0x81,8)==0
    assert state["ct_events"][-1]==(pan_tilt,0,0)
    # 缩小档回中，但要保留原旋转。两轴为零时不可把缩小档误升至 125。
    for value in zoom_levels:
        assert entity(1,zoom,1,2,value)==entity(1,zoom,0x81,2)==value
        for angle in roll_levels:
            raw=angle & 0xffff
            assert entity(1,roll,1,2,raw)==entity(1,roll,0x81,2)==raw
            assert entity(1,zoom,0x81,2)==value
        if value<=100:
            assert entity(1,pan_tilt,0x81,8)==0
            assert entity(1,pan_tilt,1,8,0)==0 and entity(1,zoom,0x81,2)==value
            for x,y in ((-3600,0),(0,3600)):
                assert entity(1,pan_tilt,1,8,pair(x,y))==pair(x,y)
                assert entity(1,zoom,0x81,2)==125 and entity(1,pan_tilt,0x81,8)==pair(x,y)
                assert entity(1,zoom,1,2,value)==value and entity(1,pan_tilt,0x81,8)==0
                assert entity(1,roll,0x81,2)==180 and state["ct_events"][-1]==(pan_tilt,0,0)
    assert entity(1,roll,1,2,0)==entity(1,roll,0x81,2)==0
    for x in range(-36000,36001,3600):
        for y in range(-36000,36001,3600):
            v=pair(x,y)
            assert entity(1,pan_tilt,1,8,v)==entity(1,pan_tilt,0x81,8)==v
            assert entity(1,zoom,0x81,2)==200
    assert entity(1,zoom,1,2,100)==100 and entity(1,pan_tilt,0x81,8)==0
    print("PASS CT: unavailable PPA fallback, %d zoom x %d roll, 441 signed pan/tilt pairs, short packets, rejected ranges, linked settings"
          %(len(zoom_levels),len(roll_levels)))
    assert entity(1,priority,1,1,2) is None
    assert transfer(7,1,1)==1 and entity(1,priority,0x86,1)==(11 if live else 15)
    if live:
        assert transfer(9,1,100)==100
        fixed=(transfer(6,0x81),transfer(10,0x81))
        orig=dict(state["gamma"])
        for _ in range(2):
            assert entity(1,priority,1,1,1)==1 and entity(1,priority,0x81,1)==1
            assert state["gamma"]!=orig and transfer(9,0x81)==100
            assert (transfer(6,0x81),transfer(10,0x81))==fixed
            assert transfer(6,0x83)==331 and not read(address["long_shutter"],"B")[0]
        assert entity(1,priority,1,1,0)==0 and state["gamma"]==orig
        assert entity(1,priority,1,1,1)==1
        assert transfer(7,1,8)==8 and entity(1,priority,0x81,1)==0 and state["gamma"]==orig
    else:
        assert entity(1,priority,1,1,1) is None and entity(1,priority,0x81,1)==0
        assert entity(1,priority,1,1,0)==0
    assert transfer(7,1,8)==8 and entity(1,priority,0x86,1)==11
    # 使用镜像内的低照度控制与长快门许可位。这里只模拟 IPA 重建，不模拟传感器寄存器或帧率。
    state["refuse"]=True
    assert entity(1,priority,1,1,1) is None and entity(1,priority,0x81,1)==0
    assert transfer(6,0x83)==331 and not read(address["long_shutter"],"B")[0]
    state["refuse"]=False
    assert entity(1,priority,1,1,1)==1 and entity(1,priority,0x81,1)==1
    assert transfer(6,0x83)==665 and read(address["long_shutter"],"B")[0]==1
    if rev>=(1,8,3):
        assert transfer(10,1,0)==0 and transfer(7,0x81)==8 and entity(1,priority,0x81,1)==1
    if live or lut['scene'].startswith('sc2336-j15-v1.8.1'):
        # 已经降回常规帧长，但手动接管请求失败。应保留自动模式并恢复允许长快门。
        state["fail_agc_once"]=True
        assert transfer(7,1,1) is None and transfer(7,0x81)==8
        assert entity(1,priority,0x81,1)==1 and transfer(6,0x83)==665 and read(address["long_shutter"],"B")[0]==1
    assert transfer(10,1,9)==9 and transfer(7,0x81)==1
    assert entity(1,priority,0x81,1)==0 and transfer(6,0x83)==331 and not read(address["long_shutter"],"B")[0]
    assert transfer(7,1,8)==8
    print("PASS CT AE priority: mode interlock, GET_INFO, failed IPA rollback, 331/665 limits, gain exits long shutter")

pipe=0x268000
u.mem_write(pipe+32,b"SC2336\0")
base=run("esp_ipa_pipeline_get_config",pipe+32)
assert base
write(isp+984,pipe)
write(pipe+4,base)
run("j15_usb_ready")
for k,n in enumerate((4,4,3,1,4,4)+((4,) if live else ())+((1,) if color_memory else ()),1):
    assert entity(4,k,0x85,2)==n
    assert entity(4,k,0x86,1)==(3 if k in (3,4) else 1)
    assert entity(4,k,0x81,n+1) is None
    if k!=3 and k!=4:assert entity(4,k,1,n) is None
    for cmd in (0x82,0x83,0x84,0x87):assert entity(4,k,cmd,n) is not None
if live:
    assert entity(4,7,0x81,4)==0 and entity(4,7,0x84,4)==0x10001
    assert entity(4,7,0x83,4)==0xffffffff
if color_memory:
    assert entity(4,8,0x82,1)==1 and entity(4,8,0x83,1)==255 and entity(4,8,0x87,1)==128
    assert transfer(2,1,137)==137 and transfer(2,1,0)==0 and transfer(2,0x81)==0
    assert entity(4,8,0x81,1)==137 and entity(4,8,1,1,88) is None
    assert transfer(2,1,256) is None and entity(4,8,0x81,1)==137
    assert transfer(2,1,128)==128 and entity(4,8,0x81,1)==128
assert entity(4,9 if color_memory else 8 if live else 7,0x81,4) is None and entity(4,7,0x81,1) is None and entity(4,4,1,1,2) is None
assert entity(4,3,1,3,0x323233,True) is None
assert entity(4,3,1,3,0x326532) is None
assert entity(4,3,0x81,3)==0x323232
assert entity(4,1,0x81,4)==0x101ab and entity(4,5,0x81,4)==0x64
assert entity(4,2,0x81,4)==entity(4,6,0x81,4)==0x10000
print("PASS XU%d"%(8 if color_memory else 7 if live else 6),"length, permissions, short writes, bounds, telemetry, missing sense board")
if expanded_ct:test_terminal()
maximum=4 if expanded_ct else 1
assert entity(3,1,0x83,2)==maximum and entity(3,1,0x84,2)==1
assert entity(3,5,1,1,3) is None and entity(3,1,1,2,maximum+1) is None
assert entity(3,1,1,2,1,True) is None
initial_frequency=2 if 'f60-' in lut['scene'] else 1
other_frequency=3-initial_frequency
assert entity(3,5,0x81,1)==initial_frequency and entity(3,1,0x81,2)==0
state["refuse"]=True
assert entity(3,5,1,1,other_frequency) is None and entity(3,5,0x81,1)==initial_frequency and read(pipe+4)[0]==base
if expanded_ct:
    prior=dict(state["gamma"])
    assert entity(3,1,1,2,4) is None and entity(3,1,0x81,2)==0
    assert state["gamma"]==prior and read(pipe+4)[0]==base
state["refuse"]=False
assert transfer(7,1,1)==1
initial_hz,other_hz=(50,60) if initial_frequency==1 else (60,50)
steps=[(5,other_frequency,other_hz,0),(1,1,other_hz,1),(5,0,0,1),(5,initial_frequency,initial_hz,1)]
steps.extend((1,i,initial_hz,i) for i in range(2,maximum+1))
steps.append((1,0,initial_hz,0))
initial_agc=read(base+20)[0]
for n,(id,v,hz,bl) in enumerate(steps,state.get("applied",0)+1):
    assert entity(3,id,1,1 if id==5 else 2,v)==v
    assert entity(3,id,1,1 if id==5 else 2,v)==v
    assert state["applied"]==n and state["agc"]==0
    cfg=read(pipe+4)[0]
    agc=read(cfg+20)[0]
    assert read(agc+8,"f")[0]==16.0
    assert read(agc+20)[0]==(1 if hz else 2)
    if hz: assert read(agc+24,"B")[0]==hz
    assert entity(3,1,0x81,2)==bl and entity(3,5,0x81,1)=={0:0,50:1,60:2}[hz]
    if expanded_ct:
        assert read(agc+25,"3B")==tuple(x+6*bl for x in read(initial_agc+25,"3B"))
        original=read(initial_agc+32,"25B")
        expected=tuple(w+bl*(2 if i==12 else 1) if i//5 in (1,2,3) and i%5 in (1,2,3) else w
                       for i,w in enumerate(original))
        assert read(agc+32,"25B")==expected
        assert transfer(9,0x81)==100
        expected_gamma=next((a,b) for i,v,a,b in lut["samples"] if i==9 and v==100+7*bl)
        assert len(state["gamma"])==3 and all(p==expected_gamma for p in state["gamma"].values())
    elif bl:
        assert read(agc+25,"3B")== (54,64,58) and sum(read(agc+32,"25B"))==68
    if not bl and hz==initial_hz:
        assert u.mem_read(agc,132)==u.mem_read(read(base+20)[0],132)
print("PASS frequency 50/60/off, backlight 0..%d, duplicate SET, manual AGC lock, failure leaves previous config"%maximum)

