"""用 Windows 上位机对接真实 P4 ELF。USB、Flash、引导选择、时钟和 JPEG 由离线夹具提供。
声明的片上内存布局只适用于这里锁定的 ESP-IDF 5.5.3 与 P4 工程。绝不枚举实体设备。
"""
from pathlib import Path
import io,runpy,sys,struct,hashlib,json,subprocess,zlib,contextlib
from PIL import Image
from unicorn import UC_HOOK_CODE
from unicorn.riscv_const import UC_RISCV_REG_A0 as A,UC_RISCV_REG_PC as PC,UC_RISCV_REG_RA as RA
root=Path(__file__).resolve().parents[1]
out=Path(sys.argv[1]).resolve()
paths=[out/'v10',out/'v11']
exe=out/'J15Offline.exe'
images=[(p/'function_ev_sc2336.bin').read_bytes() for p in paths]
def sha(b):return hashlib.sha256(b).digest()
def get(x,i):return int.from_bytes(x[i:i+4],'little')
def u32(x):return struct.pack('<I',x)
def packet(op,at=0,data=b'',sid=123):
    pre=struct.pack('<5I',0x31554353,op,sid,at,len(data))
    return (pre+u32(zlib.crc32(pre+data))+data).ljust(4096,b'\0')
def info(img):return u32(len(img))+sha(img)+img[:288]
def validate(expr,msg):
    if not expr:raise AssertionError(msg)

class Board:
    def __init__(self,which,trial=False,slot=2,fail=''):
        self.which=which;self.slot=slot;self.fail=fail
        self.selected=self.confirmed=self.revert=False
        self.raw=bytearray();self.read=0;self.tick=1500;self.writes=0;self.began=False
        with contextlib.redirect_stdout(io.StringIO()):
            env=runpy.run_path(str(root/'tests/run_linked_elf.py'),init_globals={'image_dir':paths[which]})
        self.e=env;self.u=u=env['u'];self.run=env['run'];self.addr=s=env['address']
        self.parts=[0x271000,0x271100,0x271200,0x271300]
        for i,(address,capacity) in enumerate([(0xc20000,0x1e0000),(0xe00000,0x1e0000),(0x10000,0x600000),(0xc10000,8192)]):
            u.mem_write(self.parts[i]+12,struct.pack('<II',address,capacity))
        self.next=1 if slot==0 else 0
        self.p=0x280000;self.q=0x290000;self.d=0x2a0000
        for name in ('profile_pause','esp_rom_crc32_le','memchr','memcmp','esp_partition_find_first','esp_ota_get_running_partition',
                     'esp_ota_get_next_update_partition','esp_ota_begin','esp_ota_write','esp_ota_end','esp_ota_abort',
                     'esp_partition_read','esp_ota_set_boot_partition','esp_ota_mark_app_valid_cancel_rollback',
                     'esp_ota_check_rollback_is_possible','xTaskGetTickCount','vTaskDelay','mbedtls_sha256_init',
                     'mbedtls_sha256_free','mbedtls_sha256_starts','mbedtls_sha256_update','mbedtls_sha256_finish'):
            code=s[name]
            if 0x4fc00000<=code<0x4fd00000:u.mem_write(code,u32(0x8067))
            u.hook_add(UC_HOOK_CODE,self.hook,user_data=name,begin=code,end=code)
        u.mem_write(self.d,images[which][32:288])
        u.mem_write(s['pending'],bytes([trial]))
        self.run('j15_open',self.d,int(trial))

    def hook(self,u,pc,sz,name):
        a,b,c,d=[u.reg_read(A+i) for i in range(4)]
        read=lambda addr,n:bytes(u.mem_read(addr,n))
        value=0
        if name=='profile_pause':value=int(self.fail!='dirty') # 模拟相机保存互斥边界
        elif name=='esp_rom_crc32_le':value=zlib.crc32(read(b,c),a)
        elif name=='memcmp':value=int(read(a,c)!=read(b,c))
        elif name=='memchr':
            i=read(a,c).find(bytes([b&255]));value=0 if i<0 else a+i
        elif name=='xTaskGetTickCount':value=self.tick
        elif name=='vTaskDelay':
            if self.fail!='stop':u.mem_write(self.addr['stopped'],u32(1))
        elif name=='esp_partition_find_first':
            value=self.parts[{(0,16):0,(0,17):1,(1,0):3}[(a,b)]]
            if self.fail=='layout' and a==1:value=0
        elif name=='esp_ota_get_running_partition':value=self.parts[self.slot]
        elif name=='esp_ota_get_next_update_partition':value=self.parts[self.next]
        elif name=='esp_ota_begin':
            validate(a==self.parts[self.next] and a!=self.parts[self.slot] and b<=0x1e0000,'unsafe target')
            validate(get(read(self.addr['stopped'],4),0)==1,'active camera')
            self.began=True;self.n=b;self.raw.clear();u.mem_write(c,u32(31))
        elif name=='esp_ota_write':
            validate(a==31 and self.began and len(self.raw)+c<=self.n,'overflow')
            if self.fail=='write' and self.writes==7:value=1
            else:self.writes+=1;self.raw.extend(read(b,c))
        elif name=='esp_ota_end':
            self.began=False
            value=int(len(self.raw)!=self.n or sha(self.raw[:-32])!=self.raw[-32:])
        elif name=='esp_ota_abort':self.began=False
        elif name=='esp_partition_read':
            validate(a==self.parts[self.next] and b+d<=len(self.raw),'read overflow')
            blob=bytearray(self.raw[b:b+d])
            if self.fail=='readback' and b==1024:blob[22]^=1
            self.read+=d;u.mem_write(c,bytes(blob))
        elif name=='mbedtls_sha256_starts':self.digest=hashlib.sha256()
        elif name=='mbedtls_sha256_update':self.digest.update(read(b,c))
        elif name=='mbedtls_sha256_finish':u.mem_write(b,self.digest.digest())
        elif name=='esp_ota_set_boot_partition':
            validate(a==self.parts[self.next] and self.read==2*self.n and self.raw==images[1-self.which],'commit before verification')
            if self.fail=='select':value=1
            else:self.selected=True
        elif name=='esp_ota_mark_app_valid_cancel_rollback':self.confirmed=True
        elif name=='esp_ota_check_rollback_is_possible':value=1;self.revert=True
        u.reg_write(A,value);u.reg_write(PC,u.reg_read(RA))

    def send(self,raw):
        self.u.mem_write(self.p,bytes(raw))
        self.run('j15_packet',self.p,len(raw),self.q)
        reply=bytes(self.u.mem_read(self.q,96))
        validate(get(reply,92)==zlib.crc32(reply[:92]),'response crc')
        return reply
    def media(self,video=True,iq=True):
        # 先走实际的 JPEG 边界策略，再由夹具封包解包。主机解码成功后模拟 USB 发送完成通知。
        result={}
        if video:
            jpeg=(paths[self.which]/'synthetic.jpg').read_bytes()
            addr=0x300000;self.u.mem_write(addr,jpeg)
            check=self.run
            validate(check('camera_jpeg_publishable',addr,len(jpeg),1048576,0,225280)==1,'jpeg')
            validate(check('camera_jpeg_publishable',addr,len(jpeg)-1,1048576,0,225280)==0,'truncated jpeg accepted')
            chunks=[bytes([2,0x80 | (2 if k+16382>=len(jpeg) else 0)])+jpeg[k:k+16382] for k in range(0,len(jpeg),16382)]
            received=b''.join(c[c[0]:] for c in chunks)
            img=Image.open(io.BytesIO(received));img.load()
            validate(img.size==(1920,1080) and received==jpeg and chunks[-1][1]&2,'host sample')
            self.run('j15_frame_sent')
            result.update(jpeg=len(jpeg),sha=sha(received).hex(),size=img.size)
        if iq:
            f=self.e['transfer']
            validate(f(3,0x81)==52 and f(3,1,96)==96 and f(3,0x81)==96 and f(3,1,52)==52 and f(3,0x81)==52,'sharp')
            validate(f(2,1,0)==0 and f(2,0x81)==0 and f(2,1,128)==128 and f(2,0x81)==128,'saturation')
            result.update(sharp=[52,96,52],sat=[128,0,128])
        self.tick+=1200
        return result

def edge_cases():
    im=images[1];head=info(im);b=Board(0)
    def rc(p,want):
        got=get(b.send(p),12)
        validate(got==want,f'status {got} expected {want}')
    rc(packet(1)[:500],1)
    p=bytearray(packet(2,0,head));p[71]^=1;rc(p,1)
    rc(packet(2,0,u32(0x1e0001)+head[4:]),3)
    rc(packet(2,0,info(images[0])),3)
    for offset in [12,48,80]:
        x=bytearray(head);x[36+offset]^=1;rc(packet(2,0,x),3)
    validate(not b.began,'erase before target validation')
    b.media();b.tick-=1200;rc(packet(2,0,head),5);b.tick+=1200
    rc(packet(2,0,head),0)
    rc(packet(4),2);rc(packet(5),2)
    rc(packet(3,0,im[:4000],sid=55),2)
    rc(packet(3,4000,im[4000:8000]),4)
    rc(packet(3,0,im[:4000]),0);rc(packet(3,0,im[:4000]),4)
    rc(packet(6),0)
    validate(not b.selected and not b.began,'abort')
    b=Board(1,True,slot=0)
    rc(packet(7,0,im[176:208]),8)
    b.media(False,True);rc(packet(7,0,im[176:208]),8)
    b.media(True,False);rc(packet(7,0,bytes(32)),2)
    validate(not b.confirmed,'confirmed without both conditions')
    print('PASS malformed, CRC, oversize, same version, chip, family, project, video busy, early verify/boot, session, gap, duplicate, cancel, proof and hash guards')

def test(scenario,old=0,slot=2):
    new=1-old
    b=Board(old,slot=slot,fail=scenario);device=b
    before=b.media();after=None
    app=paths[new]/'function_ev_sc2336.bin'
    proc=subprocess.Popen([str(exe),'--pipe',str(app)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    points=[];dropped=False
    try:
        while True:
            req=proc.stdout.read(4096)
            if not req:break
            assert len(req)==4096
            op=get(req,4)
            # 模拟 512 字节边界与任意短分片，重组后交给 ELF 内的同一个 j15_packet。
            request=b''.join(req[j:j+317] for j in range(0,4096,317))
            if op==3 and scenario=='disconnect' and b.writes==87:
                b.run('j15_cancel');dropped=True;proc.stdin.close();break
            if op==3 and b.writes==5 and scenario=='crc':
                buf=bytearray(request);buf[400]^=0x80;request=bytes(buf)
            if op==3 and b.writes==5 and scenario=='corrupt':
                buf=bytearray(request);buf[400]^=0x80;buf[20:24]=u32(zlib.crc32(buf[:20]+buf[24:24+get(buf,16)]));request=bytes(buf)
            reply=device.send(request)
            if op==3 and b.writes==4 and scenario=='ack':
                reply=reply[:-1]+bytes([reply[-1]^0x80])
            points.append([op,get(reply,12),get(reply,16),get(reply,20),get(reply,88)])
            if op==5 and b.selected:
                if scenario=='lost_boot_ack':
                    dropped=True;proc.stdin.close();break
                device=Board(new,True,slot=b.next)
                after=device.media(scenario!='no_video',scenario!='no_controls')
            proc.stdin.write(reply);proc.stdin.flush()
        code=proc.wait(8)
        note=proc.stderr.read().decode(errors='replace').strip().splitlines()[-1]
    finally:
        if proc.poll() is None:proc.kill()
        for s in (proc.stdin,proc.stdout,proc.stderr):s.close()
    ok=scenario.startswith('normal')
    if ok:
        validate(code==0 and b.selected and device.confirmed and before==after and bytes(b.raw)==images[new],'normal')
    else:
        validate(code!=0 and not device.confirmed,'unexpected accept')
        if scenario in ('no_video','no_controls'):
            validate(b.selected and device.revert and 'REVERT' in note,'rollback')
        elif scenario=='lost_boot_ack':
            validate(b.selected and dropped,'commit loss')
        else:
            validate(not b.selected and not b.began,'damaged previous image')
    print('PASS',scenario,b.writes,len(b.raw),note,flush=True)
    return dict(scenario=scenario,accepted=ok,selected=b.selected,rollback_request=device.revert,
                target='AB'[b.next],prior=['A','B','factory'][slot],version=old,host=note,
                blocks=b.writes,written=len(b.raw),readback=b.read,points=points,before=before,trial=after)
if __name__=='__main__':
    print('APP', [b[48:80].rstrip(b'\0').decode() for b in images],flush=True)
    edge_cases()
    cases=[test('normal'),test('normal_A_B',1,0),test('normal_B_A',0,1)]
    for fault in ['dirty','layout','stop','disconnect','crc','ack','corrupt','write','readback','select','no_video','no_controls','lost_boot_ack']:
        cases.append(test(fault))
    (out/'roundtrip.json').write_text(json.dumps(cases,ensure_ascii=False,indent=1),'utf8')
    print('PASS simulated host vs RV32 ELF. USB, IDF flash/boot, JPEG and ISP hardware simulated.')
