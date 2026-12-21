"""Windows 交付库经真实 C 回调对接配套固件 ELF 中的 TinyUSB。无真实 USB 或图像。"""
import sys, runpy, ctypes, json, hashlib
from pathlib import Path

root=Path(__file__).resolve().parents[1]
sdk_dir = Path(sys.argv[2]).resolve() if len(sys.argv)>2 else root/"sdk/windows"
sys.path.insert(0,str(sdk_dir/"05_Examples/Python"))
import sc2336 as sc
assert __debug__
m=json.loads((root/"CURRENT_VERSION.json").read_bytes())
assert hashlib.sha256((root/"build/function_ev_sc2336.elf").read_bytes()).hexdigest()==m["elf_sha256"]
env=runpy.run_path(str(root/"tests/uvc_native_elf.py"))
assert env['lut']['scene']==m['firmware']
# 单线程模拟器不执行 ISP 颜色矩阵硬件配置及 ROM 比较函数。相机参数和 USB 分发保留真实 ELF。
def os_call(cpu,pc,size,name):
    if name=="memcmp":
        return env["system"](cpu,pc,size,name)
    env["reg"](env["A0"],0)
    env["reg"](env["PC"],env["rd"](env["RA"]))

for name in ("esp_isp_ccm_configure","esp_isp_ccm_enable","esp_isp_ccm_disable","memcmp"):
    address=env["address"][name]
    if 0x4fc00000<=address<0x4fd00000:
        env["write"](address,0x8067)
    env["u"].hook_add(env["UC_HOOK_CODE"],os_call,user_data=name,begin=address,end=address)
ops=[]
errors=[]
@sc.Transfer
def control(user,bm,q,val,index,buf,n,timeout):
    try:
        assert bm==(33 if q==1 else 161) and val%256==0 and index%256==0 and timeout==1000
        v=int.from_bytes(ctypes.string_at(buf,n),'little') if q==1 else 0
        ops.append((index>>8,val>>8,q,n,v))
        response=env['entity'](index>>8,val>>8,q,n,v)
        if response is None:return -1
        if q!=1:ctypes.memmove(buf,response.to_bytes(n,'little'),n)
        return n
    except BaseException as error:
        errors.append(str(error))
        return -2

sdk=sc.API()
h=sc.H()
def ok(rc):
    if rc: raise RuntimeError(sdk.ErrorText(rc),errors,ops[-5:])
ok(sdk.OpenUvc(control,None,0,sc.byref(h)))
try:
    assert sdk.IsDemo(h)==0
    ok(sdk.RestoreDefaults(h))
    for i,value in enumerate([-24,107,-3300,137,78,135,5300,3,11,-8,150,-4,6,-81,2,1]):
        ok(sdk.Set(h,i,value))
        assert sdk.read(h,i)==(value,False),(i,sdk.read(h,i),ops[-5:])
    assert sdk.read(h,sc.PAN)==(-4,False)
    ok(sdk.SetColorEnabled(h,0))
    ok(sdk.SetColorEnabled(h,1))
    assert sdk.read(h,sc.SATURATION)==(137,False)
    ok(sdk.SetRGB(h,48,52,60))
    ok(sdk.SetRGB(h,50,50,50))
    ok(sdk.SetAuto(h,sc.WB,1))
    ok(sdk.SetAuto(h,sc.EXPOSURE,1))
    assert sdk.SetRGB(h,51,50,50)==-7
    ok(sdk.ResetPage(h,0))
    ok(sdk.ResetPage(h,1))
    assert sdk.read(h,sc.EXPOSURE)[1] and sdk.read(h,sc.WB)[1]
    ok(sdk.Set(h,sc.GAIN,0))
    assert not sdk.read(h,sc.EXPOSURE)[1]
    v,status=sc.I(),sc.I()
    ok(sdk.GetTemperature(h,sc.byref(v),sc.byref(status)))
    assert (v.value,status.value)==(427,1)
    for read in (sdk.GetCurrent,sdk.GetVoltage):
        assert read(h,sc.byref(v),sc.byref(status))==-12
        assert v.value==0 and status.value==1
    ok(sdk.GetNotificationCounts(h,sc.byref(v),sc.byref(status)))
    f=sc.U()
    ok(sdk.GetPersistence(h,sc.byref(f)))
    assert f.value==100
    assert {s for unit,s,*_ in ops if unit==4}==set(range(1,9))
    assert not errors
    print("PASS DLL to P4 RISC-V ELF simulation:",len(ops),"EP0 transfers, 16 controls, AE, AWB, XU1..8")
finally:
    ok(sdk.Close(h))
