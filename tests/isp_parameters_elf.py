"""在最终 APP 所对应的 P4 ELF 执行 ISP 选档和参数下发，逐项对照 cfg/active.json。
用法：先运行 tests/run_offline.py，然后 python -B tests/isp_parameters_elf.py [工程根目录] [offline.json 所在目录]。
沿用 run_linked_elf.py 的 IDF 5.5.3 / esp_video 2.5.0 模拟边界，不打开设备，不写测试文件。
"""
# 期望值来自本工程的配置文件，实际值来自模拟器拦截的驱动参数。对照前先核实二者属于同一构建。
import argparse
import hashlib
import json
import runpy
import sys
from pathlib import Path

from unicorn import UC_HOOK_CODE
from unicorn.riscv_const import UC_RISCV_REG_A0 as A0, UC_RISCV_REG_PC as PC, UC_RISCV_REG_RA as RA


def check(ok, label):
    if not ok:
        raise RuntimeError(label)


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def load_project(root, offline):
    """同时核对 APP 尾部、ELF 摘要和本轮离线表，防止混用其他场景或旧构建。"""
    build = root / "build"
    app = (build / "function_ev_sc2336.bin").read_bytes()
    elf = (build / "function_ev_sc2336.elf").read_bytes()
    inputs = (root / "cfg/active.json").read_bytes()
    version = app[48:80].split(b"\0")[0].decode()
    print("SIMULATED", version, "APP_SHA256", digest(app))
    print("ELF_SHA256", digest(elf), "CFG_SHA256", digest(inputs))
    check(app[-32:].hex() == digest(app[:-32]), "APP checksum")
    check(app[176:208].hex() == digest(elf), "ELF mismatch")
    if offline is None:
        offline = build / "offline"
        if not (offline / "offline.json").is_file():
            offline = root.parent / "offline"
    lut = json.loads((offline / "offline.json").read_text(encoding="utf8"))
    check(lut["scene"] == version and lut["firmware_sha256"] == digest(app)
          and lut["cfg_sha256"] == digest(inputs), "Re-run tests/run_offline.py for this APP and JSON")
    # 非主模块模式只初始化已链接的相机管线，不执行整套 USB 测试或写文件。
    runner = root / "tests/run_linked_elf.py"
    original = sys.argv
    try:
        sys.argv = [str(runner), str(offline)]
        env = runpy.run_path(str(runner), init_globals={"emulate_sharp_registers": True})
    finally:
        sys.argv = original
    return env, json.loads(inputs)["SC2336"]


class DriverProbe:
    """只拦截 IDF 驱动入口。ISP 元数据筛选、V4L2 分发和定点格式转换仍执行 ELF 代码。"""

    def __init__(self, env):
        self.u = env["u"]
        self.s = env["address"]
        self.run = env["run"]
        self.read = env["read"]
        self.write = env["write"]
        self.isp = env["isp"]
        self.private = env["private"]
        self.env_mmio = env.get("emulate_sharp_registers", False)
        self.transfer = env["transfer"]
        self.revision = env["revision"]
        self.seen = {}
        self.state = env["state"]
        self.calls = env["calls"]
        # 使用夹具已经映射的空闲 RAM。各段留 4096 字节，不与 UVC 和测试栈重叠。
        self.meta = 0x260000
        self.sensor = 0x261000
        fmt = 0x262000
        video = env["video"]
        # 模拟已开启 1080p 的 V4L2 设备。LSC 与 BLC 从嵌套指针取得帧宽高。
        self.write(self.private + 4, video)
        self.write(video + 36, fmt)
        for base in (fmt + 8, self.sensor):
            self.write(base, 1920)
            self.write(base + 4, 1080)
        self.write(self.sensor + 32, 1.0, "f")
        # 锐化的官方入口已在 run_linked_elf 里记录，避免重复挂钩。
        for name in ("bf_configure", "bf_enable", "bf_disable", "demosaic_configure", "demosaic_enable",
                     "lsc_configure", "lsc_enable", "blc_configure", "blc_enable", "blc_set_correction_offset"):
            pc = self.s["esp_isp_" + name]
            self.u.hook_add(UC_HOOK_CODE, self.capture, user_data=name, begin=pc, end=pc)

    def capture(self, machine, pc, size, name):
        """按 IDF 5.5.3 的 RV32 结构读参数。LSC 复制四张表，防止下一次切换复用地址。"""
        arg = machine.reg_read(A0 + 1)
        value = True
        if name == "bf_configure":
            value = (self.read(arg + 14, "B")[0], self.read(arg + 5, "9B"))
        elif name == "demosaic_configure":
            value = self.read(arg)[0]
        elif name == "blc_configure":
            value = self.read(arg + 21, "4B")
        elif name == "blc_set_correction_offset":
            value = self.read(arg, "4I")
        elif name == "lsc_configure":
            ptrs = self.read(self.read(arg)[0], "4I")
            check(self.read(self.private + 280)[0] == 558, "LSC size")
            value = [self.read(ptr, "558I") for ptr in ptrs]
        self.seen[name] = value
        machine.reg_write(A0, 0)
        machine.reg_write(PC, machine.reg_read(RA))

    def submit(self, *modules):
        """让工程的 IQ 钩子和 ESP Video 真正处理本组元数据。"""
        self.seen.clear()
        filtered = self.run("camera_iq_filter", self.meta)
        for name in modules:
            self.run("config_" + name, self.isp, filtered)

    def verify_acc(self, acc):
        """核对本工程单档黑电平和按色温索引的四通道 LSC，含启动时的配置。"""
        obj, ctx = 0x263000, 0x264000
        self.write(obj + 12, ctx)
        self.write(ctx, self.s["s_ipa_acc_SC2336_0_config"])
        check(self.run("esp_ipa_acc_init", obj, self.sensor, self.meta) == 0, "ACC init")
        self.submit("blc", "lsc")
        blc = acc["blc"]
        check(len(blc["blc_table"]) == 1, "Expected a single BLC row")
        params = blc["blc_table"][0]["blc_param"]
        offsets = tuple(params["blc_" + key] for key in ("top_left", "top_right", "bottom_left", "bottom_right"))
        check(self.seen.get("blc_enable") and self.seen["blc_configure"] == (int(blc["stretch"]),) * 4
              and self.seen["blc_set_correction_offset"] == offsets, "BLC driver parameters")
        print("PASS BLC offsets", offsets, "stretch", blc["stretch"])
        lsc = acc["lsc"]
        check((lsc["img_w"], lsc["img_h"], lsc["lsc_tbl_size"]) == (1920, 1080, 558), "LSC input")
        check(self.seen.get("lsc_enable"), "LSC not enabled")
        for i, row in enumerate(lsc["table"]):
            if i:
                self.u.mem_write(self.meta, bytes(1024))
                self.run("cal_lsc", ctx, row["ct"], self.meta, self.sensor)
                self.submit("lsc")
            for j, ch in enumerate(("r", "gr", "gb", "b")):
                expected = tuple(round(x * 256) for x in row["calibrations_" + ch + "_tbl"])
                check(len(expected) == 558 and min(expected) >= 0 and max(expected) <= 1023,
                      f"LSC out of range {row['ct']} {ch}")
                check(self.seen["lsc_configure"][j] == expected, f"LSC mismatch {row['ct']} {ch}")
        print("PASS LSC 4 x 558 values at each CT", [row["ct"] for row in lsc["table"]])

    def verify_gains(self, cfg):
        """测试 193 档实际增益、表节点和切换点两侧。首次触发选档时让缓存索引无效。"""
        adn, aen, matrix = 0x265000, 0x266000, 0x267000
        tables = [cfg["adn"]["bf"], cfg["adn"]["demosaic"], cfg["aen"]["sharpen"]]
        gains = set(self.read(self.s["sc2336_total_gain_val_map"], "193I"))
        check(len(gains) == 193 and min(gains) == 1000 and max(gains) == 64000, "gain menu")
        for table in tables:
            nodes = [int(v["gain"] * 1000) for v in table]
            check(sorted(set(nodes)) == nodes, "unsorted gains")
            gains.update(nodes)
            for a, b in zip(nodes, nodes[1:]):
                gains.update((a + b) // 2 + d for d in (-1, 0, 1))

        last = None
        for gain in sorted(gains):
            self.u.mem_write(self.meta, bytes(1024))
            for ctx, name in ((adn, "adn"), (aen, "aen")):
                self.u.mem_write(ctx, b"\xff" * 256)
                self.write(ctx, self.s["s_ipa_" + name + "_SC2336_0_config"])
            self.run("cal_bayer_filter", adn, gain, self.meta)
            self.run("cal_demosaic", adn, gain, self.meta)
            self.run("cal_sharpen", aen, gain, self.meta)
            n = self.calls["esp_isp_sharpen_configure"]
            self.submit("bayer_filter", "demosaic", "sharpen")
            check(self.calls["esp_isp_sharpen_configure"] == n + 1, "missing sharpen driver call")
            # 预期值独立按配置表选择。等距时取前一行，浮点乘以 16 或 32 后按驱动截断。
            bf, dm, sh = [min(tbl, key=lambda v: abs(int(v["gain"] * 1000) - gain)) for tbl in tables]
            blur, edge = bf["param"], sh["param"]
            check(self.seen.get("bf_enable") and self.seen.get("bf_configure")
                  == (blur["level"], tuple(blur["matrix"])), f"BF gain {gain}")
            check(self.seen.get("demosaic_configure") == int(dm["gradient_ratio"] * 16),
                  f"demosaic gain {gain}")
            sharp = (int(edge["h_coeff"] * 32), int(edge["m_coeff"] * 32), edge["h_thresh"], edge["l_thresh"])
            check(self.state["sharp"] == sharp, f"sharpen gain {gain}: {self.state['sharp']} != {sharp}")
            # 从实际 V4L2 私有对象重新组装 IDF 结构，另核对 3x3 模板。
            self.run("isp_init_sharpen_param", self.private, matrix)
            check(self.read(matrix + 17, "9B") == tuple(edge["matrix"]), f"sharpen matrix gain {gain}")
            if self.env_mmio:
                # P4 hw_ver3 的 CTRL0、三个行模板和下一次帧同步请求。没有物理 VSYNC。
                control = sum(v << shift for v,shift in zip(sharp,(24,16,8,0)))
                check(self.read(0x2700f4)[0]==control, f"CTRL0 mismatch gain {gain}")
                for row in range(3):
                    expected = sum(v << (5*x) for x,v in enumerate(edge["matrix"][row*3:row*3+3]))
                    check(self.read(0x2700f8+4*row)[0] & 0x7fff == expected, f"FILTER{row} gain {gain}")
                check(self.read(0x270270)[0] & (1<<6), f"shadow request gain {gain}")
                if self.revision >= (1,9,0) and gain == int(sh["gain"] * 1000):
                    self.verify_sharpness(edge, gain, control, blur["level"])
            if last is None:
                check(self.seen.get("demosaic_enable") and self.calls.get("esp_isp_sharpen_enable"),
                      "demosaic or sharpen not enabled")
            current = (bf["gain"], dm["gain"], sh["gain"])
            if current != last or gain in (2875, 10000, 14752):
                print(f"gain={gain / 1000:g} BF={blur['level']} DM_Q2.4={self.seen['demosaic_configure']} "
                      f"sharp_HM_Q3.5={sharp[:2]} thresholds_HL={sharp[2:]}")
            last = current
        print("PASS BF, demosaic and sharpening at", len(gains), "gain inputs including 193 SC2336 steps")

    def verify_sharpness(self, edge, gain, neutral, bf_base):
        """由 USB SET_CUR 进入真实固件，检查 P4 锐化寄存器、帧更新请求和恢复值。"""
        noisy = gain >= 12000
        before = self.state["color"]
        rows = self.read(0x2700f8, "3I")
        top = (255, 72, 16, 7) if noisy else (255, 112, 13, 5)
        bf_extra = 0
        if self.revision >= (1,9,1):
            top = (255, 80, 16, 9) if noisy else (255, 112, 13, 6)
            bf_extra = 4 if bf_base >= 8 else 2 if bf_base >= 5 else 0
        if self.revision >= (1,9,2):
            top = (255, 96, 12, 5) if noisy else (255, 112, 13, 6)
            bf_extra = 0
        if self.revision >= (1,9,3):
            top = (255, 144, 13, 7) if noisy else (255, 176, 13, 6)
        if self.revision >= (1,9,4):
            top = (255, 144, 18, 12) if noisy else (255, 176, 15, 8)
        if self.revision >= (1,9,5):
            top = (80, 32, 30, 12) if noisy else (96, 48, 24, 9)
        for level in (128, 192, 255, 52):
            n = level - 52
            expected = []
            for idx,key in enumerate(("h_coeff", "m_coeff")):
                base = int(edge[key] * 32)
                if (1,9,3) <= self.revision < (1,9,5) and idx==1:
                    expected.append(({52:1,128:71,192:115,255:144} if noisy else
                                     {52:6,128:90,192:141,255:176})[level])
                else:
                    expected.append(base + ((top[idx] - base) * n + 101) // 203)
            expected.append(top[2] + ((edge["h_thresh"] - top[2]) * (203 - n)**2 + 20604) // 41209)
            expected.append(top[3] if level > 52 else edge["l_thresh"])
            control = sum(v << shift for v,shift in zip(expected, (24,16,8,0)))
            check(self.transfer(3,1,level)==level and self.transfer(3,0x81)==level, f"UVC sharp {level}")
            bf_expected = bf_base + (n*bf_extra + 101)//203
            check(self.seen["bf_configure"][0]==bf_expected, f"BF {gain} {level}")
            check(self.read(0x2700f4)[0]==control, f"CTRL0 {gain} {level}")
            expected_rows = rows
            if (1,9,2) <= self.revision < (1,9,5) and noisy and level>=112:
                expected_rows = tuple((old & ~0x7fff) | row for old,row in zip(rows,(2050,256,2050)))
            if (1,9,3) <= self.revision < (1,9,5) and (not noisy or self.revision >= (1,9,4)) and level>=112:
                expected_rows = tuple((old & ~0x7fff) | row for old,row in zip(rows,(3075,128,3075)))
            check(self.read(0x2700f8, "3I")==expected_rows and self.read(0x270270)[0] & (1<<6),
                  f"kernel/update {gain} {level}")
            check(self.state["color"]==before, f"color changed on sharp {gain} {level}")
        check(self.read(0x2700f4)[0]==neutral, f"neutral restore {gain}")
        print(f"PASS gain={gain/1000:g} sharpness 128/192/255/52, max HMHL={top}, BF {bf_base}->{bf_base+bf_extra}->{bf_base}, color unchanged")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path, nargs="?", default=Path(__file__).resolve().parents[1])
    parser.add_argument("offline", type=Path, nargs="?")
    args = parser.parse_args()
    env, cfg = load_project(args.project.resolve(), args.offline)
    probe = DriverProbe(env)
    probe.verify_acc(cfg["acc"])
    probe.verify_gains(cfg)
    if probe.env_mmio:
        print("PASS RV32 ESP-IDF sharpen configure + HAL into simulated CTRL0, FILTER0/1/2 and SHARP_UPDATE")
    print("PASS ISP parameters only. No physical MMIO, VSYNC, pixels or USB transport evaluated.")


if __name__ == "__main__":
    main()
