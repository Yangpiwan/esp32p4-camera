"""按输入、生成表、APP 身份、分区和 ELF 逐项核对，离线归档，不写设备。"""
import hashlib
import pathlib
import shutil
import subprocess
import sys
import tempfile

from scenes import ROOT, SCENES

def main(name, output):
    build=ROOT/"build"
    source=ROOT/"cfg"/("sc2336_"+SCENES[name]+".json")
    generated=build/"esp-idf/espressif__esp_ipa/esp_video_ipa_config.c"
    source50=source.read_bytes()
    active=(ROOT/"cfg/active.json").read_bytes().rstrip(b'\n')+b'\n'
    sixty=active==source50.replace(b'"ac_freq": 50',b'"ac_freq": 60')
    if source50!=active and not sixty:
        raise ValueError("Wrong IPA input")
    with tempfile.TemporaryDirectory() as temp:
        check=pathlib.Path(temp)/generated.name
        tool=ROOT/"managed_components/espressif__esp_ipa/tools/config/esp_ipa_config.py"
        subprocess.run([sys.executable,"-B",str(tool),"-i",(ROOT/"cfg/active.json").as_posix(),"-o",str(check),"-v","1"], check=True)
        if check.read_text(encoding="utf8")!=generated.read_text(encoding="utf8"):
            raise ValueError("IPA C source differs from requested profile")
    app=build/"function_ev_sc2336.bin"
    elf=app.with_suffix(".elf")
    blob=app.read_bytes()
    version=blob[48:80].split(b"\0")[0].decode()
    # 和 tools/scene.cmake 的两个出厂工频版本逐一对应。用输入配置选预期版本，避免错配的 BIN 进入归档。
    expected = ("sc2336-j15-v1.9.15f60-" if sixty else "sc2336-j15-v1.9.15-") + name
    if version != expected or ("iq_"+name).encode()+b"\0" not in blob:
        raise ValueError("Unexpected scene ID or NVS key")
    if hashlib.sha256(elf.read_bytes()).digest()!=blob[176:208]:
        raise ValueError("Wrong ELF")
    subprocess.run([sys.executable,str(ROOT/"tests/check_j15.py")],check=True)
    folder=pathlib.Path(output)/name
    folder.mkdir(parents=True,exist_ok=True)
    for f in (app,elf,source,generated,build/"partition_table/partition-table.bin",build/"bootloader/bootloader.bin"):
        shutil.copy2(f,folder/f.name)
    (folder/source.name).write_bytes(active)
    print("PASS scene",version,hashlib.sha256(generated.read_bytes()).hexdigest())

if __name__=="__main__":
    main(*sys.argv[1:])
