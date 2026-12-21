"""离线编译并执行 SC2336 变帧长和官方快门 C 代码。只模拟 SCCB，不接设备。

用法：python -B tests/vts_sensor_test.py 证据目录 [--build build]
需要本工程 ESP-IDF 交叉编译器、pyelftools、unicorn。结果只表示寄存器事务和缓存状态。
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32, UC_HOOK_CODE
from unicorn.riscv_const import UC_RISCV_REG_A0 as A0, UC_RISCV_REG_RA as RA
from unicorn.riscv_const import UC_RISCV_REG_PC as PC, UC_RISCV_REG_SP as SP

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / "managed_components/espressif__esp_cam_sensor/sensors/sc2336"
VTS = ROOT / "main/camera_vts.inc"
SRC = DRIVER / "sc2336.c"
REGS = DRIVER / "private_include/sc2336_regs.h"
TABLES = [REGS.with_name(f"sc2336_mipi_2lane_24Minput_1920x1080_raw10_{fps}fps.h")
          for fps in (30, 15)]
VH, VL, SH, SM, SL = 0x320e, 0x320f, 0x3e00, 0x3e01, 0x3e02
SHUTTER = ["W3e00", "W3e01", "W3e02"]
UP = ["W320e", "W320f", "R320e", "R320f"] + SHUTTER
DOWN = SHUTTER + ["W320f", "W320e", "R320e", "R320f"]

# 仅提供本测试涉及的字段。read/write 的入口由 Unicorn 截获。
PREAMBLE = """
#include <stdbool.h>
#include <stdint.h>
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_LOGD(...) ((void)0)
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
typedef int esp_err_t;
typedef void *esp_sccb_io_handle_t;
struct sc2336_cam { struct { uint32_t exposure_max, exposure_val; } sc2336_para; };
struct info { struct { uint32_t vts; } isp_v1_info; };
struct fmt { struct info *isp_info; };
typedef struct { void *priv; struct fmt *cur_format; esp_sccb_io_handle_t sccb_handle; }
    esp_cam_sensor_device_t;
#define MOCK __attribute__((noipa, used)) static esp_err_t
MOCK sc2336_write(void *bus, uint16_t reg, uint8_t byte)
{ (void)bus; (void)reg; (void)byte; return ESP_FAIL; }
MOCK sc2336_read(void *bus, uint16_t reg, uint8_t *byte)
{ (void)bus; (void)reg; (void)byte; return ESP_FAIL; }
"""
ENTRY = """
#include "camera_vts.inc"
static struct sc2336_cam cam;
static struct info isp;
static struct fmt format = { &isp };
static esp_cam_sensor_device_t dev = { &cam, &format, 0 };
void init(uint32_t vts, uint32_t rows) {
    isp.isp_v1_info.vts = vts;
    cam.sc2336_para.exposure_max = vts - SC2336_EXP_MAX_OFFSET;
    cam.sc2336_para.exposure_val = rows;
    timing_unknown = false;
    sc2336_allow_long_shutter(false);
}
esp_err_t expose(uint32_t rows) { return sc2336_set_exp_val(&dev, rows); }
uint32_t state(unsigned key) {
    switch (key) {
      case 0: return cam.sc2336_para.exposure_val;
      case 1: return cam.sc2336_para.exposure_max;
      case 2: return sc2336_row_limit(&dev);
      default: return timing_unknown;
    }
}
"""


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def compile_test(build, out):
    """同构建脚本一样，给官方快门函数改名并接入实际帧长实现。"""
    compiler = json.loads((build / "project_description.json").read_text("utf8"))["c_compiler"]
    source = SRC.read_text("utf8")
    start = source.index("static esp_err_t sc2336_set_exp_val(")
    end = source.index("static esp_err_t sc2336_set_total_gain_val(", start)
    shutter = source[start:end].replace("sc2336_set_exp_val(", "sc2336_write_shutter(")
    lines = source.splitlines() + REGS.read_text("utf8").splitlines()
    defs = "\n".join(line for line in lines if line.startswith((
        "#define SC2336_FETCH_EXP_", "#define SC2336_EXP_MAX_OFFSET",
        "static const uint8_t s_sc2336_exp_min", "#define SC2336_REG_SHUTTER_TIME_",
        "#define SC2336_REG_TOTAL_HEIGHT_")))
    fixture, elf = out / "vts_fixture.c", out / "vts_fixture.elf"
    fixture.write_text(PREAMBLE + defs + "\n" + shutter + ENTRY, encoding="utf8")
    subprocess.run([compiler, "-march=rv32imafc_zicsr_zifencei", "-mabi=ilp32f",
                    "-O2", "-Wall", "-Wextra", "-Werror", "-ffreestanding", "-fno-pic",
                    "-msmall-data-limit=0", "-mno-relax", "-nostdlib", "-static",
                    "-Wl,-Ttext=0x10000,-e,init", "-I" + str(ROOT / "main"),
                    fixture.name, "-lgcc", "-o", elf.name], cwd=out, check=True,
                   env={**os.environ, **dict.fromkeys(("TEMP", "TMP", "TMPDIR"), str(out))})
    return elf, fixture


def check_tables():
    """按顺序核对官方两套寄存器表，只允许两字节 VTS 不同。"""
    tables = [[(int(a, 16), int(b, 16)) for a, b in re.findall(
        r"\{\s*(0x[\da-fA-F]+),\s*(0x[\da-fA-F]+)\s*\}", path.read_text("utf8"))]
              for path in TABLES]
    diffs = [(a, b) for a, b in zip(*tables) if a != b]
    require(len(tables[0]) == len(tables[1]) and
            diffs == [((VH, 4), (VH, 9)), ((VL, 0xb0), (VL, 0x60))], diffs)
    return diffs


class Sensor:
    """在模拟的 RISC-V 上跑真实函数。总线故障按一次曝光请求内第几次事务注入。"""
    def __init__(self, elf):
        self.cpu = cpu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
        cpu.mem_map(0, 0x200000)
        with elf.open("rb") as stream:
            binary = ELFFile(stream)
            for segment in binary.iter_segments():
                if segment["p_type"] == "PT_LOAD":
                    cpu.mem_write(segment["p_vaddr"], segment.data())
            self.symbols = {s.name: s["st_value"]
                            for s in binary.get_section_by_name(".symtab").iter_symbols()}
        for name, op in (("sc2336_read", "R"), ("sc2336_write", "W")):
            pc = self.symbols[name]
            cpu.hook_add(UC_HOOK_CODE, self.transfer, user_data=op, begin=pc, end=pc)
        self.traces = []

    def call(self, name, *args):
        cpu, done = self.cpu, 0x1ffff0
        cpu.reg_write(SP, 0x1fff00)
        cpu.reg_write(RA, done)
        for i, arg in enumerate(args):
            cpu.reg_write(A0 + i, arg)
        cpu.emu_start(self.symbols[name], done, count=100000)
        require(cpu.reg_read(PC) == done, f"{name} 超出指令预算")
        return cpu.reg_read(A0)

    def transfer(self, cpu, pc, size, op):
        reg, arg = cpu.reg_read(A0 + 1), cpu.reg_read(A0 + 2)
        index = len(self.trace) + 1
        fail = index in self.fail
        value = arg if op == "W" else self.regs[reg] ^ int(index == self.corrupt)
        if not fail:
            if op == "W":
                self.regs[reg] = value
            else:
                cpu.mem_write(arg, bytes([value]))
        self.trace.append(dict(op=f"{op}{reg:04x}", value=value, nack=fail, vts=self.vts))
        cpu.reg_write(A0, 0xffffffff if fail else 0)
        cpu.reg_write(PC, cpu.reg_read(RA))

    @property
    def vts(self):
        return self.regs[VH] << 8 | self.regs[VL]

    def init(self, rows=1050, vts=1200):
        self.call("init", vts, rows)
        self.regs = {VH: vts >> 8, VL: vts & 255, SH: rows >> 12,
                     SM: rows >> 4 & 255, SL: rows << 4 & 255}

    def allow(self, enable, limit):
        self.call("sc2336_allow_long_shutter", int(enable))
        require(self.call("state", 2) == limit, f"曝光上限应为 {limit}")

    def expose(self, rows, expected=None, order=None, fail=(), corrupt=None, invalid=False):
        self.trace, self.fail, self.corrupt = [], fail, corrupt
        rc = self.call("expose", rows)
        cache, maximum, limit, unknown = (self.call("state", i) for i in range(4))
        actual = self.regs[SH] << 12 | self.regs[SM] << 4 | self.regs[SL] >> 4
        record = dict(rows=rows, fail=fail, corrupt=corrupt, rc=rc, cache=cache,
                      maximum=maximum, limit=limit, unknown=unknown,
                      actual=actual, vts=self.vts, trace=self.trace)
        self.traces.append(record)
        require(all(1 <= step <= len(self.trace) for step in fail), record)
        if corrupt:
            require(len(self.trace) >= corrupt and self.trace[corrupt-1]["op"].startswith("R"), record)
        require(rc == (0x102 if invalid else 0xffffffff if fail or corrupt else 0), record)
        if expected:
            old_rows, old_vts = expected
            require((cache, actual, maximum, self.vts, unknown) ==
                    (old_rows, old_rows, old_vts - 6, old_vts, 0), record)
        else:
            require(unknown == 1, record)
        if order is not None:
            require([entry["op"] for entry in self.trace] == order, record)
            if order == UP or order == DOWN:
                require(self.trace[0 if order == UP else 3]["vts"] == 2480, record)


def boundaries(s):
    s.init()
    s.allow(False, 1194)
    s.expose(1195, (1050, 1200), [], invalid=True)
    s.expose(1, (8, 1200), SHUTTER)
    s.expose(1194, (1194, 1200), SHUTTER)
    s.allow(True, 2394)
    s.expose(1194, (1194, 1200), SHUTTER)
    s.expose(1195, (1195, 2400), UP)
    s.expose(2394, (2394, 2400), SHUTTER)
    s.expose(2395, (2394, 2400), [], invalid=True)
    s.allow(False, 1194)
    s.expose(1195, (2394, 2400), [], invalid=True)
    s.expose(1194, (1194, 1200), DOWN)
    s.init(vts=2400)
    s.allow(False, 2394)
    s.expose(2500, (2394, 2400), SHUTTER)


def fault(s, old, new, fail=(), corrupt=None, double=False):
    """一次故障应恢复硬件和缓存。恢复过程再失败应保留未知标记，下一次有效写入能恢复。"""
    s.init()
    s.allow(True, 2394)
    if old > 1194:
        s.expose(old, (old, 2400), UP)
    if new <= 1194:
        s.allow(False, 1194)
    s.expose(new, None if double else (old, 2400 if old > 1194 else 1200),
             fail=fail, corrupt=corrupt)
    s.expose(new, (new, 2400 if new > 1194 else 1200))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    elf, fixture = compile_test(args.build, out)
    sensor = Sensor(elf)
    report = dict(table_diffs=check_tables(), sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in (VTS, SRC, REGS, *TABLES, fixture, elf)}, cases=[])
    tests = {"boundaries": (boundaries, ())}
    for old, new, order in [(1050, 2157, UP), (2083, 1009, DOWN),
                            (1050, 1009, SHUTTER), (2083, 2157, SHUTTER)]:
        for i, op in enumerate(order, 1):
            tests[f"{old}->{new}_nack_{i}"] = (fault, (old, new, (i,)))
            if op.startswith("R"):
                tests[f"{old}->{new}_corrupt_{i}"] = (fault, (old, new, (), i))
            # 官方三次快门写入全部完成才返回。VTS 遇 NACK 立即开始恢复。
            # 延长帧长时若在写入快门之前出错，则恢复时只需 4 次 VTS 事务。
            rollback_start = order.index(SHUTTER[0]) + 4 if op in SHUTTER else i + 1
            count = 4 if order == UP and i <= 4 else 7
            for j in range(rollback_start, rollback_start + count):
                tests[f"{old}->{new}_double_{i}_{j}"] = (fault, (old, new, (i, j), None, True))
    failed = []
    for name, (func, args) in tests.items():
        sensor.traces = []
        item = dict(name=name, traces=sensor.traces)
        report["cases"].append(item)
        try:
            func(sensor, *args)
        except AssertionError as err:
            failed.append(name)
            item["error"] = str(err)
            print("FAIL", name, err)
    report.update(passed=len(tests) - len(failed), failed=failed)
    result = out / "vts_sensor_test.json"
    result.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf8")
    print(f"{report['passed']}/{len(tests)} passed", result)
    return int(bool(failed))


if __name__ == "__main__":
    raise SystemExit(main())
