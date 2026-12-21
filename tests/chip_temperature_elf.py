"""在实际 ELF 运行温度任务、EP0、Bulk 和 CRC。驱动返回、时钟、任务切换、ADC 都由测试提供。"""
import struct, zlib
from power_elf import Test, data, stop, root, dest, UC_HOOK_CODE, A0, PC, RA, SP

def word(v):
    return struct.pack('<I',v&0xffffffff)

class Thermal(Test):
    def __init__(self,fail=''):
        self.fail=fail
        self.c=42.7
        self.us=(1<<32)-256
        self.rc=0
        self.reads=0
        self.profile=0x64
        self.removed=False
        self.thermal=None
        super().__init__()
        for n in ('esp_timer_get_time','temperature_sensor_install','temperature_sensor_enable',
                  'temperature_sensor_get_celsius','temperature_sensor_uninstall','profile_flags'):
            pc=self.addr[n]
            self.u.hook_add(UC_HOOK_CODE,self.hook,user_data=n,begin=pc,end=pc)
        self.advance(2)
        self.u.mem_write(self.addr['esp_app_desc'],(root/'function_ev_sc2336.bin').read_bytes()[32:288])
        self.run('j15_open',self.addr['esp_app_desc'],0)
        self.u.mem_write(self.addr['running_slot'],word(3))
        self.u.mem_write(self.addr['delivered'],b'\1')
        self.u.mem_write(self.addr['j15_read_sharp'],b'\1')
        assert self.run('chip_temperature_start')==int(fail!='task')

    def hook(self,u,pc,size,name):
        a,b,c,d,e=[u.reg_read(A0+i) for i in range(5)]
        ret=0
        if name=='xTaskCreatePinnedToCore' and a==self.addr['sample_chip_temperature']:
            assert (c,e)==(4096,1)
            ret=int(self.fail!='task')
        elif name=='profile_flags':ret=self.profile
        elif name=='esp_timer_get_time':
            ret=self.us&0xffffffff
            u.reg_write(A0+1,self.us>>32)
        elif name=='temperature_sensor_install':
            assert struct.unpack('<ii',u.mem_read(a,8))==(20,100)
            if self.fail=='install':ret=1
            else:u.mem_write(b,word(99))
        elif name=='temperature_sensor_enable':
            assert a==99
            ret=int(self.fail=='enable')
        elif name=='temperature_sensor_uninstall':self.removed=True
        elif name=='temperature_sensor_get_celsius':
            assert a==99
            self.reads+=1
            u.mem_write(b,struct.pack('<f',self.c))
            ret=self.rc&0xffffffff
        elif name in ('vTaskDelay','vTaskDelete') and self.thermal is True:
            if name=='vTaskDelay':assert a==1000
            self.resume_temp=u.reg_read(RA) if name=='vTaskDelay' else None
            u.emu_stop()
            return
        else:return super().hook(u,pc,size,name)
        u.reg_write(A0,ret)
        u.reg_write(PC,u.reg_read(RA))

    def sample(self,c=42.7,rc=0):
        self.c=c
        self.rc=rc
        if self.thermal is None:
            self.resume_temp=self.addr['sample_chip_temperature']
            self.u.reg_write(SP,0x340000)
            self.u.reg_write(RA,stop)
        else:self.u.context_restore(self.thermal)
        self.thermal=True
        self.u.emu_start(self.resume_temp,stop,count=20000)
        self.thermal=self.u.context_save()

    def check(self,state,tenth=0,save=''):
        seq=self.reads
        want=0xa0000f67|(state<<24)|(tenth<<12)
        assert self.run('j15_health')==want, hex(self.run('j15_health'))
        for op in [17,1]:
            assert self.run('j15_preview_query',op,0,data)==1
            p=bytes(self.u.mem_read(data,96))
            assert struct.unpack_from('<II',p,88)==(want,zlib.crc32(p[:92]))
            if op==17:assert struct.unpack_from('<II',p,24)==(0x31525750,1)
            else:assert p[24:56].rstrip(b'\0') in (b'sc2336-j15-v1.7.3-dental',b'sc2336-j15-v1.7.4-dental',b'sc2336-j15-v1.7.4f60-dental',b'sc2336-j15-v1.7.5-dental',b'sc2336-j15-v1.7.5f60-dental',b'sc2336-j15-v1.7.6-dental',b'sc2336-j15-v1.7.6f60-dental',b'sc2336-j15-v1.7.7-dental',b'sc2336-j15-v1.7.7f60-dental',b'sc2336-j15-v1.7.8-dental',b'sc2336-j15-v1.7.8f60-dental',b'sc2336-j15-v1.7.9-dental',b'sc2336-j15-v1.7.9f60-dental',b'sc2336-j15-v1.8.0-dental',b'sc2336-j15-v1.8.0f60-dental',b'sc2336-j15-v1.8.1-dental',b'sc2336-j15-v1.8.1f60-dental',b'sc2336-j15-v1.8.2-dental',b'sc2336-j15-v1.8.2f60-dental',b'sc2336-j15-v1.8.3-dental',b'sc2336-j15-v1.8.3f60-dental',b'sc2336-j15-v1.8.4-dental',b'sc2336-j15-v1.8.4f60-dental',b'sc2336-j15-v1.8.5-dental',b'sc2336-j15-v1.8.5f60-dental',b'sc2336-j15-v1.8.6-dental',b'sc2336-j15-v1.8.6f60-dental',b'sc2336-j15-v1.8.7-dental',b'sc2336-j15-v1.8.7f60-dental')
            if save and op==17:(dest/('temp_'+save+'.bin')).write_bytes(p)
            pre=struct.pack('<5I',0x31554353,op,111,0,0)
            self.u.mem_write(data+1024,(pre+word(zlib.crc32(pre))).ljust(4096,b'\0'))
            self.run('j15_packet',data+1024,4096,data)
            bulk=bytes(self.u.mem_read(data,96))
            assert bulk[:8]==p[:8] and bulk[12:92]==p[12:92] and bulk[92:]==word(zlib.crc32(bulk[:92]))
        assert seq==self.reads

    def check_flags(self):
        # 逐项遍历三个运行槽、五个设置标志、交付帧和锐度检查状态。
        for slot in (1,2,3):
            self.u.mem_write(self.addr['running_slot'],word(slot))
            for bits in range(128):
                self.profile=bits & 0x7c
                self.u.mem_write(self.addr['delivered'],bytes([bits&1]))
                self.u.mem_write(self.addr['j15_read_sharp'],bytes([(bits>>1)&1]))
                assert self.run('j15_health') == (0xa11abc00 | slot<<8 | bits)
        print('PASS 384 legacy low-bit combinations with 42.7 C valid')

x=Thermal()
x.check(4,save='starting')
x.sample()
x.check(1,427,'live')
print('PASS simulated 42.7 C with detector absent, J15 EP0 and Bulk STATUS + POWER, CRC and legacy flags 0xf67')
x.us+=3000000
x.check(1,427)
x.us+=1
x.check(3,save='stale')
for val,rc,st,n in [(20,0,1,200),(100,0,1,1000),(0,0,1,0),(-0.01,0,5,0),(17.6,0,1,176),(19.999,0,1,200),(17.6,-1,2,0),(100.001,0,5,0),(50,-1,2,0),
                    (126,-1,5,0),(float('nan'),0,2,0),(float('inf'),0,2,0),(64.25,0,1,643),(37.14,0,1,371)]:
    x.sample(val,rc)
    x.check(st,n,{5:'outside',2:'error'}.get(st,''))
x.u.mem_write(x.addr['generation'],word(1))
x.check(3)
print('PASS age 3 s, stale at 3 s + 1 us, timestamp carry, range, read failure, NaN, infinity, rounding, recovery, concurrent publish')
for stage in ('task','install','enable'):
    y=Thermal(stage)
    if stage!='task':
        y.sample()
        assert y.resume_temp is None
    y.check(2)
    assert y.removed==(stage=='enable')
print('PASS task creation, driver install and enable failures; no prior value returned; no sensor call on USB')

z=Thermal()
z.sample()
z.check_flags()
z.id[23]=0
z.advance(3)
assert z.read()[9]==5000
assert bytes(z.u.mem_read(data+88,4))==word(0xa11abf7f)
z.sample(46,0x107)
assert z.read()[9]==5000
assert bytes(z.u.mem_read(data+88,4))==word(0xa2000f7f)
z.sample()
z.adc_error=True
z.advance()
assert z.read()[1]==3
assert bytes(z.u.mem_read(data+88,4))==word(0xa11abf7f)
print('PASS independent failure paths for ADC and temperature')
