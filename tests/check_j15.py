"""从最终固件检查复合 USB、分区布局和回滚开关。只读构建产物。"""
import struct,hashlib
from pathlib import Path
from elftools.elf.elffile import ELFFile
root=Path(__file__).resolve().parents[1]
build=root/'build'
GUID='{102E27E4-B896-45E9-A2FD-62521C04B809}'
def check_layout():
    parts={}
    blob=(build/'partition_table/partition-table.bin').read_bytes()
    for pos in range(0,len(blob),32):
        magic,ty,sub,off,size,n,_=struct.unpack_from('<HBBII16sI',blob,pos)
        if magic!=0x50aa:break
        parts[n.split(b'\0')[0].decode()]=(ty,sub,off,size)
    assert [parts[k][2:] for k in ('nvs','phy_init','factory','storage','test')]==[
        (0xa000,0x5000),(0xf000,0x1000),(0x10000,0x600000),(0x610000,0x400000),(0xa10000,0x200000)]
    assert parts['otadata']==(1,0,0xc10000,8192)
    assert parts['ota_0']==(0,16,0xc20000,0x1e0000)
    assert parts['ota_1']==(0,17,0xe00000,0x1e0000)
    end=0xa000
    for _,_,off,size in sorted(parts.values(),key=lambda v:v[2]):
        assert off>=end
        end=off+size
    assert end<=16*1024*1024
    for name in ['config/sdkconfig.h','bootloader/config/sdkconfig.h']:
        assert '#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1' in (build/name).read_text('utf8'),name
    print('PASS original 5 partitions preserved, 16 MiB, A/B + otadata, rollback enabled in APP and bootloader')
def check_usb():
    with (build/'function_ev_sc2336.elf').open('rb') as f:
        elf=ELFFile(f)
        def data(name):
            s=elf.get_section_by_name('.symtab').get_symbol_by_name(name)[0]
            section=elf.get_section(s['st_shndx'])
            start=s['st_value']-section['sh_addr']
            return section.data()[start:start+s['st_size']]
        dev,config,bos,ms=[data(n) for n in ('desc_device','desc_fs_configuration','j15_bos','j15_msos')]
        assert dev[2:7]==bytes.fromhex('1002ef0201') and dev[12:14]==bytes([5,1])
        assert config[2:5]==bytes([224,0,3]) and config[9:14]==bytes([8,11,0,2,14])
        assert len(config)==224 and config[-23:]==bytes.fromhex('0904020002ff0000000705020200020007058202000200')
        assert len(bos)==33 and bos[-4:]==bytes.fromhex('b2002100')
        assert len(ms)==178 and ms[8:10]==bytes([178,0]) and ms[14]==0 and ms[16]==168
        assert ms[22]==2 and ms[24]==160 and ms[30:38]==b'WINUSB\0\0' and ms[46:54]==bytes.fromhex('8400040007002a00')
        assert ms[54:96].decode('utf-16le')=='DeviceInterfaceGUIDs\0'
        assert ms[96:98]==bytes([80,0]) and ms[98:].decode('utf-16le')==GUID+'\0\0'
        assert all(elf.get_section_by_name('.symtab').get_symbol_by_name(n) for n in
                   ('vendord_open','j15_packet','esp_ota_write','esp_ota_set_boot_partition','esp_ota_mark_app_valid_cancel_rollback'))
        print('PASS UVC interfaces 0/1, WINUSB only on interface 2, HS Bulk OUT 02 / IN 82 and MS OS 2.0 GUID')
if __name__=='__main__':
    check_layout()
    check_usb()
    raw=(build/'function_ev_sc2336.bin').read_bytes()
    assert len(raw)<0x1e0000 and raw[12:14]==b'\x12\0' and hashlib.sha256(raw[:-32]).digest()==raw[-32:]
    print('PASS APP',len(raw),hashlib.sha256(raw).hexdigest())
