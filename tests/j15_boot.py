"""在引导器 ELF 本身执行选槽，对 OTA 信息区模拟擦写和失电。未执行上电、镜像装载或实际 Flash。"""
import struct,sys,zlib
from pathlib import Path
from elftools.elf.elffile import ELFFile
from unicorn import Uc,UC_ARCH_RISCV,UC_MODE_RISCV32,UC_HOOK_CODE
from unicorn.riscv_const import UC_RISCV_REG_A0 as A,UC_RISCV_REG_PC as PC,UC_RISCV_REG_SP as SP,UC_RISCV_REG_RA as RA
def word(i):return struct.pack('<I',i)
def entry(seq,state):
    data=word(seq)
    return data+b'\xff'*20+word(state)+word(zlib.crc32(data,0xffffffff))
empty=b'\xff'*32
def boot(meta,cut=False):
    u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32)
    u.mem_map(0x4ff00000,0x100000);u.mem_map(0x4fc00000,0x100000)
    for base,blob in sections:u.mem_write(base,blob)
    # IDF 5.5.3 bootloader_state_t。otadata、factory、两个 OTA 槽和 app_count。
    ptr=0x4ff20000
    u.mem_write(ptr,struct.pack('<8I',0xc10000,8192,0x10000,0x600000,0xc20000,0x1e0000,0xe00000,0x1e0000))
    u.mem_write(ptr+152,word(2))
    def call(u,pc,size,name):
        a,b,c,d=[u.reg_read(A+i) for i in range(4)]
        ret=0
        if name=='bootloader_common_read_otadata':u.mem_write(b,b''.join(meta))
        elif name=='esp_rom_crc32_le':ret=zlib.crc32(u.mem_read(b,c),a)
        elif name=='bootloader_flash_erase_sector':
            assert a in (0xc10,0xc11)
            meta[a-0xc10]=empty
            if cut:u.emu_stop();return
        elif name=='bootloader_flash_write':
            assert a in (0xc10000,0xc11000) and c==32
            meta[(a-0xc10000)//4096]=bytes(u.mem_read(b,c))
        u.reg_write(A,ret);u.reg_write(PC,u.reg_read(RA))
    for fn in ('bootloader_common_read_otadata','esp_rom_crc32_le','esp_flash_encryption_enabled',
               'esp_rom_printf','esp_log_early_timestamp','bootloader_flash_erase_sector','bootloader_flash_write'):
        addr=sym[fn]
        if addr<0x4ff00000:u.mem_write(addr,word(0x8067))
        u.hook_add(UC_HOOK_CODE,call,user_data=fn,begin=addr,end=addr)
    u.reg_write(A,ptr);u.reg_write(SP,0x4ff90000);u.reg_write(RA,0x4ff90080)
    u.emu_start(sym['bootloader_utility_get_selected_boot_partition'],0x4ff90080,count=100000)
    if cut:return
    assert u.reg_read(PC)==0x4ff90080
    return u.reg_read(A)
if __name__=='__main__':
    with Path(sys.argv[1]).open('rb') as f:
        elf=ELFFile(f)
        sections=[(s['sh_addr'],s.data()) for s in elf.iter_sections() if s['sh_flags']&2 and s['sh_type']!='SHT_NOBITS']
        sym={s.name:s['st_value'] for s in elf.get_section_by_name('.symtab').iter_symbols() if s.name}
    factory=0xffffffff
    assert boot([empty,empty])==factory
    for seq in (1,2,3):
        prev=entry(seq-1,2) if seq>1 else empty
        old=(seq-2)%2 if seq>1 else factory
        new=(seq-1)%2
        i=new
        def fresh():
            data=[prev,prev];data[i]=entry(seq,0);return data
        m=fresh();assert boot(m)==new and m[i]==entry(seq,1)
        assert boot(m)==old and m[i]==entry(seq,4)
        assert boot(m)==old
        m=fresh();assert boot(m)==new
        # APP 通过检查后，IDF 确认动作所对应的 VALID 状态由夹具注入。
        m[i]=entry(seq,2);assert boot(m)==new and boot(m)==new
        m=fresh();m[i]=entry(seq,3);assert boot(m)==old
        m=fresh();m[i]=m[i][:-4]+b'\x12\x34\x56\x78';assert boot(m)==old
        m=fresh();boot(m,cut=True);assert m[i]==empty and boot(m)==old
        print('PASS {0} -> {1}: trial then reset, confirmed, invalid, CRC failure, interrupted metadata erase'.format(
          'factory' if old==factory else 'AB'[old],'AB'[new]))
    print('PASS bootloader ELF selection only. Flash, metadata and reset are simulated.')
