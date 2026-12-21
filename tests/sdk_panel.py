"""将 Windows 交付 DLL 的 EP0 请求转交 P4 固件模拟器，不启动 AMCAP 或访问 USB。"""
import runpy,sys,base64,struct,zlib,subprocess,os,shutil
from pathlib import Path
tests=Path(__file__).resolve().parent
root=tests.parent
out=Path(sys.argv[1]).resolve()
sample=Path(sys.argv[2]).resolve()
dll=Path(sys.argv[3]).resolve() if len(sys.argv)>3 else root/'sdk/bin/02_PC/SC2336.Sdk.dll'
exe=out/'PanelTest.exe'
shutil.copyfile(dll,out/dll.name)
fx=Path(os.environ['windir'])/'Microsoft.NET/Framework/v4.0.30319'
subprocess.run([fx/'csc.exe','/nologo','/platform:x86','/codepage:65001','/lib:'+str(fx/'WPF'),
    '/r:PresentationCore.dll','/r:WindowsBase.dll','/r:System.Xaml.dll','/r:PresentationFramework.dll',
    '/r:'+str(out/dll.name),'/out:'+str(exe),tests/'SdkPanelTest.cs'],check=True)
sys.argv=[sys.argv[0],str(out/'offline')]
env=runpy.run_path(str(tests/'sdk_ep0.py'))
globals().update({k:v for k,v in env.items() if not k.startswith('__')})
version=lut['scene'].encode()
hz='60' if b'f60-' in version else '50'
photo=sample.read_bytes()
assert 4<len(photo)<=225280
write(address['latest_size'],len(photo))
write(address['latest_info']+8,1950000,'Q')
u.mem_write(0x2b0000,photo)
# app_desc 和电压温度来自固定模拟输入。控制报文全部经真实 TinyUSB 回调。
def desc(machine,pc,size,name):
    reg(A0,0x300000);reg(PC,rd(RA))
pc=address['esp_app_get_description']
u.hook_add(UC_HOOK_CODE,desc,user_data=None,begin=pc,end=pc)
def label(v):u.mem_write(0x300010,v.ljust(32,b'\0'))
label(version)
child=subprocess.Popen([exe,hz,sample,out],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,cwd=out)
try:
    count=0
    for cmd in child.stdout:
        code,n,lo,hi,data=cmd.split()
        code,n,lo,hi=map(int,(code,n,lo,hi))
        if code==0x61 or code==95:
            reply=(out/('temp_stale.bin' if code==95 else 'temp_live.bin')).read_bytes()
        else:
            if code==90 and n==96:label(b'sc2336-j15-v1.7.3-dental');code=0x51
            reply=vendor(code,n,lo+(hi<<16),None if data==b'-' else base64.b64decode(data))
            label(version)
        child.stdin.write((b'STALL' if reply is None else base64.b64encode(reply))+b'\n')
        child.stdin.flush()
        count+=1
    print(child.stderr.read().decode('utf8','replace'))
    assert child.wait(timeout=8)==0
    print('PASS',count,'requests, Windows SDK to simulated APP and telemetry fixtures',version.decode())
finally:
    if child.poll() is None:child.kill();child.wait()
