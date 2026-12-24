"""真实链接的设备任务回调和模拟 USB。使用 run_offline.py 产生的表，不枚举设备。"""
# 在模拟内存中放入控制请求，截获 EP0 返回数据。厂商诊断命令与主机请求静态图是两条独立路径。
import runpy, sys, zlib, struct
from pathlib import Path
offline_dir=Path(sys.argv[1]).resolve()
options={'image_dir':str(offline_dir)} if (offline_dir/'function_ev_sc2336.elf').is_file() else {}
env=runpy.run_path(str(Path(__file__).with_name('run_linked_elf.py')),init_globals=options)
globals().update({k:v for k,v in env.items() if not k.startswith('__')})
assert 'sc2336_p4_set' in address, 'missing SDK control plane'
assert 'tud_vendor_control_xfer_cb' in address
def vendor(code,n=96,at=0,data=None,short=0):
    u.mem_write(req,struct.pack('<BBIH',0xc0 if data is None else 0x40,code,at,n))
    state.pop('payload',None)
    dispatch='tud_vendor_control_xfer_cb'
    if not run(dispatch,0,1,req):return None
    buf=state['payload']
    if data is not None:u.mem_write(buf,data[:n-short])
    write(address['_usbd_dev']+14,n-short,'H')
    if not run(dispatch,0,2,req):return None
    assert run(dispatch,0,3,req)
    return bytes(u.mem_read(buf,n))

def command(i,v):
    b=struct.pack('<IIi',0x31445149,i,v)
    return b+struct.pack('<IB',zlib.crc32(b),0x7e)
def setting(i,v):
    return vendor(0x63,17,0,command(i,v)) is not None
def packet(code=0x62,at=0):
    b=vendor(code,96,at)
    assert b and struct.unpack_from('<5I',b)==(0x31554353,code-0x50,0x32565750,0,at)
    assert zlib.crc32(b[:92])==int.from_bytes(b[92:],'little')
    return b
def values():
    return struct.unpack_from('<11i',packet(),24)
assert vendor(0x62) is None

# 验证主机面板新协议，不伪造 UVC 试运行凭证。拦截 NVS、ROM 和锁。
simulated_time_us = [2000000]
u.mem_map(0x1600000,0x400000)
next_photo=[0x1600000]
def service(machine,pc,size,name):
    a,b,c=[rd(A0+i) for i in range(3)]
    value=0
    if name=='esp_rom_crc32_le':value=zlib.crc32(u.mem_read(b,c),a)
    if name=='profile_flags':value=0x64
    if name=='chip_temperature_health':value=0xa11ab000
    if name=='memcmp':value=int(u.mem_read(a,c)!=u.mem_read(b,c))
    if name=='esp_timer_get_time':value=simulated_time_us[0];reg(A0+1,0)
    if name=='heap_caps_malloc':
        value=next_photo[0];next_photo[0]+=((a+4095)//4096)*4096
        assert next_photo[0] <= 0x1a00000
    if name=='heap_caps_get_free_size':value=0x900000
    if name in ('xQueueSemaphoreTake','xQueueGenericSend'):value=1
    reg(A0,value)
    reg(PC,rd(RA))
for name in ('esp_rom_crc32_le','profile_flags','chip_temperature_health','memcmp',
    'esp_isp_ccm_configure','esp_isp_ccm_enable','esp_isp_ccm_disable','esp_timer_get_time',
    'heap_caps_malloc','heap_caps_get_free_size','xQueueSemaphoreTake','xQueueGenericSend'):
    pc=address[name]
    if 0x4fc00000<=pc<0x4fd00000:write(pc,0x00008067)
    u.hook_add(UC_HOOK_CODE,service,user_data=name,begin=pc,end=pc)
run('j15_usb_ready')
assert vendor(0x62,95) is None and vendor(0x62,96,12) is None
assert vendor(0x63,17) is None and vendor(0x63,16,0,command(0,1)) is None
assert vendor(0x63,17,0,command(0,1),1) is None
assert vendor(0x63,17,0,command(0,1)[:10]+b'0123456') is None
assert not setting(0,-129) and not setting(11,0) and not setting(255,1)
assert not setting(6,156) and setting(10,71)
assert transfer(7,0x81)==1 and transfer(10,0x81)==71
assert transfer(0,1,82)==82 and values()[0]==82
assert setting(0,-91) and transfer(0,0x81)==-91
assert setting(5,1) and not setting(4,5700) and transfer(5,0x81)==1
assert setting(5,0) and setting(7,1)
for i,row in enumerate(lut['spec']):
    r=packet(at=i+1)
    assert struct.unpack_from('<4i',r,24)==tuple(row[3:])
    assert r[71]==(60 if 'f60-' in lut['scene'] else 50)
    (dest/('range%d.bin'%i)).write_bytes(r)
    if i not in (5,7):
        for v in (row[3],row[4],row[-1]):
            assert setting(i,v) and transfer(i,0x81)==v,(i,v)
assert setting(255,0)
baseline=packet()
assert baseline[68:71]==bytes([50]*3) and baseline[72:76]==b'IQD1'
assert values()[0:6]==(0,128,128,52,5700,0) and values()[7]==8
(dest/'controls.bin').write_bytes(baseline)
print('PASS UVC and vendor both directions, 11 ranges, AE/AWB interlocks, defaults, overflow/short/CRC')
# 设一帧非照片的哨兵字节，检查取景副本、分块、换代、过期及越界。另用真实照片测试宿主解码。
assert vendor(0x64) is None
for name in ('service_ready','streaming'):write(address[name],1,'B')
write(address['latest_jpeg'],0x2b0000)
stream=bytes(range(256))*32+b'END'
u.mem_write(0x2b0000,stream)
write(address['latest_size'],len(stream))
write(address['latest_info'],88)
write(address['latest_info']+8,1900000,'Q')
meta=packet(0x64)
seq,n,ticket,crc=struct.unpack_from('<4I',meta,24)
assert seq==88 and n==len(stream) and crc==zlib.crc32(stream)
u.mem_write(0x2b0000,b'X'*len(stream))
result=b''.join(vendor(0x65,size,(ticket<<16)+i) for i,size in enumerate([4096,4096,3]))
assert result==stream and vendor(0x65,4096,ticket<<16|2) is None
assert vendor(0x65,4096,(ticket+1)<<16) is None
write(address['stream_epoch'],1)
assert vendor(0x65,4096,ticket<<16) is None
write(address['latest_info']+8,1499999,'Q')
assert vendor(0x64) is None
print('PASS independent snapshot, CRC, last chunk, stale image, ticket, stream epoch')
