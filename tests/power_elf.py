"""离线执行已交付的 RISC-V APP。只模拟 GPIO、ADC 校准结果、系统任务切换、时钟、NVS 和 USB 传输边界。
不枚举或写入设备。输出的测试包仅给 WPF 自检，不能作为实测报告。
"""
from pathlib import Path
import sys,struct,zlib,hashlib
from elftools.elf.elffile import ELFFile
from unicorn import Uc,UC_ARCH_RISCV,UC_MODE_RISCV32,UC_HOOK_CODE
from unicorn.riscv_const import (UC_RISCV_REG_A0 as A0,UC_RISCV_REG_PC as PC,UC_RISCV_REG_GP as GP,
    UC_RISCV_REG_SP as SP,UC_RISCV_REG_RA as RA,UC_RISCV_REG_MSTATUS as STATUS)

root=Path(sys.argv[1])
dest=Path(sys.argv[2]);dest.mkdir(exist_ok=True,parents=True)
elf_file=root/'function_ev_sc2336.elf'
assert hashlib.sha256(elf_file.read_bytes()).digest()==elf_file.with_suffix('.bin').read_bytes()[176:208]
disk={}
stop=0x3fff00
data=0x220000
missing=0x1102

class Test:
    def __init__(self):
        self.t=0
        self.id={23:1,5:1}
        self.mv={4:2500,5:850,6:500}
        self.lowspace=False
        self.adc_error=False
        self.staged=None
        self.calls=0
        self.write_fail=False
        self.u=u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32)
        with elf_file.open('rb') as f:
            elf=ELFFile(f)
            self.addr={s.name:s['st_value'] for s in elf.get_section_by_name('.symtab').iter_symbols() if s.name}
            for base,size in [(0x40000000,0x200000),(0x4ff00000,0x100000),(0x4fc00000,0x100000),(0x200000,0x200000)]:
                u.mem_map(base,size)
            for sec in elf.iter_sections():
                if sec['sh_flags']&2 and sec['sh_type']!='SHT_NOBITS' and 0x40000000<=sec['sh_addr']<0x50000000:
                    u.mem_write(sec['sh_addr'],sec.data())
        u.reg_write(GP,self.addr['__global_pointer$'])
        u.reg_write(STATUS,0x6000)
        for name in ('xQueueCreateMutex xTaskCreatePinnedToCore xQueueSemaphoreTake xQueueGenericSend vTaskDelay vTaskDelete '
                     'gpio_config gpio_get_level adc_oneshot_new_unit adc_cali_create_scheme_curve_fitting adc_oneshot_config_channel '
                     'adc_oneshot_read adc_cali_raw_to_voltage now_ms nvs_get_stats nvs_get_blob nvs_set_blob nvs_open nvs_close '
                     'nvs_commit j15_live_allowed esp_rom_crc32_le snprintf memset memcmp memcpy').split():
            pc=self.addr[name]
            if 0x4fc00000<=pc<0x4fd00000:u.mem_write(pc,struct.pack('<I',0x8067))
            u.hook_add(UC_HOOK_CODE,self.hook,user_data=name,begin=pc,end=pc)
        self.run("power_start")
        assert self.calls==27
        self.ctx=None
        self.resume=self.addr['monitor']
    def hook(self,u,pc,size,name):
        a,b,c,d=[u.reg_read(A0+i) for i in range(4)]
        def put(ptr,x):u.mem_write(ptr,struct.pack('<I',x))
        def get(ptr):return int.from_bytes(u.mem_read(ptr,4),'little')
        def key(ptr):return bytes(u.mem_read(ptr,10)).split(b'\0')[0]
        ret=0
        if name.startswith('xQueue') or name in ('xTaskCreatePinnedToCore','j15_live_allowed'):ret=1
        elif name=='adc_oneshot_new_unit':put(b,1)
        elif name=='adc_cali_create_scheme_curve_fitting':put(b,get(a+4))
        elif name=='adc_oneshot_read':
            self.calls+=1
            if self.adc_error:ret=0x107
            else:put(c,self.mv[b])
        elif name=='adc_cali_raw_to_voltage':put(c,b)
        elif name=='gpio_get_level':ret=self.id[a]
        elif name=='now_ms':ret=self.t&0xffffffff
        elif name=='memset':u.mem_write(a,bytes([b&255])*c);ret=a
        elif name=='memcpy':u.mem_write(a,bytes(u.mem_read(b,c)));ret=a
        elif name=='memcmp':ret=int(u.mem_read(a,c)!=u.mem_read(b,c))
        elif name=='snprintf':u.mem_write(a,('r%02d'%d).encode()+b'\0');ret=3
        elif name=='esp_rom_crc32_le':ret=zlib.crc32(u.mem_read(b,c),a)
        elif name=='nvs_open':
            assert bytes(u.mem_read(a,13))==b'sc2336_power\0'
            if not b and not disk:ret=missing
            else:put(c,123)
        elif name=='nvs_get_stats':put(b+8,30 if self.lowspace else 400)
        elif name=='nvs_get_blob':
            if key(b) not in disk:ret=missing
            else:
                value=disk[key(b)]
                assert get(d)==len(value)
                u.mem_write(c,value);put(d,len(value))
        elif name=='nvs_set_blob':
            assert 0<=int(key(b)[1:])<32
            self.staged=(key(b),bytes(u.mem_read(c,d)))
        elif name=='nvs_commit':
            if self.write_fail:ret=1
            else:disk[self.staged[0]]=self.staged[1]
            self.staged=None
        elif name in ('vTaskDelay','vTaskDelete'):
            self.resume=u.reg_read(RA) if name=='vTaskDelay' else None
            u.emu_stop();return
        u.reg_write(A0,ret);u.reg_write(PC,u.reg_read(RA))
    def run(self,name,*args):
        u=self.u;u.reg_write(SP,0x3f0000);u.reg_write(RA,stop)
        for i,v in enumerate(args):u.reg_write(A0+i,v)
        u.emu_start(self.addr[name],stop,count=100000)
        assert u.reg_read(PC)==stop
        return u.reg_read(A0)
    def advance(self,count=1,dt=250):
        u=self.u
        if self.ctx is None:
            u.reg_write(SP,0x360000);u.reg_write(RA,stop)
            u.emu_start(self.resume,stop,count=20000)
        else:u.context_restore(self.ctx)
        for _ in range(count):
            self.t+=dt
            assert self.resume
            u.emu_start(self.resume,stop,count=20000)
        self.ctx=u.context_save()
    def read(self,seq=0,save=None):
        assert self.run('j15_preview_query',17,seq,data)==1
        b=bytes(self.u.mem_read(data,96));r=struct.unpack('<24I',b)
        assert r[:6]==(0x31554353,17,0x32565750,0,seq,0)
        assert r[23]==zlib.crc32(b[:92]) and r[6]==0x31525750
        if save:(dest/(save+'.pkt')).write_bytes(b)
        return r[6:22]

def unplug_during_current():
    """在第 40 次有效电压即将进入历史时拔板，检查实时状态、历史以及重插消抖。"""
    class Detector(Test):
        # 初始化和前 39 笔始终在位。仅在目标 ADC 通道第一次读取时改变识别脚。
        unplug_at = None
        fail_at = None

        def hook(self, u, pc, size, name):
            if name == "adc_oneshot_read":
                channel = u.reg_read(A0 + 1)
                if channel == self.unplug_at:
                    self.id[23] = 1
                    self.unplug_at = None
                self.adc_error = channel == self.fail_at
            super().hook(u, pc, size, name)

    # GPIO21 放大输出、GPIO22 基准电压，分别对应 ADC 通道 5 和 6。
    # 除驱动报错外，另测基准越界、数值仍正常但识别脚已断开的情况。
    for channel, adc_failure, ref in ((5, True, 500), (6, True, 500), (6, False, 650), (6, False, 500)):
        assert not disk
        sim = Detector()
        sim.run("power_confirm")
        sim.id[23] = sim.id[5] = 0
        sim.fail_at = channel if adc_failure else None
        sim.mv[6] = ref
        sim.advance(2 + 39)
        previous = sim.read()
        expected = (8, 5000, 65535) if adc_failure or ref > 600 else (2, 5000, 700)
        assert (previous[1], *previous[9:11]) == expected and not disk
        sim.unplug_at = channel
        sim.advance()
        current = sim.read()
        assert sim.unplug_at is None and current[1] == 1 and current[9:11] == (0, 0) and not disk, (
            "拔板后仍有读数或写入了历史", channel, current, list(disk))
        sim.id[23] = 0
        sim.advance(2)
        assert sim.read()[1] == 0
        sim.advance()
        assert sim.read()[1] == expected[0] and not disk
    print("PASS unplug during current ADC/scale, no stale voltage or history, replug debounce", flush=True)


if __name__=='__main__':
    print('SIMULATED only: '+root.name,flush=True)
    unplug_during_current()
    x=Test()
    x.advance(5)
    assert x.read()[1:5]==(1,1,0,0) and x.calls==27
    x.id[23]=0
    x.advance(48)
    assert x.read()[1]==7 and x.read()[9:11]==(5000,65535) and not disk
    x.run('power_confirm')
    x.advance(20)
    x.mv[4]=2450
    x.advance(20)
    assert x.read(save='voltage')[9:11]==(4900,65535)
    a=x.read(1,'row_v')
    assert a[1]==7 and a[5:7]==(1,1) and a[9:16]==(4950,65535,4900,5000,65535,65535,40),a
    print("PASS unconfirmed trial, no detector, voltage-only 5000/4900 mV, mean 4950 mV; missing current preserved",flush=True)
    x.id[5]=0
    x.advance(240)
    b=x.read(2,'row_vi')
    assert b[1]==2 and b[9:16]==(4900,700,4900,4900,700,700,240),b
    assert x.read(save='normal')[9:11]==(4900,700)
    x.mv[6]=650;x.advance()
    assert x.read(save='fault')[1]==8 and x.read()[9:11]==(4900,65535)
    x.mv[4]=3300;x.advance();assert x.read()[1]==4 and not x.read()[9]
    x.adc_error=True;x.advance();assert x.read()[1]==3
    x.adc_error=False;x.mv[4]=2500;x.mv[6]=500;x.advance()
    x.t+=1600;assert x.read()[1]==5 and not x.read()[9]
    x.id[23]=1;x.advance();assert x.read()[1]==1
    x.run("power_pause");x.advance();assert not x.resume and len(disk)==2
    print("PASS current 700 mA, invalid current preserves V, saturation, ADC failure, stale, unplug, update pause",flush=True)
    y=Test()
    assert y.read(1)[5:]==a[5:] and y.read(2)[5:]==b[5:]
    y.run('power_confirm');y.id[23]=0
    y.t=2**32-5000
    y.lowspace=True;y.advance(42);assert y.read()[2]&2 and len(disk)==2
    y.lowspace=False;y.write_fail=True;y.advance(240);assert y.read()[2]&2 and len(disk)==2
    y.write_fail=False;y.advance(240);assert y.read()[2]==1 and y.read()[3:5]==(3,3)
    print('PASS simulated restart, NVS low space, commit failure and retry',flush=True)
    y.advance(30*240)
    assert len(disk)==32 and y.read()[3:5]==(33,32) and y.read(1)[1]==6 and y.read(33)[6]==3
    corrupt=bytearray(disk[b'r01']);corrupt[12]^=1;disk[b'r01']=bytes(corrupt)
    z=Test()
    assert z.read()[2]&4 and z.read()[3:5]==(33,31) and z.read(2)[1]==6 and z.read(33)[1]==7
    print("PASS 32-slot rollover, CRC corruption isolated, other records recover after simulated restart")


    # 保留整个应答帧，交给同版 Windows 客户端按 250 ms 时间轴回放。
    # 使用模拟的校准引脚电压。5 V 母线等效于采样脚 2500 mV。
    for kind in ("stable", "dip", "high", "spread", "detached"):
        disk.clear()
        sim=Test()
        sim.run("power_confirm")
        sim.id[23]=0
        sim.advance(2)
        with (dest/(kind+".packets")).open("wb") as frames:
            for sample in range(241):
                value=2490+sample%5*5
                if kind=="dip" and (40<=sample<50 or sample==75):value=2300
                if kind=="high" and sample>=180:value=2650
                if kind=="spread":value=2450 if sample<100 else 2505
                if kind=="detached" and sample>=120:sim.id[23]=1
                sim.mv[4]=value
                sim.advance()
                fields=sim.read()
                if sim.id[23]:assert fields[1]==1 and fields[9]==0
                else:assert fields[1]==7 and fields[9]==2*value
                frames.write(bytes(sim.u.mem_read(data,96)))
    print("PASS 5 simulated ADC streams, 241 x 96 bytes per stream, MCU to WinUSB replay fixtures")

