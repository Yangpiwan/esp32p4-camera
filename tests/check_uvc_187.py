"""核对 ED6325 的身份和启动、重开、系统页、SDK、采集证据。只读取本地文件，不接触设备。"""
from pathlib import Path
import hashlib
import json
import sys
from grid_metrics import usable

root = Path(__file__).resolve().parents[1]


def require(ok, label):
    if not ok:
        raise ValueError(label)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(base):
    """同一轮的原始报告按首次候选目录归档。使用文件名中的固件后缀区分版本。"""
    raw = base / "v183"
    build = base / "v187" / "dental"
    evidence = {}

    def read(path):
        evidence[path.relative_to(base).as_posix()] = sha(path)
        return path.read_text(encoding="utf-8-sig")

    def report(folder):
        r = json.loads(read(raw / folder / "report.json"))
        require(r["exit_code"] == 0, folder)
        if folder not in ("boot_prepare", "xu187"):
            require(r["restoration_verified"], folder+" restore")
        return r

    def phases(r):
        return {a["phase"]: a for a in r["events"]}

    def event(r, action):
        return next(a["data"] for a in r["events"] if a["action"] == action)

    app = build / "function_ev_sc2336.bin"
    elf = sha(app.with_suffix(".elf"))
    require(app.read_bytes()[176:208].hex() == elf, "ELF")
    require(sha(app) == sha(root/"flash_bin/function_ev_sc2336.bin") ==
            sha(root/"sdk/bin/01_Firmware/13_220D_UVC_v1.8.7.bin"), "BIN")
    require(sha(root/"sdk/uvc/SC2336.Uvc.dll") == sha(raw/"library3/SC2336.Uvc.dll"), "DLL")
    board = read(raw/"board_final.txt")
    require("speed=3 version=sc2336-j15-v1.8.7-dental state=0" in board and elf.upper() in board, "board identity")
    log = read(base/"upgrade187.txt")
    require(sha(app).upper() in log and "ACCEPT sc2336-j15-v1.8.7-dental" in log, "J15")
    require(log.index("trial_before_stream") < log.index("USB 1920x1080 MJPEG"), "boot order")
    trial = next(json.loads(line) for line in log.splitlines() if "trial_before_stream" in line)
    prep = phases(report("boot_prepare"))
    require(prep["color_to_mono"]["previous_saturation"] == 137 and
            prep["prepared"]["saturation"] == 0 and not prep["prepared"]["automatic"] and
            prep["prepared"]["exposure"] == -9 and prep["prepared"]["gain"] == 41, "preparation")
    require(prep["prepare_pending"]["profile_bits"] & 8 and prep["prepare_commit"]["profile_bits"] == 100, "NVS")
    after = phases(report("boot_verify"))
    for r in (trial, after["after_reboot"]):
        require(r["saturation"] == 137 and r["automatic"] and r["color"] and r["profile_bits"] == 100, "restart")
    require(after["restored"]["saturation"] == 128 and after["restored"]["automatic"], "restored")
    streams = phases(report("stream187"))
    for key in ("first", "reopen"):
        r = streams[key]
        require(r["automatic"] and r["frames"] >= 25 and not r["rejected"], key)
    require(not streams["manual_live"]["automatic"] and streams["manual_live"]["exposure"] == -9, "manual")
    pages = report("pages187")["checks"]
    require(len(pages) == 6 and all(r["ae_held"] and r["awb_held"] and r["low_light_after"]
                                    and not r["mismatches"] for r in pages.values()), "system pages")
    for name in ("pages182", "stream182"):
        old = json.loads(read(raw/name/"report.json"))
        require(old["exit_code"] == 3 and old["restoration_verified"], "old behavior")
    color = event(report("color187"), "new_sdk")
    require((color["memory"],color["before"],color["after"]) == (137,0,137), "color")
    sdk = report("sdk187")
    require(sdk["pages"] and event(sdk,"stream")["rejected"] == 0, "SDK")
    xu = event(report("xu187"), "initial_xu")
    require(xu["temperature_status"] == "Valid" and 0 <= xu["celsius"] <= 100, "temperature")
    controls = report("trial187")
    require(len(controls["passed_cases"]) == 14 and not controls["reception"]["session_rejected"], "controls")
    soak = event(report("soak187"), "soak")
    require(soak["seconds"] >= 60 and soak["fps"] > 29 and soak["rejected"] == 0, "stream health")
    report("image187")
    data = json.loads(read(raw/"iq/measure187_186_exp185.json"))["runs"]
    groups = next(v for k,v in data.items() if Path(k).name == "image187")
    frames = [f for g in groups.values() for f in g["frames"]]
    require(len(frames) == len(set(f["sha256"] for f in frames)) == 60, "60 unique frames")
    for f in frames:
        require(sha(raw/"image187"/f["file"]) == f["sha256"], f["file"])
    windows = sum(g["persistent"]["eligible_windows"] for g in groups.values())
    hits = sum(g["persistent"]["windows_ge5"] for g in groups.values())
    require(windows > 0 and hits == 0, "persistent grid in observed regions")
    final = json.loads(read(raw/"final.json"))
    before = json.loads(read(raw/"initial.json"))
    require("ED6325" in final["parent"] and final["Exposure"]["auto"] and final["Saturation"]["value"] == 128, "defaults")
    for k in before:
        if k not in ("time","temp","Gain","Exposure","readings","wb_counts","ae_counts"):
            require(before[k] == final[k], "restore "+k)
    return dict(firmware="sc2336-j15-v1.8.7-dental", device=final["parent"], sha256=sha(app), elf=elf,
                before_stream=trial, restart="J15 software reboot. No physical power cycle.",
                streams=streams, pages=pages, color=color, telemetry=xu, controls=controls["passed_cases"],
                soak=soak, grid=dict(frames=len(frames), eligible_windows=windows, persistent_ge5=hits,
                full_field_eligible=sum(usable(f) for f in frames), max_span96=max(f["span96"] for f in frames),
                max_cluster48=max(f["cluster48"] for f in frames), scope="Scene only. No flat-field or VITA acceptance."),
                evidence_sha256=evidence)


if __name__ == "__main__":
    result = verify(Path(sys.argv[1]).resolve())
    print(json.dumps(result,ensure_ascii=False,indent=2))
