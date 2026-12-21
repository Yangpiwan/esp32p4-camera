"""离线核对 SC2336 基础协议映射和测试向量。仅使用 Python 标准库，不打开 USB。"""
from pathlib import Path
import argparse
import json
import re
import struct
import zlib

HERE = Path(__file__).resolve().parent
MAP = json.loads((HERE / "protocol.json").read_text(encoding="utf-8-sig"))
CASES = json.loads((HERE / "vectors.json").read_text(encoding="utf-8-sig"))
J = MAP["j15"]
CONTROLS = MAP["uvc"]["controls"]
EP0 = int(J["ep0_id"], 16)
MAGIC = int(J["magic"], 16)


def require(ok, reason):
    """检查输入格式。异常表示该报文不可用于更新显示或确认写入。"""
    if not ok:
        raise ValueError(reason)



def slider(lo, hi, step, default, mark=None, raw=None):
    """Classic 整数刻度双向换算。传 mark 得设备值，传 raw 得显示刻度。"""
    require((mark is None) != (raw is None), "one input required")
    require(hi > lo and step > 0 and not (hi - lo) % step, "range")
    mid = default if lo < default < hi and not (default - lo) % step else lo + (hi-lo)//step//2*step

    def rounded(n, d):
        # 只舍入非负的档数和位置，恰好半步时取较大的那个档。
        return (2*n + d)//(2*d)

    if mark is not None:
        require(isinstance(mark, int), "integer mark")
        p = min(100, max(0, mark))
        if mid in (lo, hi):
            return lo + step * rounded((hi-lo)*p, 100*step)
        t = (mid-lo)*p if p <= 50 else (mid-lo)*50 + (hi-mid)*(p-50)
        return lo + step * rounded(t, 50*step)
    require(isinstance(raw, int) and lo <= raw <= hi and (raw-lo) % step == 0, "raw")
    if mid in (lo, hi):
        return rounded(100*(raw-lo), hi-lo)
    if raw <= mid:
        return rounded(50*(raw-lo), mid-lo)
    return 50 + rounded(50*(raw-mid), hi-mid)


def bulk(op, token, at=0, data=b""):
    """仅封装状态、RGB 和电源命令。返回完整 4096 字节，不执行任何传输。"""
    require(op in (1, 9, 10, 17) and 0 < token <= 0xffffffff, "op/token")
    require(0 <= at <= 0xffffffff and (op == 17 or not at), "sequence")
    require(len(data) == (3 if op == 10 else 0) and all(c <= 100 for c in data), "payload")
    header = struct.pack("<5I", MAGIC, op, token, at, len(data))
    crc = struct.pack("<I", zlib.crc32(header + data))
    return (header + crc + data).ljust(4096, b"\0")


def temperature(word):
    """返回十份之一摄氏度的整数，未提供或失效时数值为空。"""
    if word >> 28 != 10:
        return "UNSUPPORTED", None
    state = J["temperature"]["state"].get(str((word >> 24) & 15))
    raw = (word >> 12) & 4095
    value = raw - 4096 if raw >= 2048 else raw
    if state == "VALID" and 0 <= value <= 1000:
        return state, value
    if state and state != "VALID" and not value:
        return state, None
    return "INVALID", None


def power(f, seq):
    """验证相机快照或指定历史记录，缺失及异常状态不提供伪造读数。"""
    require(f[0] == int(J["power_magic"], 16) and f[1] <= 8, "power format")
    require(f[4] <= min(32, f[3]), "history count")
    if f[1] not in (2, 7, 8):
        return None
    only_v = f[1] in (7, 8)
    require(f[5] == seq and 3500 <= f[9] <= 5700, "record/voltage")
    require(f[10] == 65535 if only_v else f[10] <= 3000, "current")
    if not seq:
        require((f[2] & 1) and f[15] <= 1500, "stale ADC")
    else:
        require(0 < f[6] <= seq and 2 <= f[15] <= 300, "session/samples")
        require((f[8] - f[7]) % (1 << 32) <= 62000, "duration")
        require(3500 <= f[11] <= f[9] <= f[12] <= 5700, "voltage range")
        require(f[13] == f[14] == 65535 if only_v else f[13] <= f[10] <= f[14] <= 3000,
                "current range")
    return f[9], None if only_v else f[10]


def decode(buf, op, token=EP0, at=0):
    """示范基础预览的成功路径。非空闲状态拒绝进入调参流程。"""
    require(len(buf) == 96, "length")
    a = struct.unpack("<24I", buf)
    require(a[23] == zlib.crc32(buf[:92]), "CRC")
    require(a[:3] == (MAGIC, op, token), "header")
    require(a[3] == 0 and a[5] == 0, f"rc={a[3]} state={a[5]}")
    require(op in (1, 9, 10, 17), "op")
    result = {"temp": temperature(a[22]), "flags": a[22] & 4095}
    if op == 17:
        require(a[4] == at, "power sequence")
        result["power"] = power(a[6:22], at)
        result["power_state"] = a[7]
    else:
        raw = buf[24:56]
        require(b"\0" in raw and raw.startswith(b"sc2336-j15-"), "family")
        result["version"] = raw.split(b"\0")[0].decode("ascii")
        result["elf"] = buf[56:88].hex()
        if op in (9, 10):
            require(buf[19] == 0 and max(buf[16:19]) <= 100, "rgb")
            result["rgb"] = tuple(buf[16:19])
    return result


def check_firmware(root):
    """可选。对比固件 C 源码的 11 项范围、字节数、场景默认值与生成映射。"""
    c = (root / "main/camera_iq.c").read_text(encoding="utf-8-sig")
    h = (root / "main/camera_iq_defaults.h").read_text(encoding="utf-8-sig")
    rows = dict(re.findall(r"\[(IQ_\w+)\]\s*=\s*\{([^{}]+)\}", c))
    require(len(rows) == len(CONTROLS), "control count")
    for v in CONTROLS:
        fields = [s.strip() for s in rows[v["fw"]].split(",")]
        expected = (v["entity"], v["selector"], int(v["type"][1:]) // 8, v["min"], v["max"], v["res"])
        require(tuple(int(x, 0) for x in fields[:6]) == expected, v["name"])
        initial = fields[6]
        defaults = ([int(x) for x in re.findall(r"#define\s+" + initial + r"\s+(-?\d+)", h)]
                    if initial.startswith("IQ_") else [int(initial)])
        require(defaults[0] == v["default"] and defaults[-1] == v.get("non_oral_default", v["default"]),
                "defaults " + v["name"])
    print("PASS 11 UVC entities/selectors, lengths, ranges, resolutions and defaults against firmware")


def rejected(fn):
    """异常用例必须明确拒绝。"""
    try:
        fn()
    except ValueError:
        return
    raise AssertionError("bad packet accepted")


def tests():
    require(zlib.crc32(b"123456789") == 0xcbf43926, "CRC algorithm")
    rows = {(c["entity"], c["selector"]): c for c in CONTROLS}
    require(len(rows) == 11, "duplicate control")
    for c in CONTROLS:
        if "ds" not in c:
            continue
        # 直接使用 UVC 范围。在 Windows 驱动路径请换成实际 GetRange 结果。
        bounds = c["min"], c["max"], c["res"], c["default"]
        values = [slider(*bounds, mark=m) for m in range(101)]
        require(values == sorted(values) and values[0] == c["min"] and values[-1] == c["max"], "direction")
        require(values[50] == (96 if c["name"] == "gain" else c["default"]), "middle")
        for v in values:
            require(slider(*bounds, mark=slider(*bounds, raw=v)) == v, "quantization")
    require(slider(-11,-5,1,-6,mark=25) == -8, "negative half-step")
    print("PASS 9 sliders x 101 integer marks, neutral points and step rounding")
    for item in CASES["uvc"]:
        typ, req, value, index, length = struct.unpack("<BBHHH", bytes.fromhex(item["setup"]))
        ctrl = rows[(index >> 8, value >> 8)]
        require(not ((index | value) & 255) and length == int(ctrl["type"][1:]) // 8, "uvc header")
        data = bytes.fromhex(item["data"])
        if typ == 0xa1:
            require(req == 135 and not data, "GET_DEF")
            continue
        v = int.from_bytes(data, "little", signed=ctrl["type"].startswith("i"))
        require((typ, req, len(data)) == (33, 1, length), "SET_CUR")
        require(v in ctrl["allowed"] if "allowed" in ctrl else
                ctrl["min"] <= v <= ctrl["max"] and (v - ctrl["min"]) % ctrl["res"] == 0, "SET range")
    for item in CASES["vendor"]:
        setup = list(struct.unpack("<BBHHH", bytes.fromhex(item["setup"])))
        if item["label"] == "power_seq_65538":
            require(setup == [192, 97, 2, 1, 96], "seq32")
        else:
            require(setup == J["ep0_setup"][item["label"]], "EP0 setup")
    for item in CASES["bulk"]:
        expect = bytes.fromhex(item["prefix_hex"]) + bytes(item["pad_zero_bytes"])
        require(bulk(item["op"], item["token"], item["at"], bytes.fromhex(item["body"])) == expect, "bulk")
    print("PASS UVC, EP0, bulk serialization and CRC vectors")
    a = {v["name"]: bytes.fromhex(v["hex"]) for v in CASES["ack"]}
    for name, state in (("live","VALID"), ("error","ERROR"), ("outside","OUTSIDE"),
                        ("stale","STALE"), ("starting","STARTING")):
        reply = decode(a["temp_" + name], 17)
        require(reply["temp"] == (state, 427 if name == "live" else None), "temperature")
        require(reply["power"] is None and reply["power_state"] == 1, "detached ADC")
    require(decode(a["status_old"], 1)["temp"] == ("UNSUPPORTED", None), "legacy")
    require(decode(a["rgb_52_50_49"], 9)["rgb"] == (52,50,49), "RGB")
    require(decode(a["dirty"], 1)["flags"] & 8, "dirty")
    require(decode(a["save_error"], 1)["flags"] & 16, "save")
    require(decode(a["power_with_current"], 17)["power"] == (5030,240), "power")
    require(decode(a["power_without_current"], 17)["power"] == (5030,None), "no amplifier")
    require(decode(a["power_history"], 17, at=65538)["power"] == (5002,None), "history")
    print("PASS 5 simulated ELF responses, legacy, profile, RGB, voltage, current and history")
    rejected(lambda: decode(a["busy"],9,0x01020305))
    rejected(lambda: decode(a["power_history"],17,at=2))
    rejected(lambda: decode(a["status_old"],9))
    rejected(lambda: decode(a["status_old"],1,0))
    rejected(lambda: decode(a["temp_live"][:-1],17))
    rejected(lambda: bulk(10,1,0,b"\x65\x00\x00"))
    rejected(lambda: bulk(1,0))
    for i in range(96):
        bad = bytearray(a["temp_live"])
        bad[i] ^= 1
        rejected(lambda: decode(bad,17))
    # 将不合理的 ADC 值重新计算 CRC，验证字段校验独立于传输校验。
    for i, value in ((0,0), (1,9), (4,33), (5,1), (6,0), (9,100), (10,0),
                     (11,5100), (13,0), (15,301)):
        bad = bytearray(a["power_history"])
        struct.pack_into("<I",bad,24+4*i,value)
        struct.pack_into("<I",bad,92,zlib.crc32(bad[:92]))
        rejected(lambda: decode(bad,17,at=65538))
    for t in (0, 1, 166, 199, 200, 1000):
        require(temperature(0xa1000000 | (t<<12)) == ("VALID", t), "valid temperature")
    for word in (0xa13e9000, 0xa1fff000, 0xa2001000, 0xa6000000):
        require(temperature(word) == ("INVALID",None), "invalid temperature")
    print("PASS malformed responses, all 96 corrupted bytes, 10 semantic faults and invalid temperatures")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--source",type=Path,help="包含 main 目录的固件源码根目录")
    args = cli.parse_args()
    tests()
    if args.source:
        check_firmware(args.source)
