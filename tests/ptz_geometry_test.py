"""单独编译 camera_ptz.c，用实际 ESP-IDF 头验证 PPA 参数和任意角旋转的合成帧。

python -B tests/ptz_geometry_test.py 证据目录 [--build build]
仅模拟 DMA 提交、缓存同步和失败返回；不能代替实机方向、画质及帧率验收。
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import struct

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32
from unicorn.riscv_const import UC_RISCV_REG_A0, UC_RISCV_REG_SP, UC_RISCV_REG_RA, UC_RISCV_REG_PC
from unicorn.riscv_const import UC_RISCV_REG_MSTATUS

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = r"""
#include "esp_log.h"
#undef ESP_LOGE
#define ESP_LOGE(tag, fmt, error, reset) ((void)(reset))
#include "camera_ptz.c"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
static uint16_t canvas[OUT_BYTES / 2] __attribute__((aligned(128)));
static const uint8_t *input = (void *)0x800000;
static unsigned calls, resets, syncs, expects, cases;
static int zz, pp, tt, rr;
static bool fail_sync, fail_ppa;

/* 模拟整幅清黑，只采样四个角。其余小块（例如结构体）仍按实际字节清空。 */
void *memset(void *dst, int value, size_t n)
{
    if (dst == (void *)canvas && n == OUT_BYTES && !value) {
        ++resets;
        canvas[0] = canvas[W-1] = canvas[W*(H-1)] = canvas[W*H-1] = 0;
    } else {
        for (size_t i = 0; i < n; ++i) ((unsigned char *)dst)[i] = value;
    }
    return dst;
}

esp_err_t esp_cache_msync(void *addr, size_t size, int flags)
{
    CHECK(addr == (void *)canvas && size == OUT_BYTES);
    CHECK(flags == (ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE));
    CHECK(resets == ++syncs);
    return fail_sync ? ESP_FAIL : ESP_OK;
}

/* 按 PPA 驱动的截断规则复算输出范围，校验方向、缩放、平移以及边界。 */
esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t engine, const ppa_srm_oper_config_t *op)
{
    ++calls;
    CHECK(engine == ptz_engine && op->in.buffer == input && op->out.buffer == (void *)canvas);
    CHECK(op->in.pic_w == W && op->in.pic_h == H && op->out.pic_w == W && op->out.pic_h == OUT_H);
    CHECK(op->in.srm_cm == PPA_SRM_COLOR_MODE_RGB565 && op->out.srm_cm == PPA_SRM_COLOR_MODE_RGB565);
    CHECK(op->out.buffer_size == sizeof(canvas) && op->mode == PPA_TRANS_MODE_BLOCKING);
    CHECK(op->scale_x == op->scale_y && !op->mirror_x && !op->mirror_y);
    CHECK(op->rotation_angle == (rr == 90 ? PPA_SRM_ROTATION_ANGLE_270 :
                                 rr == -90 ? PPA_SRM_ROTATION_ANGLE_90 :
                                 rr ? PPA_SRM_ROTATION_ANGLE_180 : PPA_SRM_ROTATION_ANGLE_0));
    const bool portrait_mode = rr == 90 || rr == -90;
    const unsigned z = zz / 25, sw = op->in.block_w, sh = op->in.block_h;
    const unsigned step = zz <= 100 ? 8 + z * 2 : zz * 16 / 100;
    const unsigned q = portrait_mode ? (step * 9 + 8) / 16 : step;
    CHECK(op->scale_x == q / 16.0f);
    CHECK(sw <= W && sh <= H && (zz > 100 || (sw == W && sh == H)));
    CHECK(op->in.block_offset_x == ((W-sw) * (10+pp) + 10) / 20);
    CHECK(op->in.block_offset_y == ((H-sh) * (10-tt) + 10) / 20);
    CHECK(op->in.block_offset_x + sw <= W && op->in.block_offset_y + sh <= H);
    unsigned ow = q * (portrait_mode ? sh : sw) / 16;
    unsigned oh = q * (portrait_mode ? sw : sh) / 16;
    CHECK(ow + op->out.block_offset_x <= W && oh + op->out.block_offset_y <= OUT_H);
    CHECK(op->out.block_offset_x == (W-ow) / 2);
    CHECK(op->out.block_offset_y == (oh < H ? (H-oh)/2 : 0));
    if (portrait_mode && zz > 100) CHECK(ow == 607 && oh == 1080);
    if (!portrait_mode && zz > 100) CHECK(zz == 175 ? (ow == 1919 && oh == 1081) : (ow == W && oh == H));
    if (fail_ppa) {
        canvas[0] = 1;
        return ESP_FAIL;
    }
    if (portrait_mode || zz < 100) {
        CHECK(syncs == expects && resets == expects);
        CHECK(!canvas[0] && !canvas[W-1] && !canvas[W*(H-1)] && !canvas[W*H-1]);
    } else {
        canvas[0] = canvas[W-1] = canvas[W*(H-1)] = canvas[W*H-1] = 1;
        if (zz == 175) {
            for (int i = W-1; i < W*H; i += W) {
                canvas[i-1] = 0x1234;
                canvas[i] = 0x4321;
            }
        }
    }
    return ESP_OK;
}

int test(void)
{
    const uint8_t *out;
    int z, p, t, r;
    CHECK(camera_ptz_process(input, FRAME_BYTES, &out) == ESP_OK && out == input);
    CHECK(camera_ptz_set(0,0,0,0) == ESP_ERR_INVALID_STATE);
    ptz_engine = (ppa_client_handle_t)1;
    ptz_output = (uint8_t *)canvas;
    canvas[0] = 7;
    CHECK(camera_ptz_set(-25,0,0,0) != ESP_OK && camera_ptz_set(225,0,0,0) != ESP_OK);
    CHECK(camera_ptz_set(1,0,0,0) != ESP_OK && camera_ptz_set(100,0,0,181) != ESP_OK);
    CHECK(camera_ptz_set(100,0,0,-181) != ESP_OK);
    CHECK(camera_ptz_set(100,0,0,270) != ESP_OK && camera_ptz_set(100,0,0,-270) != ESP_OK);
    CHECK(camera_ptz_set(100,-39600,0,0) != ESP_OK && camera_ptz_set(100,0,39600,0) != ESP_OK);
    CHECK(camera_ptz_process(input, FRAME_BYTES-2, &out) == ESP_ERR_INVALID_SIZE && !out);
    CHECK(camera_ptz_process(input+1, FRAME_BYTES, &out) == ESP_ERR_INVALID_ARG && !out);
    int old = -1;
    for (int req = 0; req <= 200; req += 25) {
        for (rr = -180; rr <= 180; rr += 90) {
            for (pp = -10; pp <= 10; ++pp) {
                for (tt = -10; tt <= 10; ++tt) {
                    zz = req <= 100 && (pp || tt) ? 125 : req;
                    CHECK(camera_ptz_set(req,pp*3600,tt*3600,rr) == ESP_OK);
                    camera_ptz_get(&z,&p,&t,&r);
                    CHECK(z == zz && p == pp*3600 && t == tt*3600 && r == rr);
                    unsigned prev = calls;
                    bool direct = zz == 100 && rr == 0;
                    if (!direct) {
                        int key = rr == 90 || rr == -90 ? 300 + (zz < 100 ? zz : 100)
                                                       : (zz < 100 ? zz : -1);
                        if (key != -1 && key != old) ++expects;
                        old = key;
                    }
                    int status = camera_ptz_process(input, FRAME_BYTES, &out);
                    if (status != ESP_OK) return status;
                    CHECK(out == (direct ? input : (uint8_t *)canvas));
                    CHECK(calls == prev + !direct && resets == expects && syncs == expects);
                    if (zz == 175 && rr % 180 == 0) {
                        CHECK(canvas[W-1] == 0x1234 && canvas[W*H-1] == 0x1234);
                    }
                    ++cases;
                }
            }
        }
    }
    /* 缓存同步失败不可提交 DMA，PPA 失败不可交 JPEG，重试必须清掉被污染的黑边。 */
    zz = pp = tt = rr = 0;
    unsigned prev = calls;
    CHECK(camera_ptz_set(0,0,0,0) == ESP_OK);
    fail_sync = true;
    ++expects;
    CHECK(camera_ptz_process(input, FRAME_BYTES, &out) == ESP_FAIL && !out && calls == prev);
    fail_sync = false;
    CHECK(camera_ptz_process(input, FRAME_BYTES, &out) == ESP_OK && out == input);
    CHECK(camera_ptz_set(0,0,0,0) == ESP_OK);
    fail_ppa = true;
    ++expects;
    CHECK(camera_ptz_process(input, FRAME_BYTES, &out) == ESP_FAIL && !out && calls == prev+1);
    fail_ppa = false;
    CHECK(camera_ptz_set(0,0,0,0) == ESP_OK);
    ++expects;
    CHECK(camera_ptz_process(input, FRAME_BYTES, &out) == ESP_OK && out == (uint8_t *)canvas);
    CHECK(cases == 19845 && resets == expects && syncs == expects);
    return 0;
}

/* 交叉校验所有角度的行区间，两端必须有效，紧邻两点必须无效。 */
static bool inside(roll_map_t *m, roll_row_t *row, int i)
{
    return (unsigned)(row->x + m->c * i * m->step) < (unsigned)(m->w * ONE) &&
           (unsigned)(row->y - m->s * i * m->step) < (unsigned)(m->h * ONE);
}

int bounds(void)
{
    for (int z = 0; z <= 200; z += 25)
        for (int angle = -180; angle <= 180; ++angle) {
            int a, b, c, d;
            CHECK(camera_ptz_set(z,0,0,angle) == ESP_OK);
            camera_ptz_get(&a,&b,&c,&d);
            CHECK(a == z && b == 0 && c == 0 && d == angle);
            if (angle % 90 == 0) continue;
            for (int step = 1; step <= 2; ++step) {
                roll_map_t m = roll_map(atomic_load(&ptz_request), step);
                CHECK(m.w <= W && m.h <= H && m.start >= 0 && m.start+(m.h-1)*W+m.w <= W*H);
                for (int line = 0; line < H; line += step) {
                    roll_row_t r = roll_row(&m, line);
                    CHECK(r.left >= 0 && r.right <= W/step && r.left <= r.right);
                    if (r.left == r.right) {
                        CHECK(!inside(&m,&r, W/step/2));
                        continue;
                    }
                    CHECK(inside(&m,&r,r.left) && inside(&m,&r,r.right-1));
                    CHECK(!r.left || !inside(&m,&r,r.left-1));
                    CHECK(r.right == W/step || !inside(&m,&r,r.right));
                }
            }
        }
    return 0;
}

int render(int z, int pan, int tilt, int angle)
{
    const uint8_t *out;
    CHECK(camera_ptz_set(z, pan*3600, tilt*3600, angle) == ESP_OK);
    CHECK(camera_ptz_process(input, FRAME_BYTES, &out) == ESP_OK && out == (uint8_t *)canvas);
    return 0;
}
"""


def check_frame(raw, geometry, request, step):
    """全行查黑边，在确定的像素中心对比独立算出的源图像素。"""
    z, pan, tilt, angle = request
    w, h, start, du, ds, actual_step = geometry
    s, c = math.sin(math.radians(angle)), math.cos(math.radians(angle))
    horizontal = ((1920,1080),)*5 + ((1536,864), (1280,720), (1097,618), (960,540))
    vertical = ((1920,1080),)*5 + ((1571,884), (1235,694), (1080,607), (960,540))
    a, b = horizontal[z//25], vertical[z//25]
    dims = tuple(int(x+(y-x)*s*s+.5) for x, y in zip(a,b))
    xoff = ((1920-w)*(10+pan)+10)//20
    yoff = ((1080-h)*(10-tilt)+10)//20
    if (w,h) != dims or start != 1920*yoff+xoff or step != actual_step:
        raise AssertionError((request, geometry))
    inv = max((w*abs(c)+h*abs(s))/1920, (w*abs(s)+h*abs(c))/1080)
    if z < 100:
        inv /= (.5+z/200)*c*c + (5+z//25)/9*s*s
    if abs(du-65536*inv*c) > 1 or abs(ds-65536*inv*s) > 1:
        raise AssertionError((request, geometry, inv))

    # 每个采样块的中心与裁切区域相交。用实数不等式独立求可见范围。
    count = 0
    data = memoryview(raw).cast("H")
    zero = bytes(3840)
    for y in range(0,1080,step):
        wx, wy = (step-1920), (2*y+step-1080)
        u0 = w * 32768 + int((wx*du+wy*ds)/2)
        v0 = h * 32768 + int((wy*du-wx*ds)/2)
        left, right = 0, 1920//step
        for origin, delta, limit in ((u0,du*step,w), (v0,-ds*step,h)):
            limits = (-origin/delta, (limit*65536-1-origin)/delta)
            left = max(left, math.ceil(min(limits)))
            right = min(right, math.floor(max(limits))+1)
        if left >= right:
            left = right = 0
        for row in range(y,y+step):
            pos = row*3840
            if (raw[pos:pos+2*left*step] != zero[:2*left*step] or
                    raw[pos+2*right*step:pos+3840] != zero[2*right*step:]):
                raise AssertionError(("旧画面污染黑边", request, row, left, right))
        if not right:
            continue
        count += right-left
        for i in (*range(left,right,113), right-1):
            u, v = (u0+i*du*step) >> 16, (v0-i*ds*step) >> 16
            expected = 1 + (start+v*1920+u) % 65535
            idx = y*1920+i*step
            if data[idx] != expected or (step == 2 and
               any(data[idx+j] != expected for j in (1,1920,1921))):
                raise AssertionError(("坐标映射错误", request, y, i, expected, data[idx]))
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    fixture = out / "ptz_fixture.c"
    elf = out / "ptz_fixture.elf"
    fixture.write_text(FIXTURE, encoding="utf8")
    entries = json.loads((args.build / "compile_commands.json").read_text("utf8"))
    entry = next(e for e in entries if Path(e["file"]).name == "camera_ptz.c")
    # CMake 在 Windows 对定义中的双引号加反斜杠。使用原工作目录以解析相对 include 路径。
    cmd = entry["command"].split(" -o ", 1)[0].replace('\\"', '"').split()
    env = {**os.environ, **dict.fromkeys(("TEMP", "TMP", "TMPDIR"), str(out))}
    subprocess.run(cmd + ["-fsyntax-only", entry["file"]], env=env, cwd=entry["directory"], check=True)
    subprocess.run(cmd + ["-ffunction-sections", "-fdata-sections", "-ffreestanding", "-fno-builtin",
                          "-mno-relax", "-msmall-data-limit=0", "-nostdlib", "-static",
                          "-Wl,-Ttext=0x10000,-e,test,-u,bounds,-u,render,--gc-sections", str(fixture), "-lm", "-lgcc",
                          "-o", str(elf)], env=env, cwd=entry["directory"], check=True)
    cpu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    cpu.mem_map(0, 0x1000000)
    with elf.open("rb") as stream:
        binary = ELFFile(stream)
        for segment in binary.iter_segments():
            if segment["p_type"] == "PT_LOAD":
                cpu.mem_write(segment["p_vaddr"], segment.data())
        symbols = {s.name: s["st_value"] for s in binary.get_section_by_name(".symtab").iter_symbols()}
    done = 0xffff00
    cpu.reg_write(UC_RISCV_REG_MSTATUS, 0x6000)  # 允许 F 扩展计算 PPA 浮点参数。
    def run(name, *argv):
        cpu.reg_write(UC_RISCV_REG_SP, 0xfff000)
        cpu.reg_write(UC_RISCV_REG_RA, done)
        for i, value in enumerate(argv):
            cpu.reg_write(UC_RISCV_REG_A0+i, value & 0xffffffff)
        cpu.emu_start(symbols[name], done, timeout=15000000)
        status = cpu.reg_read(UC_RISCV_REG_A0)
        if cpu.reg_read(UC_RISCV_REG_PC) != done or status:
            raise RuntimeError(f"{name} 未通过，检查 {fixture} 第 {status} 行，PC={cpu.reg_read(UC_RISCV_REG_PC):x}")
    run("test")
    run("bounds")
    paths = [ROOT / "main/camera_ptz.c", ROOT / "main/camera_ptz.h", fixture, elf]
    result = dict(mock_ppa=True, sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in paths})
    for name in ("cases", "calls", "resets", "syncs"):
        result[name] = int.from_bytes(cpu.mem_read(symbols[name], 4), "little")
    # 0 保留给黑边，非零循环图案标记每个像素的原始位置。
    size = 1920 * 1080 * 2
    pattern = struct.pack("<65535H", *range(1,65536))
    cpu.mem_write(0x800000, (pattern*32)[:size])
    samples = []
    # 前六次连续拖动，之后每个角度还要核对从块采样过渡到逐像素且保持不变。
    requests = [(100,0,0,a) for a in (-87,-86,-85,-84,-83,-82)]
    requests += [(100,0,0,-81), (100,0,0,1), (125,10,-10,45), (200,-10,10,-179),
                 (0,0,0,-89), (175,0,0,-17), (50,0,0,73), (100,0,0,-81)]
    for index, request in enumerate(requests):
        for step in ((2,) if index < 6 else (2,1,1)):
            run("render", *request)
            geometry = struct.unpack("<6i", cpu.mem_read(symbols["previous_map"],24))
            data = cpu.mem_read(symbols["canvas"],size)
            count = check_frame(data, geometry, request, step)
            samples.append(dict(request=request, step=step, pixels_sampled=count))
    result["zoom_angle_pairs"] = 361*9
    result["clipped_rows"] = 356 * 9 * (1080+540)
    result["synthetic_frames"] = samples
    print(json.dumps(result))
    (out / "ptz_geometry_test.json").write_text(json.dumps(result, indent=2), encoding="utf8")


if __name__ == "__main__":
    main()
