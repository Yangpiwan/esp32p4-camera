"""把已链接的固件 ELF 加载进 RISC-V 模拟器。只模拟 CPU 和内存，不访问设备。
拦截系统锁、日志、ROM 库调用和 EP0 传输，VFS 分发至固件里的 ESP Video ISP 处理函数。
在 P4 ISP 硬件 API 入口记录参数，在传感器控制边界记录行数，模拟自动曝光启停应答。
结构偏移仅用于这一版 IDF 5.5.3、esp_video 2.5.0 和 TinyUSB 0.21.0。改版本后需复核。
"""
# 从链接产物读取符号地址，保留实际固件的内部调用。替代外设返回值的地方也是离线验证的边界。
import sys,struct,json,hashlib,re
from pathlib import Path
from elftools.elf.elffile import ELFFile
from unicorn import Uc,UC_ARCH_RISCV,UC_MODE_RISCV32,UC_HOOK_CODE
from unicorn.riscv_const import (UC_RISCV_REG_A0 as A0, UC_RISCV_REG_RA as RA,
    UC_RISCV_REG_SP as SP,UC_RISCV_REG_GP as GP,UC_RISCV_REG_MSTATUS as STATUS,UC_RISCV_REG_PC as PC)
root=Path(__file__).resolve().parents[1]
build=root/'build'
dest=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else build/'offline'
# 单口测试可分别装载升级前后各自的已编译 APP、ELF 和表。
if __name__=="__main__" and len(sys.argv)>2: build=Path(sys.argv[2]).resolve()
if 'image_dir' in globals(): build=dest=Path(image_dir)
lut=json.loads((dest/'offline.json').read_text(encoding='utf8'))
expanded_ct=lut.get('expanded_ct',False)
revision=tuple(map(int,re.match(r'sc2336-j15-v(\d+)\.(\d+)\.(\d+)',lut['scene']).groups()))
def check(test,msg):
    if not test: raise RuntimeError(msg)
check(lut['firmware_sha256']==hashlib.sha256((build/'function_ev_sc2336.bin').read_bytes()).hexdigest(),'Re-run run_offline.py')
u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32)
rd=u.reg_read
reg=u.reg_write
def write(addr,val,fmt='I'): u.mem_write(addr,struct.pack('<'+fmt,val))
def read(addr,fmt='I'): return struct.unpack('<'+fmt,u.mem_read(addr,struct.calcsize('<'+fmt)))
with (build/'function_ev_sc2336.elf').open('rb') as f:
    elf=ELFFile(f)
    address={s.name:s['st_value'] for s in elf.get_section_by_name('.symtab').iter_symbols() if s.name}
    for base,sz in [(0x40000000,0x200000),(0x4ff00000,0x100000),(0x4fc00000,0x100000),(0x200000,0x200000)]:
        u.mem_map(base,sz)
    for sec in elf.iter_sections():
        if sec['sh_flags']&2 and sec['sh_type']!='SHT_NOBITS' and 0x40000000<=sec['sh_addr']<0x50000000:
            u.mem_write(sec['sh_addr'],sec.data())
reg(GP,address['__global_pointer$'])
reg(STATUS,0x6000)
isp=0x210000
video=0x220000
private=0x230000
req=0x240000
done=0x3fff00
write(address['s_esp_video_isp'],isp)
write(isp,11);write(isp+980,12);write(isp+1092,27777);write(isp+1096,3,'B');write(isp+1004,15555)
write(video+24,private);write(private,0x250000)
vc=address['desc_fs_configuration']+17
check(bytes(u.mem_read(vc,7))==bytes.fromhex('09040000010e01'),'VC not found')
u.mem_write(address['_videod_itf'],struct.pack('<IHH',vc,len(bytes.fromhex(lut['usb']))-17-23,0))
calls={}
state={'rows':560,'agc':1,'gain':0,'gamma':{}}
def system(machine,pc,sz,name):
    a,b,c,d=(rd(A0+i) for i in range(4))
    calls[name]=calls.get(name,0)+1
    value=0
    if name=='memcpy':
        u.mem_write(a,bytes(u.mem_read(b,c))); value=a
    elif name=='memset':
        u.mem_write(a,bytes([b&255])*c); value=a
    elif name=='memcmp': value=int(bytes(u.mem_read(a,c))!=bytes(u.mem_read(b,c)))
    elif name=='strcmp':
        value=int(bytes(u.mem_read(a,64)).split(b'\0')[0]!=bytes(u.mem_read(b,64)).split(b'\0')[0])
    elif name=='profile_begin_edit': value=1  # 持久化单独用实板验证
    elif name.startswith('xQueue'): value=1
    elif name=='camera_uvc_ct_notify':
        state.setdefault('ct_events',[]).append((a,b,c))
    elif name=='camera_uvc_auto_value_notify':
        state.setdefault('live',{})[f'{a}/{b}']=c
    elif name=='esp_isp_bf_configure':
        state['bf_level']=read(b+14,'B')[0]
    elif name=='camera_uvc_mode_notify':
        state['mode_event']=(a,b)
    elif name=='tud_control_xfer':
        check(b==req and ((d in (1,2,3,4,8) or (d==11 and read(req+2,'HH') in ((0x300,1),(0x400,1)))) if read(req,'B')[0] in (0x21,0xa1) else 1<=d<=4096),'invalid EP0 data length')
        if d==8 and read(req,'B')[0] in (0x21,0xa1):
            check(expanded_ct and read(req+2,'HH')==(0x0d00,0x0100),'only CT PanTilt may transfer eight bytes')
        state['payload']=c;value=1
    elif name=='ioctl':
        check(b in (0xc0185647,0xc0185648),'unknown ioctl')
        wr=b==0xc0185648
        if a==11:
            reg(A0,video);reg(A0+1,c)
            reg(PC,address['isp_video_set_ext_ctrl' if wr else 'isp_video_get_ext_ctrl'])
            return
        check(a==12,'wrong device node')
        ctrl=read(c+20)[0]
        key={0x980911:'rows',0x980913:'gain'}[read(ctrl)[0]]
        if wr: state[key]=read(ctrl+12)[0]
        else: write(ctrl+12,state[key])
    elif name=='esp_ipa_pipeline_ioctl':
        if state.pop('fail_agc_once',False): value=1
        else: state['agc']=read(c)[0]
    elif name=='esp_isp_gamma_configure':
        pts=read(c,'32B')
        check(pts[::2]==tuple(range(16,255,16))+(255,),'invalid Gamma X grid')
        check(all(1<=v<=255 for v in pts[1::2]),'invalid Gamma Y')
        state['gamma'][b]=(pts[15],pts[5])
    elif name=='esp_isp_color_configure': state['color']=read(b,'IIII')[:3]+read(b+12,'i')
    elif name=='esp_isp_sharpen_configure':
        state['sharp']=read(b,'IIBB')
        if globals().get('emulate_sharp_registers',False):
            # 仅在模拟器内给 5.5.3 的 HAL 指向独立 RAM，每次配置前模拟上帧已经同步。
            # 返回到原指令继续执行官方驱动。使能和时钟不做硬件模拟。
            check(a==0x250000,'ISP handle changed')
            write(a+8,0x270000)
            write(0x270270,2<<30)
            u.mem_write(0x2700f4,b'\xff'*16)
            return
    elif name=='esp_isp_wbg_set_wb_gain': state['wb']=read(b,'III')
    reg(A0,value);reg(PC,rd(RA))
extra=('camera_uvc_auto_value_notify',) if revision>=(1,8,0) else ()
if extra and not globals().get('emulate_sharp_registers',False):
    extra+=('esp_isp_bf_configure','esp_isp_bf_enable','esp_isp_bf_disable')
if extra and (__name__=='__main__' or globals().get('emulate_sharp_registers',False)):
    extra+=('memcmp',)
for hook in extra+('camera_uvc_mode_notify','profile_begin_edit','profile_end_edit','memset','memcpy','strcmp','_lock_acquire','_lock_release','esp_log_timestamp','esp_log',
             'tud_control_xfer','esp_isp_gamma_configure','esp_isp_gamma_enable','ioctl','esp_ipa_pipeline_ioctl','xQueueTakeMutexRecursive','xQueueGiveMutexRecursive',
             'esp_isp_color_configure','esp_isp_sharpen_configure','esp_isp_sharpen_enable',
             'esp_isp_wbg_configure','esp_isp_wbg_set_wb_gain','esp_isp_wbg_enable')+(('camera_uvc_ct_notify',) if expanded_ct else ()):
    addr=address[hook]
    if 0x4fc00000<=addr<0x4fd00000: write(addr,0x00008067)  # ROM 未随 ELF 分发，提供 ret 指令用于模拟钩子
    u.hook_add(UC_HOOK_CODE,system,user_data=hook,begin=addr,end=addr)
def run(func,*args):
    reg(SP,0x3f0000);reg(RA,done)
    for i,v in enumerate(args):reg(A0+i,v)
    try:
        u.emu_start(address[func],done,count=100000)
        check(rd(PC)==done,'execution did not return')
    except Exception:
        print(func,args,'PC',hex(rd(PC)),'RA',hex(rd(RA)),calls,state,flush=True)
        raise
    return rd(A0)
check(run('camera_iq_start')==1,'startup failed')
print('PASS linked startup',state,flush=True)
def transfer(id_,cmd,value=0,short=False):
    ent,sel,n,*_=lut['spec'][id_]
    if cmd==0x86:n=1
    elif cmd==0x85:n=2
    out=cmd==1
    u.mem_write(req,struct.pack('<BBHHH',0x21 if out else 0xa1,cmd,sel<<8,ent<<8,n))
    state.pop('payload',None)
    if not run('videod_control_xfer_cb',0,1,req): return None
    buf=state['payload']
    if out: u.mem_write(buf,(value&((1<<(8*n))-1)).to_bytes(n,'little'))
    write(address['_usbd_dev']+14,n-int(short),'H')
    if not run('videod_control_xfer_cb',0,2,req): return None
    check(run('videod_control_xfer_cb',0,3,req)==1,'ACK failed')
    return int.from_bytes(u.mem_read(buf,n),'little',signed=id_ in (0,8) and n==2)
if __name__=='__main__':
    check(transfer(5,0x81)==lut['spec'][5][-1],'scene WB default')
    check(transfer(5,1,1)==1,'switch to auto for interlock')
    for index,(ent,sel,n,lo,hi,step,default) in enumerate(lut['spec']):
        info=15 if index in (4,6,10) else 3
        if expanded_ct and index in (7,10): info=11
        for cmd,result in [(0x82,lo),(0x83,hi),(0x84,step),(0x85,n),(0x86,info),(0x87,default)]:
            check(transfer(index,cmd)==result,f'GET {index=} {cmd=} {result=}')
    check(transfer(0,1,20,True) is None and transfer(0,0x81)==0,'short packet')
    check(transfer(3,1,256) is None and transfer(3,0x81)==52,'overflow')
    check(transfer(6,1,39) is None and transfer(4,1,5000) is None,'auto mode interlock')
    if expanded_ct:
        check(transfer(10,1,193) is None and transfer(7,0x81)==8,'bad gain must not change AE')
        if revision>=(1,8,3):
            check(transfer(10,1,0)==0 and transfer(7,0x81)==8 and state['agc']==1,'default gain must preserve AE')
        check(transfer(10,1,21)==21 and transfer(10,0x81)==21 and state['gain']==21,'gain write during AE')
        check(transfer(7,0x81)==1 and state['agc']==0 and state['mode_event']==(1,0),'gain did not freeze AE')
        check(transfer(10,0x86)==11 and transfer(6,0x86)==11,'manual gain or shutter state')
        check(transfer(7,1,8)==8 and state['agc']==1 and transfer(10,0x86)==11,'gain must remain writable')
    else:
        check(transfer(10,1,0) is None,'legacy gain interlock')
    check(transfer(7,1,1)==1 and state['agc']==0 and transfer(5,1,0)==0,'manual selection')
    print('PASS TinyUSB request dispatch and mode switching',flush=True)
    for i,v,a,b in lut['samples']:
        check(transfer(i,1,v)==v and transfer(i,0x81)==v,f'USB SET/read {i=} {v=}')
        if i==0: ok=state['color'][3]==a
        if i==1: ok=state['color'][0]==a
        if i==2: ok=state['color'][1]==a
        if i==3:
            # 旧包仍校验原阈值。1.7.3 的首档和驱动实参应严格匹配。
            hi,lo = (68,2) if lut['scene'] in ('sc2336-j15-v1.7.3-dental','sc2336-j15-v1.7.4-dental','sc2336-j15-v1.7.4f60-dental','sc2336-j15-v1.7.5-dental','sc2336-j15-v1.7.5f60-dental','sc2336-j15-v1.7.6-dental','sc2336-j15-v1.7.6f60-dental') else (16,5)
            if expanded_ct:
                # 以 52 档标定为基准。到 255 档，强边缘门槛从 68 逐步降为 16。
                hi,lo=68-(52*max(0,v-52)+101)//203,2
                if lut['scene'].startswith('sc2336-j15-v1.7.8'):
                    lo+=(5*max(0,v-52)+101)//203
                if lut['scene'].startswith('sc2336-j15-v1.7.9'):
                    lo+=(8*max(0,v-52)+101)//203
                if revision>=(1,8,0):
                    n=max(0,v-52)
                    hi=10+(58*(203-n)**2+20604)//41209
                    lo=2+(4*n+101)//203
                    if revision>=(1,8,1):
                        hi=13+(55*(203-n)**2+20604)//41209
                        lo=2+(8*(406-n)*n+20604)//41209
                    if revision>=(1,9,0):
                        lo=2+((4 if revision>=(1,9,1) else 3)*min(n,48)+24)//48
                        expected_mid=6+(106*n+101)//203
                        if revision>=(1,9,3):
                            expected_mid=round(6+170*(1.5*n/203-0.5*(n/203)**2))
                        if revision>=(1,9,4):
                            hi=15+(53*(203-n)**2+20604)//41209
                            lo=2+(6*min(n,48)+24)//48
                        if revision>=(1,9,5):
                            hi=24+(44*(203-n)**2+20604)//41209
                            lo=2+(7*min(n,48)+24)//48
                            expected_mid=6+(42*n+101)//203
                        check(b==((6*v+26)//52 if v<=52 else expected_mid),
                              f'mid texture coefficient {v=} {b=}')
                    check(state['bf_level']==2+(18*max(0,52-v)+26)//52,'BF soft range')
            ok=state['sharp']==(a,b,hi,lo)
        if i==4:
            r,g,blue=state['wb']
            ok=g==256 and abs(r-a*256/10000)<1.01 and abs(blue-b*256/10000)<1.01
        if i==6: ok=state['rows']==a
        if i==8: ok=state['color'][2]==a
        if i==9: ok=len(state['gamma'])==3 and all(v0==(a,b) for v0 in state['gamma'].values())
        if i==10: ok=state['gain']==v and read(address['sc2336_total_gain_val_map']+4*v)[0]==a
        check(ok,f'ISP or shutter mismatch {i=} {v=} {a=} {b=} {state}')
    for i in (0,1,2,3,4,6,8,9,10,5,7):
        value=lut['spec'][i][-1]
        check(transfer(i,1,value)==value,'reset')
    center={i:(a,b) for i,v,a,b in lut['samples'] if v==lut['spec'][i][-1]}
    check(state['color'][:2]==(center[1][0],center[2][0]) and state['color'][3]==0 and state['sharp'][:2]==center[3]
          and state['agc']==1 and transfer(6,0x86)==15 and transfer(4,0x86)==(15 if lut['spec'][5][-1] else 11),'restore failed')
    if revision>=(1,8,0):
        check(transfer(5,1,0)==0 and transfer(7,1,1)==1,'manual mode')
        state['live']={}
        check(transfer(5,1,1)==1 and transfer(7,1,8)==8,'auto mode')
        check(state['live']=={'1/4':transfer(6,0x81),'3/4':transfer(10,0x81),'3/10':transfer(4,0x81)},'immediate notifications')
        check(transfer(5,1,lut['spec'][5][-1])==lut['spec'][5][-1],'WB restored')
    print('PASS 2482 linked SET/GET pairs vs simulated control table. Color, Q3.5, Q4.8, exposure, hue, three Gamma channels and gain agree.')
    print('CALLS',calls)
    (dest/'linked.json').write_text(json.dumps(dict(result='PASS',scope='ELF simulation only',calls=calls,
            final=state,sha256=lut['firmware_sha256']),indent=2),encoding='utf8')
