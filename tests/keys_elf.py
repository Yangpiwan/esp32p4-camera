"""用本次链接的 RV32 ELF 测 SW1 / SW2 与 USB 交接。替换 GPIO、时钟、调度器，绝不碰实机。"""
# 按下和松开都用模拟时钟推进。分别核对 GPIO 电平、按键事件和快门通知，避免把通知计数当作已保存照片数。
import runpy
from pathlib import Path
env = runpy.run_path(str(Path(__file__).with_name("sdk_ep0.py")))
globals().update({k: v for k, v in env.items() if not k.startswith("__")})

raw = 0
en = []
masks = []
resume = None
def io(machine, pc, size, name):
    a, b = rd(A0), rd(A0+1)
    result = 0
    if name == 'gpio_config':
        masks.append(int.from_bytes(u.mem_read(a,8),'little'))
    elif name == 'gpio_get_level':
        assert a in (2,3)
        result = int(not (raw & (1 << (a-2))))
    elif name == 'gpio_set_level':
        assert a == 4 and b in (0,1)
        en.append(b)
    elif name == 'xTaskCreatePinnedToCore':
        assert a == address['scan_keys']
        result = 1
    elif name == 'xPortEnterCriticalTimeout':
        result = 1
    elif name == 'esp_random':
        result = 0x32451235
    elif name == 'vTaskDelay':
        assert a == 10
        machine.emu_stop()
        return
    reg(A0,result)
    reg(PC,rd(RA))

for name in ('gpio_config','gpio_get_level','gpio_set_level','esp_random',
             'xTaskCreatePinnedToCore','xPortEnterCriticalTimeout','vPortExitCriticalMultiCore','vTaskDelay'):
    pc = address[name]
    u.hook_add(UC_HOOK_CODE,io,user_data=name,begin=pc,end=pc)

# 只观察按键层交给 UVC 的调用，不替换固件实现，也不将调用次数当作电脑收图次数。
notifications = []
def observe_shutter(machine, pc, size, unused):
    notifications.append(simulated_time_us[0])
shutter_entry = address['camera_uvc_shutter_notify']
u.hook_add(UC_HOOK_CODE,observe_shutter,begin=shutter_entry,end=shutter_entry)

def feed(bits,count):
    global raw,resume
    raw = bits
    for i in range(count):
        simulated_time_us[0] += 10000
        if resume is None:
            reg(SP,0x390000)
            reg(A0,0)
            start = address['scan_keys']
        else:
            u.context_restore(resume)
            start = rd(RA)
        u.emu_start(start,done,count=20000)
        assert rd(PC) == address['vTaskDelay']
        resume = u.context_save()

def status():
    rec = struct.unpack_from('<16I',packet(0x66),24)
    assert rec[0] == 0x3159454B and rec[1]&32
    return rec
def conflicts():
    # 0x66 应答的偏移 20 状态字高半部含 8 位计数，PC 收到的值必须与按键模块一致。
    reported = packet(0x66)[22]
    assert reported == run('camera_keys_conflicts')
    return reported

def offer(stamp):
    run('camera_keys_offer',0x2b0000,len(stream),723,stamp,0)

baseline_heap=next_photo[0]
assert run('camera_keys_start') and en == [0] and masks == [16,12]
assert vendor(0x66,95) is None and vendor(0x66,96,4) is None
def native():
    data=struct.unpack_from('<16I',packet(0x66,1),24)
    assert data[0]==0x3259454B
    return data
assert native()[2:9]==(0,0,0,0,0,0,0)
assert vendor(0x67,1) is None
feed(3,25)
assert status()[2:4] == (0,0) and en == [0]
feed(1,100)  # 启动双低后只松一键，仍不能开灯。
feed(0,6)
expected_conflicts = 1  # 上电即双低，只计一次。
for bits in [1,0,1,0,1,0]: feed(bits,2)
assert status()[2] == 0

# 旧版重叠会同时开灯并锁存 JPEG。新版应丢弃本轮所有未完成的按键动作。
for case, seq in (
        ('both 270ms', [(3,27)]),
        ('both held', [(3,160),(2,100)]),
        ('SW1 before overlap', [(1,1028),(3,280),(1,25)]),
        ('SW2 threshold collision', [(2,83),(3,4),(2,140)]),
        ('both at start', [(3,4),(2,130)]),
        ('no clean release', [(1,20),(0,3),(2,140)]),
        ('rolling release', [(2,10),(1,25),(0,2),(2,100)])):
    expected_conflicts += 1
    for bits, samples in seq:
        feed(bits,samples)
    feed(0,6)
    s = status()
    assert en == [0] and s[2:5] == (0,0,0) and s[14]==0 and not (s[1]&31), (case,en,s)
    assert not run('camera_keys_waiting')
    assert conflicts() == expected_conflicts, case
    print("PASS reject",case)
prior = conflicts()
feed(1,200)
assert en == [0] and status()[1]&5 == 1 and status()[2]==0
feed(0,3)
assert en == [0]  # 松手未稳定，不可翻转。
feed(1,2)
feed(0,5)
assert conflicts() == prior
assert en == [0,1] and status()[1]&5 == 4 and status()[2]==1
feed(3,10)
assert status()[1]&7 == 7 and status()[3] == 0 and not run('camera_keys_waiting')
feed(0,6)
assert en == [0,1] and status()[2:4] == (1,0)
feed(1,40)
feed(0,6)
feed(2,10)
assert status()[1]&3 == 2 and status()[3] == 0
feed(0,3)
assert not notifications
feed(0,1)
assert notifications==[simulated_time_us[0]]
feed(0,2)
s = status()
assert en == [0,1,0] and s[2:4] == (2,1)
def only_uvc():
    state=status()
    assert not (state[1] & (8|16|64)) and not run('camera_keys_waiting'), ('SW2 armed local JPEG',state)
    assert state[4:9]==(0,)*5 and state[10:14]==(0,)*4
    assert native()[1:5]==(0,)*4 and native()[7:12]==(0,)*5
    assert next_photo[0]==baseline_heap, 'unexpected PSRAM allocated by button path'
only_uvc()
print("PASS GPIO masks, boot hold, bounce, lamp on release, overlap preserves EN, one UVC shutter without local request")
feed(0,7)
feed(2,15)
feed(0,5)
assert status()[3]==len(notifications)==2
offer(simulated_time_us[0])
only_uvc()
assert vendor(0x67,4096,1<<16) is None and vendor(0x68,12,0,bytes(12)) is None
# 验证持续预览。每个新序号都必须使用刚发布的像素，拍照不能复用上一帧。
def tick(cpu,pc,size,name):
    reg(A0,simulated_time_us[0]//1000)
    reg(PC,rd(RA))
if 'xTaskGetTickCount' in address:
    u.hook_add(UC_HOOK_CODE,tick,user_data=None,begin=address['xTaskGetTickCount'],end=address['xTaskGetTickCount'])
def publish(value,seq):
    u.mem_write(0x2d0000,bytes([value])*512)
    write(0x2c0000,seq)
    write(0x2c0008,simulated_time_us[0],'Q')
    run('publish_frame',0x2d0000,512,0x2c0000,read(address['stream_epoch'])[0],0)
def preview():
    assert run('camera_service_copy_latest',0x2e0000,512,0x2c0040)==512
    return bytes(u.mem_read(0x2e0000,512))
def check_live(value,seq):
    publish(value,seq)
    assert run('camera_service_copy_latest',0x2e0000,511,0x2c0040)==0
    assert preview()==bytes([value])*512
    record=struct.unpack_from('<16I',packet(0x66,2),24)
    assert record[:14]==(0x3359454b,)+(0,)*13 and record[14]==seq
check_live(21,900)
simulated_time_us[0]+=15000000
check_live(31,901)
run('camera_service_set_streaming',0)
assert run('camera_service_copy_latest',0x2e0000,512,0x2c0040)==0
run('camera_service_set_streaming',1)
check_live(41,902)
only_uvc()
print("PASS live preview across 15s, capacity retry and restart, no review buffer")
# 重叠计数回绕时不能产生其他动作。
before = status()
prior = conflicts()
for n in range(1,258):
    feed(3,4)
    feed(0,4)
    if n in (1, 255, 256, 257):
        assert conflicts() == ((prior+n) & 255)
assert status() == before and en == [0,1,0]
print("PASS overlap count survives USB, wraps modulo 256 and does not change ACK")
# 松手才拍，长按只记录次数，锐度、增强标志、快门和灯控都应保持原值。
def clarity():
    f=status()[1]
    return ((f>>15)&1, (f>>13)&1, (f>>14)&1, (f>>16)&255, f>>24)
assert transfer(3,1,52)==52
feed(2,200)
assert transfer(3,0x81)==52 and len(notifications)==2
assert clarity()==(1,0,0,52,0)
assert status()[14] == 1 and (status()[1]>>9)&15!=2 and status()[3] == 2
# 长按已执行后第二键不能翻转 EN 或导致补拍。
prior = conflicts()
feed(3,20)
feed(1,15)
assert conflicts() == prior+1
feed(0,8)
assert en==[0,1,0] and status()[2:4]==(2,2) and status()[14]==1
assert not run("camera_keys_waiting")
feed(2,85)
feed(0,5)
assert status()[14] == 2 and not status()[1]&128 and status()[3] == 2
assert clarity()==(1,0,0,52,0) and transfer(3,0x81)==52
clar=struct.pack('<II',s[9],0x52414c43)
assert vendor(0x6a,8,0,clar,1) is None and vendor(0x6a,8,0,bytes(8)) is None
assert vendor(0x6a,8,0,clar) and vendor(0x6a,8,0,clar) is None
feed(0,3)
assert clarity()==(1,1,0,transfer(3,0x81),1) and status()[14]==2
assert transfer(3,1,88)==88 and clarity()==(1,0,0,88,1)
for mode,number in ((1,2),(0,3)):
    assert vendor(0x6a,8,0,clar)
    feed(0,3)
    assert clarity()==(1,mode,0,transfer(3,0x81),number)
    run("camera_snapshot",0x2c0000,0x2c0040)
    assert read(0x2c0000+3*4)[0]==88
assert transfer(3,0x81)==88
print('PASS software clarity, debounce, saved setting, manual takeover, queued CLAR, no false AF')
start=struct.pack('<II',s[9],0x53434f46)
assert vendor(0x6a,8,0,start,1) is None and vendor(0x6a,8,0,bytes(8)) is None
assert vendor(0x6a,8,0,start) and (status()[1]>>9)&15==3
assert status()[14] == 2 and status()[15] == 0
simulated_time_us[0]+=30000001
assert not status()[1]&128
feed(2,80)  # 稳定按下至稳定松开恰好 800 ms，仍属于长按。
feed(0,5)
assert status()[14] == 3 and (status()[1]>>9)&15==3
assert clarity()==(1,0,0,88,3) and len(notifications)==2
feed(2,79)
feed(0,5)
assert not status()[1]&128 and status()[14] == 3
print("PASS SW2 short release vs 800ms hold, no false capture, software focus command, no driver reported")
assert status()[3]==len(notifications)==3
only_uvc()
# 超过原来的八张容量，模拟持续短按和相邻短按。每次只发一个快门，实时画面持续推进。
for i in range(20):
    feed(2,20)
    feed(0,6)
    assert len(notifications)==status()[3]==4+i
    offer(simulated_time_us[0])
    check_live(50+i,(0xfffffffa+i)&0xffffffff)
    only_uvc()
print('PASS 20 successive SW2 shots across sequence wrap, no extra JPEG, no review, no queue or overflow')

# 现场 SW2 已稳定按住，另一根线中途短暂跳低，旧版把整次长按标为冲突。
prior=conflicts()
old=status()
for glitch in (1,2,3):
    before=status()
    for mask,n in [(2,40),(3,glitch),(2,22),(3,glitch),(2,19),(3,glitch),(2,70),(0,5)]: feed(mask,n)
    after=status()
    assert after[14]==before[14]+1, ('missed long press',glitch)
    assert after[2:5]==before[2:5] and conflicts()==prior and not after[1]&0x4000
print('PASS 10/20/30ms SW1 glitches during SW2 hold, one long event each, no extra capture or lamp')
for bits,n in [(2,33),(3,4),(2,165),(0,6)]: feed(bits,n)
assert status()[14]==old[14]+3 and conflicts()==prior+1
assert not run('camera_keys_waiting')
print('PASS continuous 40ms overlap still blocked until both released')

only_uvc()
assert len(notifications)==status()[3]
# UVCT 台架命令仅走通知入口，不能增加实体按键数、向队列写图或借用过期启动号。
before=status()
queue_before=native()[1:5]
events_before=len(notifications)
uvct=struct.pack('<I4s',before[9],b'UVCT')
assert vendor(0x69,8,0,uvct,1) is None
assert vendor(0x69,8,0,struct.pack('<I4s',before[9]^1,b'UVCT')) is None
assert len(notifications)==events_before
assert vendor(0x69,8,0,uvct) is not None
assert len(notifications)==events_before+1
assert status()==before and native()[1:5]==queue_before and not run('camera_keys_waiting')
print('PASS UVCT test notification only, invalid boot and truncated commands rejected')

# 台架显式 SHOT 独占一张诊断图，实体短按不能抢占请求、覆盖照片或误报拒绝。
cmd=struct.pack('<II',s[9],0x544f4853)
assert vendor(0x69,8,0,cmd,1) is None and vendor(0x69,8,0,bytes(8)) is None
only_uvc()
assert vendor(0x69,8,0,cmd) and status()[12:14]==(1,1)
assert vendor(0x69,8,0,cmd) is None
simulated_time_us[0]+=2500000
feed(0,6)
assert status()[10]==1 and not run('camera_keys_waiting')
assert vendor(0x69,8,0,cmd)
offer(simulated_time_us[0]-1)
assert status()[1]&8
u.mem_write(0x2b0000,stream)
offer(simulated_time_us[0])
u.mem_write(0x2b0000,b'X'*len(stream))
s=status()
assert s[1]&16 and s[5:9]==(723,len(stream),1,zlib.crc32(stream)) and s[13]
assert native()[1:5]==(1,1,1,0)
events_before=len(notifications)
feed(2,20);feed(0,6)
assert len(notifications)==events_before+1 and status()[3]==s[3]+1
assert status()[4:9]==s[4:9] and not run('camera_keys_waiting')
assert vendor(0x67,4096,2<<16) is None and vendor(0x67,4096,65538) is None
assert b''.join(vendor(0x67,n,65536+i) for i,n in enumerate((4096,4096,3)))==stream
ack=struct.pack('<III',s[9],s[7],s[8])
for i in (0,4,8):
    bad=bytearray(ack)
    bad[i]^=1
    assert vendor(0x68,12,0,bytes(bad)) is None
assert vendor(0x68,12,0,ack,1) is None and status()[1]&16
assert vendor(0x68,12,0,ack) is not None and status()[11]==1
assert vendor(0x68,12,0,ack) is None and vendor(0x67,4096,65536) is None
assert native()[2:5]==(0,1,0)
print('PASS explicit diagnostic SHOT only, timeout, stale frame, immutable during SW2, chunks, CRC and ACK')
