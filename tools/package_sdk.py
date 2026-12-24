"""生成完整 SDK 和兼容原 Windows 路径的跨平台上位机开发包。按清单核对每个文件，拒绝原版 AMCAP、旧包覆盖和过期固件。"""
from pathlib import Path
import hashlib
import json
import sys
import zipfile

root=Path(__file__).resolve().parents[1]

def digest(data):
    return hashlib.sha256(data).hexdigest()

def pack(output,entries):
    manifest={}
    with zipfile.ZipFile(output,"x",zipfile.ZIP_DEFLATED,compresslevel=5) as z:
        for name,src in sorted(entries.items()):
            if name in manifest or src.name.lower().startswith("amcap") or src.is_symlink():
                raise ValueError(name)
            data=src.read_bytes()
            z.writestr(name,data)
            manifest[name]=digest(data)
        z.writestr("SHA256SUMS.txt","".join(value+"  "+key+"\n" for key,value in manifest.items()).encode())
    with zipfile.ZipFile(output) as z:
        for name,want in manifest.items():
            if digest(z.read(name))!=want:raise ValueError(name)
        if len(z.namelist())!=len(manifest)+1:raise ValueError("unexpected contents")
    print("PASS",output.name,len(manifest),output.stat().st_size,digest(output.read_bytes()))

def main(out):
    # 完整 SDK 还需要经核对的主机库和应用镜像。编译用源码包不附带这些文件。
    if not (root/"CURRENT_VERSION.json").is_file():
        raise SystemExit("完整 SDK 请在带 CURRENT_VERSION.json 和配套主机库的固定工程中生成。")
    metadata=json.loads((root/"CURRENT_VERSION.json").read_bytes())
    for row in metadata["artifacts"]:
        if digest((root/row["file"]).read_bytes())!=row["sha256"]:raise ValueError(row["file"])
    app=(root/"flash_bin/function_ev_sc2336.bin").read_bytes()
    if app!=(root/metadata["image"]).read_bytes() or app[48:80].split(b"\0")[0].decode()!=metadata["firmware"]:
        raise ValueError("Firmware version or copy mismatch")
    native={row["file"] for row in metadata["artifacts"] if row["file"].startswith("sdk/windows/")}
    for needed in ("03_Include/SC2336_Camera.h","02_Dll/x86/SC2336_Camera.dll","02_Dll/x64/SC2336_Camera.dll",
                   "04_Lib/x86/SC2336_Camera.lib","04_Lib/x64/SC2336_Camera.lib","06_通信协议/UVC.md",
                   "09_跨平台/Linux/aarch64/libSC2336_Camera.so","09_跨平台/Linux/x86_64/libSC2336_Camera.so",
                   "09_跨平台/macOS/arm64/libSC2336_Camera.a","09_跨平台/macOS/x86_64/libSC2336_Camera.a",
                   "09_跨平台/Android/arm64-v8a/libSC2336_Camera.a","09_跨平台/Android/x86_64/libSC2336_Camera.a"):
        if "sdk/windows/"+needed not in native: raise ValueError("Missing host file "+needed)
    if (root/"sdk/windows/06_通信协议/UVC.md").read_bytes()!=(root/"sdk/protocol/UVC.md").read_bytes():
        raise ValueError("Host protocol copy out of date")
    full={}
    for folder in ("main","tools","cfg","components","managed_components","pc_tools","tests","sdk","docs","flash_bin",".vscode"):
        for f in (root/folder).rglob("*"):
            rel=f.relative_to(root).as_posix()
            if (not f.is_file() or "__pycache__" in f.parts or ".git" in f.parts or
                rel.startswith(("pc_tools/Studio/bin/","sdk/host/","sdk/ui/","sdk/bin/02_PC/","sdk/uvc/bin/"))
                or f.name.lower().startswith("amcap") or f.suffix in (".pyc",".cmd")):continue
            # 本地构建树、临时文件不进入交付。两个包只从相同受校验的主机清单取文件。
            if rel.startswith("sdk/windows/") and rel not in native: continue
            full["SC2336_SDK/"+rel]=f
    # 交付相对路径的编辑配置和根目录中文导读，避免复制到别处后又跳回旧工程。
    for guide in root.glob("*.md"):
        if guide.name not in ("DevLog.md", "Handoff.md"):full["SC2336_SDK/"+guide.name]=guide
    for name in (".clangd","CMakeLists.txt","CURRENT_VERSION.json","README.md","README_Classic.md","README_Firmware.md",
                 "dependencies.lock","sdkconfig","sdkconfig.defaults","partitions_j15.csv","partitions_factory.csv",
                 "P4-FunctionEV-SC2336.code-workspace"):
        full["SC2336_SDK/"+name]=root/name
    small={"SC2336_UVC/"+x.name:x for x in (root/"sdk/uvc").iterdir()
           if x.is_file() and x.suffix in (".dll",".cs",".md",".ps1")}
    small["SC2336_UVC/UVC.md"]=root/"sdk/protocol/UVC.md"
    if "SC2336_UVC/SC2336.Uvc.dll" not in small: raise ValueError("UVC library missing")
    for name in native:
        if "SC2336_SDK/"+name not in full:raise ValueError("Host SDK file excluded "+name)
        small["SC2336_Windows/"+name[len("sdk/windows/"):]]=root/name
    out.mkdir(parents=True,exist_ok=True)
    if any((out/metadata[k]).exists() for k in ("windows","package")):raise FileExistsError("Use a new folder")
    pack(out/metadata["windows"],small)
    pack(out/metadata["package"],full)

if __name__=="__main__":main(Path(sys.argv[1]))

