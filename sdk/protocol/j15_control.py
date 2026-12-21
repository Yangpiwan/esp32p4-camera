"""SC2336 v1.7.4 厂商 EP0 离线编解码示例。无 USB 调用，不读写相机。"""
from pathlib import Path
import argparse
import json
import struct
import zlib

from protocol_check import CONTROLS, EP0, MAGIC, require, rejected, slider, temperature

V = json.loads(Path(__file__).with_name("j15_vectors.json").read_text(encoding="utf-8-sig"))
NAMES = "brightness contrast saturation sharpness wb_k awb exposure ae hue gamma gain".split()
TABLE = {c["name"]: c for c in CONTROLS}
IQD1 = 0x31445149
BUDGET = 225280
BLOCK = 4096


def legal(i, value):
    """ID 顺序遵循板端枚举。全量响应含自动状态下的实时读值。"""
    if i not in range(11):
        return False
    c = TABLE[NAMES[i]]
    if "allowed" in c:
        return value in c["allowed"]
    return c["min"] <= value <= c["max"] and (value - c["min"]) % c["res"] == 0


def make_set(i, value, current=None):
    """只生成 0x63 的 17 字节数据段。有当前读值时先做模式联锁。"""
    require(isinstance(i,int) and isinstance(value,int), "integer control")
    require((i == 255 and value == 0) or legal(i,value), "invalid id/value")
    if current is not None:
        require(i != 4 or current["awb"] == 0, "manual WB required")
        require(i not in (6,10) or current["ae"] == 1, "manual AE required")
    head = struct.pack("<IIi", IQD1, i, value)
    return head + struct.pack("<IB", zlib.crc32(head), 0x7e)


def envelope(data, op, at):
    """0x62、0x64 共用 96 字节应答。此处只接受当前空闲状态成功应答。"""
    require(len(data) == 96, "short reply")
    require(zlib.crc32(data[:92]) == struct.unpack_from("<I", data, 92)[0], "reply CRC")
    require(struct.unpack_from("<6I", data) == (MAGIC,op,EP0,0,at,0), "wrong reply")
    return struct.unpack_from("<I", data, 88)[0]


def controls(data, at, hz):
    """验证 0x62 的当前值或范围。hz 按已确认的 1.7.4 运行版本传入。"""
    require(at in range(12), "selector")
    health = envelope(data,18,at)
    require(struct.unpack_from("<II",data,72) == (IQD1,11), "schema")
    require(data[71] == hz and hz in (50,60), "unexpected frequency")
    if at:
        c = TABLE[NAMES[at-1]]
        limits = struct.unpack_from("<4i",data,24)
        require(limits == tuple(c[k] for k in ("min","max","res","default")), "range")
        return limits
    values = struct.unpack_from("<11i",data,24)
    require(all(legal(i,v) for i,v in enumerate(values)), "control out of range")
    require(max(data[68:71]) <= 100, "bad RGB")
    return dict(zip(NAMES, values), rgb=tuple(data[68:71]), hz=hz,
                health=health, temperature=temperature(health))


def read_snapshot(read_in):
    """传入 read_in(request,value,index,length) 回调。返回序号及完整字节，调用者还须严格解码 JPEG。"""
    meta = read_in(0x64,0,0,96)
    envelope(meta,20,0)
    seq, size, ticket, expected = struct.unpack_from("<4I",meta,24)
    require(4 <= size <= BUDGET and 1 <= ticket <= 65535, "invalid metadata")
    result = bytearray()
    for offset in range(0,size,BLOCK):
        n = min(BLOCK,size-offset)
        data = read_in(0x65,offset//BLOCK,ticket,n)
        require(len(data) == n, "short chunk")
        result.extend(data)
    require(len(result) == size and zlib.crc32(result) == expected, "snapshot CRC")
    require(result[:2] == b"\xff\xd8" and result[-2:] == b"\xff\xd9", "JPEG markers")
    return seq, bytes(result)


def check_bundle(hz, all_reply, ranges):
    require(len(ranges) == 11, "fixture count")
    for i, packet in enumerate(ranges):
        controls(packet,i+1,hz)
    state = controls(all_reply,0,hz)
    require(state["awb"] == 0 and state["ae"] == 8 and state["rgb"] == (50,50,50), "defaults")
    for i, name in enumerate(NAMES):
        if i not in (6,10):
            require(state[name] == TABLE[name]["default"], "restored control")
    print(f"PASS {hz} Hz controls + 11 ranges, IDs, defaults, CRC and reply fields")


def synthetic_snapshot(size, defect=""):
    """只测试传输，不生成图像。哨兵字节有边界标志，不可作为 JPEG 解码。"""
    sample = b"\xff\xd8" + bytes(size-4) + b"\xff\xd9"
    packet = bytearray(96)
    struct.pack_into("<10I",packet,0,MAGIC,20,EP0,0,0,0,88,size,37,zlib.crc32(sample))
    if defect == "ticket":
        struct.pack_into("<I",packet,32,0)
    if defect == "size":
        struct.pack_into("<I",packet,28,BUDGET+1)
    struct.pack_into("<I",packet,92,zlib.crc32(packet[:92]))
    log = []

    def read(code, value, index, n):
        if code == 0x64:
            require((value,index,n) == (0,0,96), "metadata request")
            return bytes(packet)
        expected_offset = sum(log)
        require((code,value,index,n) == (0x65,len(log),37,min(BLOCK,size-expected_offset)), "chunk request")
        log.append(n)
        data = sample[expected_offset:expected_offset+n]
        if defect == "short":
            return data[:-1]
        if defect == "bad":
            return bytes(n)
        return data

    require(read_snapshot(read) == (88,sample), "snapshot contents")
    require(sum(log) == size, "length")


def tests():
    require(NAMES == V["id_order"], "incorrect ID map")
    for hz in (50,60):
        f = V["fixtures"][str(hz)]
        current = bytes.fromhex(f["read_all"])
        check_bundle(hz, current, [bytes.fromhex(v) for v in f["ranges"]])
    for item in V["set_examples"]:
        require(make_set(item["id"],item["raw"]).hex() == item["data_hex"], "SET vector")
    rejected(lambda: make_set(10,96,{"ae":8}))
    rejected(lambda: make_set(6,156,{"ae":8}))
    rejected(lambda: make_set(4,5700,{"awb":1}))
    for i,v in ((0,-129),(4,5650),(6,332),(7,2),(8,-125),(11,0),(255,1)):
        rejected(lambda: make_set(i,v))
    require([slider(3,331,1,156,mark=m) for m in (0,50,100)] == [3,156,331], "exposure ticks")
    rejected(lambda: controls(current,0,50))
    rejected(lambda: controls(current,1,60))
    rejected(lambda: controls(current[:-1],0,60))
    for offset in (0,4,8,12,16,20,68,71,72,76):
        altered = bytearray(current)
        altered[offset] ^= 0x80
        struct.pack_into("<I",altered,92,zlib.crc32(altered[:92]))
        rejected(lambda: controls(altered,0,60))
    for offset in range(96):
        altered = bytearray(current)
        altered[offset] ^= 1
        rejected(lambda: controls(altered,0,60))
    print("PASS IQD1 write vectors, exposure ticks, interlocks, short read, corrupted byte and semantic errors")
    for size in (4,4095,4096,4097,8195,BUDGET):
        synthetic_snapshot(size)
    for defect in ("size","ticket","short","bad"):
        rejected(lambda: synthetic_snapshot(8195,defect))
    print("PASS synthetic transport only, chunk boundaries, 55 blocks, ticket and full-buffer CRC")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--offline",type=Path,help="tests/sdk_ep0.py 输出的 controls.bin 与 range0..10.bin 所在目录")
    parser.add_argument("--hz",type=int,choices=(50,60))
    args = parser.parse_args()
    if bool(args.offline) != bool(args.hz):
        parser.error("--offline 和 --hz 必须同时提供")
    tests()
    if args.offline:
        check_bundle(args.hz, (args.offline/"controls.bin").read_bytes(),
                     [(args.offline/f"range{i}.bin").read_bytes() for i in range(11)])
