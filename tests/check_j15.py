"""从最终固件检查复合 USB、分区布局和回滚开关。只读构建产物。"""
# 把最终 ELF 的 USB 描述符与 BIN 和分区配置放在一起核对，防止只改了工程版本而遗漏接口。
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
def check_msos(bos, ms):
    """核对 BOS 长度及两个功能子集，防止拍照属性或 WinUSB 绑定落到错误接口。"""
    def registry_property(name, kind, value):
        # 属性名含 UTF-16LE 结尾空字符，长度按字节计。
        key = (name + '\0').encode('utf-16le')
        size = 10 + len(key) + len(value)
        return struct.pack('<4H', size, 4, kind, len(key)) + key + struct.pack('<H', len(value)) + value

    still = registry_property('UVC-EnableDependentStillPinCapture', 4, struct.pack('<I', 1))
    guid = registry_property('DeviceInterfaceGUIDs', 7, (GUID + '\0\0').encode('utf-16le'))
    uvc = struct.pack('<HHBBH', 8, 2, 0, 0, 92) + still
    winusb = struct.pack('<HHBBH', 8, 2, 2, 0, 160) + struct.pack('<HH8s8s', 20, 3, b'WINUSB', b'') + guid
    # BOS 与描述符集复用 Windows 版本号。总长超过 255 字节，需核对长度高字节。
    assert bos[:25] == bytes.fromhex('050f210001 1c100500 df60ddd88945c74c9cd2659d9e648a9f')
    assert bos[25:] == struct.pack('<IHBB', 0x06030000, len(ms), 0x21, 0)
    assert ms[:10] == struct.pack('<HHIH', 10, 0, 0x06030000, len(ms))
    assert ms[10:18] == struct.pack('<HHBBH', 8, 1, 0, 0, len(ms) - 10)
    assert ms[18:18+len(uvc)] == uvc, 'UVC interface 0 still pin'
    assert ms[18+len(uvc):] == winusb, 'WinUSB interface 2 and GUID'
    print('PASS MS OS 2.0 UVC still pin on interface 0, WinUSB and GUID on interface 2')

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
        # VS 新增 10 字节静态帧。尾部维护接口和两个 Bulk 端点保持原布局。
        assert config[2:5]==bytes([234,0,3]) and config[9:14]==bytes([8,11,0,2,14])
        assert len(config)==234 and config[-23:]==bytes.fromhex('0904020002ff0000000705020200020007058202000200')
        check_msos(bos, ms)
        assert all(elf.get_section_by_name('.symtab').get_symbol_by_name(n) for n in
                   ('vendord_open','j15_packet','esp_ota_write','esp_ota_set_boot_partition','esp_ota_mark_app_valid_cancel_rollback'))
        print('PASS UVC interfaces 0/1, WINUSB only on interface 2, HS Bulk OUT 02 / IN 82 and MS OS 2.0 GUID')
if __name__=='__main__':
    check_layout()
    check_usb()
    raw=(build/'function_ev_sc2336.bin').read_bytes()
    assert len(raw)<0x1e0000 and raw[12:14]==b'\x12\0' and hashlib.sha256(raw[:-32]).digest()==raw[-32:]
    print('PASS APP',len(raw),hashlib.sha256(raw).hexdigest())
