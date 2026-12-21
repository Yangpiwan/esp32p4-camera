"""复用工程编译选项和 RISC-V 模拟器。增量测试镜像只在临时内存运行，不生成可烧录 APP。
优先执行最终 ELF 中已链接的 SDK 入口，链接器清理的未调用接口从同源测试对象补入。
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import shlex
import shutil
import struct
import subprocess
import tempfile

from elftools.elf.elffile import ELFFile
from unicorn import UC_HOOK_CODE
from unicorn.riscv_const import UC_RISCV_REG_A0 as A0, UC_RISCV_REG_PC as PC, UC_RISCV_REG_RA as RA

SDK = Path(__file__).resolve().parents[1]
ROOT = SDK.parents[1]
BASE = 0x40300000
OUT = 0x290000


def require(ok, note):
    if not ok:
        raise RuntimeError(note)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compile_sdk(build, work, sim):
    """用 camera_iq.c 对应的 IDF 参数单独编译，无需重配工程。"""
    commands = json.loads((build / "compile_commands.json").read_bytes())
    cmd = next(x["command"] for x in commands if Path(x["file"]).name == "camera_iq.c")
    prefix = cmd.split(" -o ", 1)[0]
    require(prefix != cmd and "IQ_ORAL" in prefix, "Expected an ESP-IDF dental compile command")
    flags = [x for x in prefix.split() if x.startswith(("-march=", "-mabi="))]
    gcc = prefix.split(" -", 1)[0].strip('"')
    env = dict(os.environ, TMP=str(work), TEMP=str(work), TMPDIR=str(work))
    objects, undefs = [], set()
    for src in [SDK / "sc2336_p4.c", SDK / "examples/board_controls.c"]:
        obj = work / (src.stem + ".o")
        rest = ["-Werror", "-I" + str(SDK), "-c", str(src), "-o", str(obj)]
        args = (prefix + " " + subprocess.list2cmdline(rest)) if os.name == "nt" else shlex.split(prefix) + rest
        subprocess.run(args, cwd=work, check=True, env=env)
        objects.append(str(obj))
        with obj.open("rb") as f:
            syms = ELFFile(f).get_section_by_name(".symtab").iter_symbols()
            undefs.update(s.name for s in syms if s.name and s["st_shndx"] == "SHN_UNDEF"
                          and not s.name.startswith("sc2336_p4_"))
    address = sim["address"]
    defs = ["-Wl,--defsym=" + name + "=" + hex(address[name]) for name in sorted(undefs)]
    test = work / "sdk_simulation_only.elf"
    subprocess.run([gcc, *flags, "-nostdlib", "-Wl,-Ttext=" + hex(BASE),
                    "-Wl,-e,sc2336_p4_get", *defs, *objects, "-o", str(test)],
                   cwd=work, env=env, check=True)
    u = sim["u"]
    u.mem_map(BASE, 0x100000)
    linked = sorted(k for k in address if k.startswith("sc2336_p4_"))
    print("SDK already linked in APP:", linked)
    with test.open("rb") as f:
        elf = ELFFile(f)
        for section in elf.iter_sections():
            if section["sh_flags"] & 2 and section["sh_type"] != "SHT_NOBITS":
                u.mem_write(section["sh_addr"], section.data())
        for sym in elf.get_section_by_name(".symtab").iter_symbols():
            if sym.name.startswith(("sc2336_p4_", "example_")):
                address.setdefault(sym.name, sym["st_value"])
    print("PASS SDK and C examples compiled with -Werror. Supplementary test ELF SHA256", digest(test))


def exercise(sim):
    """调用真实固件的控制与量程表。传感器、CCM 硬件、锁、存储和遥测快照由测试代替。"""
    run, read, write = sim["run"], sim["read"], sim["write"]
    addr, u, calls = sim["address"], sim["u"], sim["calls"]
    mock = dict(temp=0, power=[0] * 16, flags=0)

    def service(machine, pc, size, name):
        a, b, c = [machine.reg_read(A0 + i) for i in range(3)]
        value = 0
        if name == "memcmp":
            value = int(machine.mem_read(a, c) != machine.mem_read(b, c))
        elif name == "chip_temperature_health":
            value = mock["temp"]
        elif name == "power_read":
            machine.mem_write(b, struct.pack("<16I", *mock["power"]))
        elif name == "profile_flags":
            value = mock["flags"]
        machine.reg_write(A0, value)
        machine.reg_write(PC, machine.reg_read(RA))

    for name in ("memcmp", "esp_isp_ccm_configure", "esp_isp_ccm_enable", "esp_isp_ccm_disable",
                 "chip_temperature_health", "power_read", "profile_flags"):
        pc = addr[name]
        if 0x4fc00000 <= pc < 0x4fd00000:
            write(pc, 0x00008067)
        u.hook_add(UC_HOOK_CODE, service, user_data=name, begin=pc, end=pc)

    def api(name, *args, expected=0):
        rc = run("sc2336_p4_" + name, *(n & 0xffffffff for n in args))
        require(rc == expected, (name, args, rc, expected))

    def current(index):
        api("get", index, OUT)
        return read(OUT, "i")[0]

    api("get", 0, OUT, expected=1)
    api("restore", expected=1)
    run("j15_usb_ready")
    spec = sim["lut"]["spec"]
    require(len(spec) == 11, "Unexpected control count")
    for i, (_, _, _, low, high, step, default) in enumerate(spec):
        api("range", i, OUT)
        require(read(OUT, "4i") == (low, high, step, default), ("range", i))
        api("set", i, low - 1, expected=3)
        api("set", i, high + 1, expected=3)
        if step > 1:
            api("set", i, low + 1, expected=3)
    api("set", 0, 65536, expected=3)
    api("set", 11, 0, expected=4)
    api("get", -1, OUT, expected=4)
    api("get", 0, 0, expected=4)
    require(current(3) == 52 and read(addr["j15_read_sharp"], "B")[0] == 0, "Spoofed host proof")
    api("set", 6, 50, expected=2)
    api("set", 10, 12)
    require(current(7)==1 and current(10)==12,"gain takes manual control")
    require(run("example_exposure_10ms") == 0 and current(6) == 100 and current(10) == 4, "AE manual")
    require(run("example_manual_white_balance", 5700) == 0, "manual WB")
    for i, (_, _, _, low, high, _, default) in enumerate(spec):
        if i in (5, 7):
            continue
        for value in (low, high, default):
            api("set", i, value)
            require(current(i) == value, ("control", i, value))
    api("color", 0, 0)
    require(current(2) == 0, "disable color")
    api("color", 1, 166)
    require(current(2) == 166, "restore saturation")
    api("color", 0, 0)
    api("color", 1, 0)
    require(current(2) == 166, "board keeps last nonzero saturation")
    api("shadow", 1, 0)
    require(current(9) == 120, "enable shadow")
    api("shadow", 0, 93)
    require(current(9) == 93, "restore gamma")
    api("set_rgb", 0, expected=4)
    u.mem_write(OUT, bytes((101, 0, 0)))
    api("set_rgb", OUT, expected=3)
    u.mem_write(OUT, bytes((0, 50, 100)))
    api("set_rgb", OUT)
    api("get_rgb", OUT)
    require(read(OUT, "3B") == (0, 50, 100), "RGB")
    api("set", 5, 1)
    api("set", 4, 5000, expected=2)
    api("set_rgb", OUT, expected=2)
    u.mem_write(OUT, bytes((50, 50, 50)))
    api("set_rgb", OUT)
    api("restore")
    require(all(current(i) == row[-1] for i, row in enumerate(spec) if i not in (6, 10)), "restore")
    require(calls["profile_begin_edit"] == calls["profile_end_edit"], "unbalanced profile lock")
    for flags, saved in [(4, 0), (68, 1), (76, 0), (84, 0)]:
        mock["flags"] = flags
        require(run("example_profile_saved") == saved, ("saved", flags))
    api("flicker_hz", OUT)
    hz = 60 if "f60-" in sim["lut"]["scene"] else 50
    require(read(OUT, "B") == (hz,), "wrong line frequency")
    api("check_flicker", hz)
    api("check_flicker", 110 - hz, expected=5)
    api("check_flicker", 51, expected=3)
    print("PASS 11 ranges, endpoints, mode ownership, guards, RGB, restore, color, gamma, profile,", hz, "Hz")

    for code in range(1, 6):
        mock["temp"] = 0xa0000000 | code << 24 | 427 << 12
        api("temperature", OUT)
        require(read(OUT, "Ih") == (code, 427 if code == 1 else 0), ("temperature", code))
    # 0 °C 必须看状态判断。旧固件的低温无效状态不能转换为有效的 0 °C。
    for tenths in (0, 1, 196, 199, 200, 226, 999, 1000):
        mock["temp"] = 0xa1000000 | tenths << 12 | 0xe67
        api("temperature", OUT)
        require(read(OUT, "Ih") == (1, tenths), ("temperature boundary", tenths))
    for outside in (0xa5000e67, 0xa5000f67):
        mock["temp"] = outside
        api("temperature", OUT)
        require(read(OUT, "Ih") == (5, 0), "outside payload exposed")
    for bad in (0, 0xa1000000 | 0xfff << 12, 0xa1000000 | 1001 << 12, 0xa6000000):
        mock["temp"] = bad
        api("temperature", OUT, expected=6)
        require(read(OUT, "Ih") == (0, 0), "bad temperature leaked")
    f = [0x31525750, 2, 1, 37, 32, 0, 35, 0, 1234, 5020, 360, 0, 0, 0, 0, 120]
    mock["power"] = f
    for state in (2, 7, 8, 0, 1, 3, 4, 5, 6):
        f[1] = state
        api("power", 0, OUT)
        voltage, current_ok = state in (2, 7, 8), state == 2
        require(read(OUT, "I")[0] == state, "power state")
        require(read(OUT + 40, "BBHH") == (voltage, current_ok, 5020 if voltage else 0,
                                          360 if current_ok else 0), ("power validity", state))
    f[1], f[15] = 2, 1501
    api("power", 0, OUT)
    require(read(OUT)[0] == 5 and read(OUT + 40, "BB") == (0, 0), "stale power")
    f[5:] = [37, 35, 1200, 11200, 5020, 360, 4900, 5100, 343, 370, 40]
    api("power", 37, OUT)
    require(read(OUT + 36, "IBB6H") == (40, 1, 1, 5020, 360, 4900, 5100, 343, 370), "history")
    api("power", 36, OUT, expected=6)
    f[1] = 7
    f[10] = f[13] = f[14] = 65535
    api("power", 37, OUT)
    require(read(OUT + 40, "BB6H") == (1, 0, 5020, 0, 4900, 5100, 0, 0), "voltage history")
    f[9] = 6000
    api("power", 37, OUT, expected=6)
    require(read(OUT + 40, "BB") == (0, 0), "invalid power leaked")
    write(addr["freeze"], 1, "B")
    api("set", 0, 10, expected=1)
    api("restore", expected=1)
    api("power", 0, OUT, expected=1)
    api("temperature", OUT, expected=1)
    print("PASS temperature 0 to 100 C, states, invalid data, power states, history, upgrade guard. No hardware.")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("work", type=Path, help="独立测试输出目录")
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--offline", type=Path, help="tests/run_offline.py 生成 offline.json 的目录")
    options = parser.parse_args()
    build, work = options.build.resolve(), options.work.resolve()
    offline = (options.offline or build / "offline").resolve()
    work.mkdir(exist_ok=True, parents=True)
    app = build / "function_ev_sc2336.bin"
    elf = app.with_suffix(".elf")
    require(app.read_bytes()[176:208].hex() == digest(elf), "ELF does not match APP")
    print("SIMULATED", app.read_bytes()[48:80].split(b"\0")[0].decode(), "APP SHA256", digest(app))
    with tempfile.TemporaryDirectory(dir=work) as temp:
        for source in (app, elf, offline / "offline.json"):
            shutil.copyfile(source, Path(temp) / source.name)
        sim = runpy.run_path(str(ROOT / "tests/run_linked_elf.py"), init_globals={"image_dir": temp})
    compile_sdk(build, work, sim)
    exercise(sim)


if __name__ == "__main__":
    main()
