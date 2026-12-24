"""运行实际 RV32 采集函数，用模拟驱动注入帧长度，校验降档、恢复及缓冲归还。"""
# 用不同长度的帧覆盖编码上限的两侧。每次取到采集缓冲后，无论是否发布，都要归还给驱动。
import struct
from pathlib import Path
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32, UC_HOOK_CODE
from unicorn.riscv_const import (UC_RISCV_REG_A0 as A0, UC_RISCV_REG_RA as RA,
    UC_RISCV_REG_SP as SP,UC_RISCV_REG_GP as GP,UC_RISCV_REG_MSTATUS as STATUS,UC_RISCV_REG_PC as PC)
u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32)
rd,reg=u.reg_read,u.reg_write
def put(p,v): u.mem_write(p,struct.pack("<I",v))
def get(p): return int.from_bytes(u.mem_read(p,4),"little")
with (Path(__file__).resolve().parents[1]/"build"/"function_ev_sc2336.elf").open("rb") as file:
    elf=ELFFile(file)
    addr={s.name:s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols() if s.name}
    for start,n in [(0x40000000,0x200000),(0x4ff00000,0x100000),(0x4fc00000,0x100000),(0x200000,0x200000)]:
        u.mem_map(start,n)
    for sec in elf.iter_sections():
        if sec["sh_flags"]&2 and sec["sh_type"]!="SHT_NOBITS" and 0x40000000<=sec["sh_addr"]<0x50000000:
            u.mem_write(sec["sh_addr"],sec.data())
reg(GP,addr["__global_pointer$"])
reg(STATUS,0x6000)
raw,jpg,dst,end=0x260000,0x2a0000,0x300000,0x3fff00
for name,p in (("raw_buffer",raw),("encoder_buffer",jpg),("latest_jpeg",dst)):
    put(addr[name],p)
u.mem_write(addr["streaming"],bytes([1]))
u.mem_write(addr["service_ready"],bytes([1]))
def shim(cpu,pc,length,name):
    a,b,c,d,e,f,g=(rd(A0+i) for i in range(7))
    ret=0
    if name=="ioctl":
        io.append(b&255)
        if b&255==17: put(c+8,1920*1080*2)
    elif name=="camera_ptz_process":
        assert a==raw and b==1920*1080*2
        put(c,a)
    elif name=="jpeg_encoder_process":
        assert c==raw and d==1920*1080*2 and e==jpg and f==1048576
        q.append(get(b+16))
        size=sizes.pop(0)
        if size<0: ret=0x103
        else:
            u.mem_write(jpg,bytes.fromhex("ffd8"))
            u.mem_write(jpg+size-2,bytes.fromhex("ffd9"))
            put(g,size)
    elif name=="camera_keys_offer":
        assert a==jpg and b<=225280 and io==[17,15]
        offered.append(b)
    elif name=="memset":
        u.mem_write(a,bytes([b&255])*c)
        ret=a
    elif name=="memcpy":
        if a==dst: assert c<=225280 and b==jpg
        else: u.mem_write(a,bytes(u.mem_read(b,c)))
        ret=a
    elif name.startswith("xQueue"): ret=1
    reg(A0,ret)
    reg(PC,rd(RA))
for name in ("ioctl","esp_timer_get_time","camera_ptz_process","camera_af_sample","camera_preview_detail_sample","jpeg_encoder_process",
             "camera_keys_offer","xQueueSemaphoreTake","xQueueGenericSend","memset","memcpy","esp_log_timestamp","esp_log"):
    p=addr[name]
    if 0x4fc00000<=p<0x4fd00000: put(p,0x8067)
    u.hook_add(UC_HOOK_CODE,shim,user_data=name,begin=p,end=p)
def frame(*lengths):
    global io,q,sizes,offered
    io,q,sizes,offered=[],[],list(lengths),[]
    reg(SP,0x3f0000)
    reg(RA,end)
    reg(A0,1)
    u.emu_start(addr["capture_frame"],end,count=20000)
    assert rd(PC)==end and io==[17,15] and not sizes,(hex(rd(PC)),io,sizes)
    if lengths[-1]>225280: assert rd(A0)!=0 and not offered
    else: assert rd(A0)==0 and offered==[lengths[-1]],(rd(A0),offered,q)
    return q
assert frame(225280)==[72]
assert frame(225281,178000)==[72,56]
for _ in range(89): assert frame(134000)==[56]
assert frame(190000)==[56]
for _ in range(90): assert frame(134000)==[56]
assert frame(194000)==[72], "spare bandwidth did not restore JPEG quality"
assert frame(-1,200000)==[72,56]
assert frame(*([251000]*5))==[56,40,24,16,8]
for lo,hi in [(8,16),(16,24),(24,40),(40,56),(56,72)]:
    for _ in range(90): assert frame(90000)==[lo]
    assert get(addr["preview_quality"])==hi
print("PASS capture_frame budget 225280, downshift, 90-frame recovery, same-frame retry, QBUF, oversized rejection")
