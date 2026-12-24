"""只读取本目录的 IDF 构建结果。在 Unicorn 里执行板端控制代码，禁止枚举 USB 或串口。"""
# 第一个参数指定测试产物目录。后续 ELF 用例复用其中的 offline.json，应先在本次构建下重新生成。
from pathlib import Path
import hashlib, json, re, struct, subprocess, sys
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32
from unicorn.riscv_const import UC_RISCV_REG_SP, UC_RISCV_REG_RA, UC_RISCV_REG_A0, UC_RISCV_REG_PC, UC_RISCV_REG_MSTATUS

root = Path(__file__).resolve().parents[1]
build = root/'build'
dest = Path(sys.argv[1]).resolve() if len(sys.argv)>1 else build/'offline'
dest.mkdir(parents=True,exist_ok=True)
config = build/'esp-idf/espressif__esp_ipa/esp_video_ipa_config.c'
vendor = root/'managed_components/espressif__esp_cam_sensor/sensors/sc2336/cfg/sc2336_default_p4_eco5.json'
# 可传入已经逐字节校验的归档，与实际应用和生成的 C 表逐一对应。
artifacts = Path(sys.argv[2]).resolve() if len(sys.argv)>2 else build
cfg=root/"cfg/active.json"
if artifacts!=build:
    cfg,=artifacts.glob("sc2336_*.json")
    config=artifacts/"esp_video_ipa_config.c"
payload=json.loads(cfg.read_text(encoding='utf8'))['SC2336']
version=(artifacts/'function_ev_sc2336.bin').read_bytes()[48:80].split(b'\0')[0].decode()
target=payload['agc']['luma_adjust']
cc = json.loads((build/'project_description.json').read_text(encoding='utf8'))['c_compiler']
abi = [cc,'-march=rv32imafc_zicsr_zifencei','-mabi=ilp32f','-O2','-ffreestanding','-fno-builtin','-fno-pic','-msmall-data-limit=0',
       '-Wall','-Wextra','-Werror','-mno-relax','-nostdlib','-static','-ffunction-sections','-fdata-sections',
       '-Wl,--gc-sections,-Ttext=0x10000,-e,main', '-Imain','main/camera_iq.c']

def require(test, message):
    if not test: raise RuntimeError(message)

def execute(name, args, want_table=False):
    output=dest/(name+'.elf')
    subprocess.run(abi+args+['-lgcc','-o',str(output)],check=True,cwd=root)
    u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32)
    u.mem_map(0,0x200000)
    with output.open('rb') as f:
        elf=ELFFile(f)
        for seg in elf.iter_segments():
            if seg['p_type']=='PT_LOAD': u.mem_write(seg['p_vaddr'],seg.data())
        u.reg_write(UC_RISCV_REG_MSTATUS,0x6000)  # 启用浮点上下文
        u.reg_write(UC_RISCV_REG_SP,0x1fff00)
        u.reg_write(UC_RISCV_REG_RA,0x1ffff0)
        try:
            u.emu_start(elf.header['e_entry'],0x1ffff0,count=70000000)
        except Exception:
            pc=u.reg_read(UC_RISCV_REG_PC)
            print('Exception PC',hex(pc),bytes(u.mem_read(pc,8)).hex(),flush=True)
            raise
        require(u.reg_read(UC_RISCV_REG_PC)==0x1ffff0,name+' did not return')
        require(u.reg_read(UC_RISCV_REG_A0)==0, f"{name} failed at test line {u.reg_read(UC_RISCV_REG_A0)}")
        print('PASS RV32IMAFC',name)
        if want_table:
            entries=elf.get_section_by_name('.symtab').get_symbol_by_name('samples')[0]
            data=u.mem_read(entries['st_value'],entries['st_size'])
            return list(struct.iter_unpack('<iiii',data))

def read_symbol(elf,name):
    sym=elf.get_section_by_name('.symtab').get_symbol_by_name(name)[0]
    section=elf.get_section(sym['st_shndx'])
    offset=sym['st_value']-section['sh_addr']
    return section.data()[offset:offset+sym['st_size']]

def descriptors():
    revision=re.match(r'sc2336-j15-v(\d+)\.(\d+)\.(\d+)',version)
    require(revision is not None,'Unexpected firmware revision '+version)
    rev=tuple(map(int,revision.groups()))
    with (artifacts/'function_ev_sc2336.elf').open('rb') as f:
        elf=ELFFile(f)
        desc=read_symbol(elf,'desc_fs_configuration')
        device=read_symbol(elf,'desc_device')
        spec=read_symbol(elf,'spec')
        # 旧归档没有拍照属性。新固件还须检查 Windows 读取的两个功能子集。
        if rev >= (1,9,10):
            from check_j15 import check_msos
            require(int.from_bytes(device[2:4], 'little') >= 0x0210, 'BOS requires USB 2.1 or later')
            check_msos(read_symbol(elf, 'j15_bos'), read_symbol(elf, 'j15_msos'))
    def u16(d,i): return int.from_bytes(d[i:i+2],'little')
    require(u16(desc,2)==len(desc) and desc[4]==3,'USB configuration length')
    units=[]; i=0
    while i<len(desc):
        require(desc[i]>=2 and i+desc[i]<=len(desc),'USB element length')
        units.append(desc[i:i+desc[i]]); i+=desc[i]
    _,iad,vc,head,ct,pu,xu,ot,interrupt,cs_ep,vs,stream,mjpg,frame,color,*still,ep,vendor,up_out,up_in=units
    require(iad[2:5]==bytes([0,2,14]) and vc[2:7]==bytes([0,0,1,14,1]) and vs[2:7]==bytes([1,0,1,14,2]),'interface topology')
    require(u16(head,3)==0x0110 and u16(head,5)==sum(map(len,units[3:8])) and head[12]==1,'VC length')
    # 1.7.7 增加 AE 优先、绝对缩放、双轴和翻转；旧镜像仍按原位图核对。
    expanded=rev>=(1,7,7)
    expected_ct=bytes.fromhex('03 0e 2a 00' if expanded else '03 0a 00 00')
    require(ct[1:6]==bytes([36,2,1,1,2]) and ct[14:]==expected_ct,'CT controls '+version)
    require(pu==bytes.fromhex('0c240503010000027f170000'),'PU controls')
    # 1.8.2 在同一 GUID 增加 XU7 通知完成数，旧版六项的长度和位序保持不变。
    count=8 if rev>=(1,8,6) else 7 if rev>=(1,8,2) else 6
    expected_xu=bytes.fromhex('1a240604807ca429f3e6b14e9a8215c598fe3541')+bytes([count,1,3,1,(1<<count)-1,0])
    require(xu==expected_xu,f'Extension GUID and {count} selectors')
    require(interrupt==bytes.fromhex('07058303100006') and cs_ep==bytes.fromhex('0525031000'),'VC notifications')
    # 从 1.9.10 起，静态图与视频共用 0x81。旧归档继续按当时的描述符核对。
    if rev >= (1,9,10):
        require(stream[9:12]==bytes([2,1,0]), 'UVC hardware shutter Method 2')
        require(still==[bytes.fromhex('0a 24 03 81 01 80 07 38 04 00')] and ep[2]==0x81,
                'VS still image 1920x1080 on video endpoint')
    else:
        require(not still, 'unexpected still image descriptor in older firmware')
        if rev >= (1,9,7): require(stream[9:12]==bytes([1,1,0]), 'UVC hardware shutter Method 1')
    require(ot[1:8]==bytes.fromhex('24030201010004') and stream[8]==2 and stream[6]==ep[2] and ep[3]==2 and u16(ep,4)==512,'OT link or USB HS')
    vs_bytes=sum(map(len,(stream,mjpg,frame,color,*still)))
    require(u16(stream,4)==vs_bytes and mjpg[2]==6 and frame[2]==7 and color[2]==0x0d,'VS MJPEG')
    require((u16(frame,5),u16(frame,7),int.from_bytes(frame[21:25],'little'))==(1920,1080,333333),'stream mode')
    codes=list(struct.iter_unpack('<BBBxiiii',spec))
    require([q[:3] for q in codes]==[(3,2,2),(3,3,2),(3,7,2),(3,8,2),(3,10,2),(3,11,1),(1,4,4),(1,2,1),(3,6,2),(3,9,2),(3,4,2)],'UVC specs differ from descriptors')
    print('PASS Firmware ELF UVC 1.1, CT1->PU3->XU4->OT2,',17 if expanded else 13,
          f'standard selectors, {count} extensions, status IN, MJPEG 1920x1080 333333 x 100ns')
    return dict(spec=codes,usb=desc.hex(),device=device.hex(),expanded_ct=expanded)

def includes():
    # 从实际编译命令复用 SDK 的类型、结构和配置。保留 RV32IMAFC 硬浮点，去掉专用硬件指令。
    db=json.loads((build/'compile_commands.json').read_text(encoding='utf8'))
    cmd=next(x['command'] for x in db if x['file'].endswith('sc2336_isp_pipeline.c'))
    flags=[x for x in cmd.split() if x.startswith(('-I','-D')) and '\"' not in x]
    flags=[f for f in flags if not f.startswith('-DIQ_ORAL')]
    if version.endswith(('-dental','-detail')): flags+=['-DIQ_ORAL=1']
    flags+=['-DEXPECT_TARGET='+str(target['target']),'-DEXPECT_HIGH='+str(target['target_high']),'-DEXPECT_LOW='+str(target['target_low'])]
    return flags+['-Ibuild','-Icomponents/espressif__usb_device_uvc/compat','-I'+str(dest),'-Wno-unused-variable',
                  '-Wno-unused-function','-Wno-unused-parameter','-Wno-missing-field-initializers']

def main():
    execute('iq_test',['tests/iq_test.c'])
    result=descriptors()
    pipeline=(build/'sc2336_isp_pipeline.c').read_text(encoding='utf8')
    prefix=pipeline.split('static esp_err_t isp_pipeline_set_statistics_window(')[0]
    require('static _lock_t s_isp_lock;' in prefix and len(prefix)<6000,'Unexpected pipeline header')
    (dest/'pipeline_types.h').write_text(prefix,encoding='utf8')
    require('cfg/active.json' in config.read_text(encoding='utf8'),'wrong cfg variant')
    # IDF 生成器中的索引为 int，ARRAY_SIZE 返回 size_t。仅对该官方文件沿用其编译选项。
    table=dest/'eco5.o'
    subprocess.run(abi[:abi.index('-Wl,--gc-sections,-Ttext=0x10000,-e,main')]+includes()+
                   ['-Wno-sign-compare','-c',str(config),'-o',str(table)],cwd=root,check=True)
    rows=execute('uvc_pipeline',includes()+[str(table),'tests/uvc_pipeline.c'],True)
    # 在输出目录用 SDK 的相同生成器验证一组改变的参数，不动工程原件。
    variant=json.loads(vendor.read_text(encoding='utf8'))
    camera=variant['SC2336']
    for item in camera['aen']['sharpen']: item['param']['h_coeff']=1.875
    for item in camera['aen']['contrast']+camera['acc']['saturation']: item['value']+=8
    camera['awb']['blue_gain_scale']=1.05
    camera['agc']['luma_adjust'].update(target_low=58,target_high=68,target=61)
    (dest/'eco5_B.json').write_text(json.dumps(variant),encoding='utf8')
    tool=root/'managed_components/espressif__esp_ipa/tools/config/esp_ipa_config.py'
    subprocess.run([sys.executable,'-B',str(tool),'-i','eco5_B.json','-o','profile_B.c','-v','1'],cwd=dest,check=True)
    second=dest/'eco5_B.o'
    subprocess.run(abi[:abi.index('-Wl,--gc-sections,-Ttext=0x10000,-e,main')]+includes()+
                   ['-Wno-sign-compare','-c',str(dest/'profile_B.c'),'-o',str(second)],cwd=root,check=True)
    execute('cfg_B',includes()+['-DTEST_EDITED_CFG',str(second),'tests/uvc_pipeline.c'])
    print('PASS ECO5 alternate config B at neutral: H 1.875, contrast 140, sat 136, WB blue 1.05, AGC target 61 (config only)')
    result['scene']=version
    print('PASS 3 x 101 RGB checks in ISP control simulator',version)
    result['samples']=rows
    result['firmware_sha256']=hashlib.sha256((artifacts/'function_ev_sc2336.bin').read_bytes()).hexdigest()
    result['cfg_sha256']=hashlib.sha256(cfg.read_bytes()).hexdigest()
    require(len(rows)==4*256+75+329+361+500+193,'missing samples')
    for j,(e,s,n,lo,hi,step,default) in enumerate(result['spec'][:5]+result['spec'][6:7]+result['spec'][8:]):
        series=[r for r in rows if r[0]==[0,1,2,3,4,6,8,9,10][j]]
        require([r[1] for r in series]==list(range(lo,hi+1,step)),f'incomplete {j}')
        if j==6:
            require(all(r[2]==(r[1]//100)%360 for r in series),'hue angle wrap')
        else: require(all(a[2]<=b[2] for a,b in zip(series,series[1:])) and series[0][2]<series[-1][2],f'non-monotonic {j}')
        if j==4: require(all(a[3]>b[3] for a,b in zip(series,series[1:])),'WB blue')
        print('LUT',j,len(series),'lo/mid/hi',series[0], next(r for r in series if r[1]==default),series[-1])
    record=json.dumps(result,separators=(',',':'))
    (dest/'offline.json').write_text(record,encoding='utf8')
    template=(root/'tests/simulator.template.html').read_text(encoding='utf8')
    require(template.count('__RESULT__')==1,'simulator requires one result table')
    (dest/'SC2336_IQ3.html').write_text(template.replace('__RESULT__',record),encoding='utf8')
    print('PASS',len(rows),'USB commands. Driver, USB transport and pixel effects simulated. No hardware.')
if __name__=='__main__': main()
