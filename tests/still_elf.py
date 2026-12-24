"""在已链接的 TinyUSB 视频类中模拟 VS 静态协商、触发与实际 MJPEG 包头。"""
# 先查视频流接口的静态图参数，再检查触发后的包头。STI 位只标识本次静态帧，后续预览包应恢复正常。
from pathlib import Path
import runpy,struct
env=runpy.run_path(str(Path(__file__).with_name("sdk_ep0.py")))
globals().update({k:v for k,v in env.items() if not k.startswith("__")})
def usb(cpu,pc,n,name):
    reg(A0,1)
    reg(PC,rd(RA))
for name in ("p4x_uvc_control_trace","usbd_edpt_claim","usbd_edpt_xfer","usbd_edpt_release"):
    if name in address:
        pc=address[name]
        u.hook_add(UC_HOOK_CODE,usb,user_data=name,begin=pc,end=pc)
# 此固件单路，依据实际配置定位 VS 和 Bulk IN。
cfg=bytes.fromhex(lut["usb"])
start=cfg.index(bytes([9,4,1,0]))-17
ep=cfg.index(bytes([7,5,0x81,2]))-17
stm=address["_videod_streaming_itf"]
u.mem_write(stm,struct.pack("<BB5H5IBB",0,0,start,ep+7,start,ep,0,0,0,0,16384,0,0,2))
def query(sel,cmd,size,data=None,short=0):
    u.mem_write(req,struct.pack("<BBHHH",0x21 if cmd==1 else 0xa1,cmd,sel<<8,1,size))
    state.pop("payload",None)
    dispatch="videod_control_xfer_cb"
    if not run(dispatch,0,1,req):return None
    buf=state["payload"]
    if data is not None:u.mem_write(buf,data)
    write(address["_usbd_dev"]+14,size-short,"H")
    if not run(dispatch,0,2,req):return None
    assert run(dispatch,0,3,req)
    return bytes(u.mem_read(buf,size))
for s in (3,4,5):
    n=1 if s==5 else 11
    assert query(s,0x85,2)==bytes([n,0]),"missing STILL length control"
    assert query(s,0x86,1)==bytes([3])
    assert query(s,1,n+1) is None
    assert query(s,1,n,bytes(n),1) is None
    if s==5:continue
    assert query(s,1,n,bytes([2,1,0])+bytes(8)) is None
    assert query(s,1,n,bytes([1,1,0])+bytes(8)) is not None
    for cmd in (0x81,0x82,0x83,0x87):
        fmt,idx,compression,limit,payload=struct.unpack("<BBBII",query(s,cmd,11))
        assert (fmt,idx)==(1,1) and limit>=225280 and payload==16384
print("PASS VS STILL PROBE/COMMIT 11 bytes, Trigger 1 byte, short SET and invalid format rejected")
def trigger(v):
    return query(5,1,1,bytes([v]))
assert trigger(9) is None
assert trigger(1) and trigger(0)
assert query(5,0x81,1)==bytes([0])
assert trigger(1)
assert query(5,0x81,1)==bytes([1])
# 不走硬件 DMA，使用真实驱动的首个包头、后续回调和 EOF。
payload=address["_videod_streaming_epbuf"]
u.mem_write(payload,bytes([2,128]))
def send(still):
    assert run('tud_video_n_frame_xfer',0,0,0x2b0000,20000)
    assert (u.mem_read(payload+1,1)[0]&0x22)==(32 if still else 0)
    assert run('videod_xfer_cb',0,0x81,0,16384)
    assert (u.mem_read(payload+1,1)[0]&0x22)==(34 if still else 2)
    assert run('videod_xfer_cb',0,0x81,0,3620)
if 'tud_video_frame_xfer_complete_cb' in address:
    pc=address['tud_video_frame_xfer_complete_cb']
    u.hook_add(UC_HOOK_CODE,usb,user_data='done',begin=pc,end=pc)
send(True)
send(False)
assert trigger(1) and trigger(0)
send(False)
print('PASS one STI frame per trigger including EOF, next frame clean, cancellation')
