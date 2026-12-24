"""在 RISC-V 模拟器里执行真实保存任务，复现参数改回旧值时的失败恢复。

用法：python -B tests/profile_failure.py [riscv32-esp-elf-gcc 路径]
默认采用 build/project_description.json 的编译器。内存模拟两项 NVS 记录，
只测试保存任务的去重和状态位，不验证 Flash 耐久、芯片 CRC 或实际掉电。
"""
import json
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32
from unicorn.riscv_const import UC_RISCV_REG_SP, UC_RISCV_REG_RA, UC_RISCV_REG_A0, UC_RISCV_REG_PC


ROOT = Path(__file__).resolve().parents[1]
# 故障轮先存 A，再让 B 在主记录或工频写入后读回失败。第 3 轮回到 A，检查两键实际内容。
HARNESS = r"""
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
typedef unsigned TickType_t, SemaphoreHandle_t, nvs_handle_t, esp_err_t;
#define IQ_KEY "iq_dental"
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define NVS_READWRITE 0
#define ESP_LOGE(...) ((void)0)
#define pdPASS 1
#define portMAX_DELAY 1000
#define pdMS_TO_TICKS(x) (x)
#define xTaskCreate(...) 1
#define xSemaphoreCreateMutex() 1
#define xSemaphoreTake(...) ((void)0, 1)
#define xSemaphoreGive(...) ((void)0)
#define xTaskGetTickCount() now
#define nvs_flash_init() 0
#define nvs_open(...) 0
#define nvs_commit(...) 0
#define esp_rom_crc32_le(...) 0
static unsigned now, round_id, mode, blob_writes, meter_writes, observed;
static void edit(void);
#define vTaskDelay(...) do { if (++round_id > 3) return; edit(); } while (0)
static int nvs_set_blob(unsigned, const char *, const void *, size_t);
static int nvs_get_blob(unsigned, const char *, void *, size_t *);
static int nvs_set_u8(unsigned, const char *, uint8_t);
static int nvs_get_u8(unsigned, const char *, uint8_t *);
#include "camera_profile.c"

static record_t flash;
static uint8_t flash_meter;
static void edit(void) {
    /* 第 3 种场景只重复保存 A，验证正常去重。第 4 种场景中，在工频回读时就提交了下一次用户编辑。 */
    if (round_id == 3) {
        observed = mode == 2 || (flags & PROFILE_DIRTY) && (mode == 3 || (flags & PROFILE_ERROR));
        if (mode == 3) { now += 1300; return; }
    }
    if (profile_begin_edit()) profile_end_edit(true);
    now += 1300;
}
bool camera_iq_valid(int i, int32_t v) {return true;}
void camera_snapshot(int32_t *out, uint8_t rgb[3]) {out[IQ_LIGHT] = round_id == 2 && mode != 2 ? 7 : 4;}
uint8_t camera_meter_read(void) {return round_id == 2 && mode != 2 ? 2 : 1;}
static int nvs_set_blob(unsigned h, const char *k, const void *src, size_t n) {
    flash = *(const record_t *)src; ++blob_writes; return 0;
}
static int nvs_get_blob(unsigned h, const char *k, void *dst, size_t *n) {
    *(record_t *)dst = flash; return round_id == 2 && mode == 0;
}
static int nvs_set_u8(unsigned h, const char *k, uint8_t v) {
    flash_meter = v; ++meter_writes; return 0;
}
static int nvs_get_u8(unsigned h, const char *k, uint8_t *v) {
    *v = flash_meter;
    if (round_id == 2 && mode == 3 && profile_begin_edit()) profile_end_edit(true);
    return round_id == 2 && (mode == 1 || mode == 3);
}
int memcmp(const void *x, const void *y, size_t len) {
    const uint8_t *a=x, *b=y;
    while (len--) { if (*a != *b) return *a - *b; ++a; ++b; }
    return 0;
}
int main(unsigned scenario) {
    mode = scenario;
    last_meter = 0xff; /* 两条记录均未确认过，首次 A 必须写入两个键。 */
    available = true;
    lock = 1;
    save_task(NULL);
    return (flash.value[IQ_LIGHT]!=4) | ((flash_meter!=1)<<1) |
           ((!!(flags & (PROFILE_DIRTY|PROFILE_ERROR)))<<2) | ((!observed)<<3) |
           ((!(flags & PROFILE_STORED))<<4) |
           ((blob_writes!=(mode==2?1:3))<<5) |
           ((meter_writes!=(mode==2?1:mode==0?2:3))<<6);
}
"""


def replay(elf, scenario):
    """每次从同一份初始镜像启动，返回任务结束时检查失败的位图。"""
    cpu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    cpu.mem_map(0x1000, 0x40000)
    for segment in elf.iter_segments():
        if segment["p_type"] == "PT_LOAD":
            cpu.mem_write(segment["p_vaddr"], segment.data())
    cpu.reg_write(UC_RISCV_REG_SP, 0x40000)
    cpu.reg_write(UC_RISCV_REG_RA, 0x2000)
    cpu.reg_write(UC_RISCV_REG_A0, scenario)
    cpu.emu_start(elf["e_entry"], 0x2000, count=200000)
    if cpu.reg_read(UC_RISCV_REG_PC) != 0x2000:
        raise RuntimeError("Save task did not finish")
    return cpu.reg_read(UC_RISCV_REG_A0)


def main():
    """编译隔离的保存任务，模拟两次失败类型和写入期间再次编辑。"""
    cc = sys.argv[1] if len(sys.argv) > 1 else json.loads(
        (ROOT / "build/project_description.json").read_text(encoding="utf8"))["c_compiler"]
    with TemporaryDirectory() as folder:
        test = Path(folder)
        (test / "freertos").mkdir()
        for header in ("freertos/FreeRTOS.h", "freertos/semphr.h", "freertos/task.h",
                       "nvs.h", "nvs_flash.h", "esp_rom_crc.h", "esp_log.h"):
            (test / header).touch()
        (test / "test.c").write_text(HARNESS, encoding="utf8")
        subprocess.run([cc, "-Imain", "-I", str(test), "-march=rv32imafc_zicsr_zifencei",
                        "-mabi=ilp32f", "-O2", "-ffreestanding", "-fno-builtin",
                        "-fno-pic", "-msmall-data-limit=0", "-mno-relax", "-nostdlib",
                        "-static", "-ffunction-sections", "-fdata-sections",
                        "-Wl,--gc-sections,-Ttext=0x10000,-e,main", str(test / "test.c"),
                        "-o", str(test / "test.elf")], cwd=ROOT, check=True)
        with (test / "test.elf").open("rb") as image:
            elf = ELFFile(image)
            failures = 0
            for scenario, label in enumerate(("profile_read", "meter_read", "no_fault", "edit_during_save")):
                rc = replay(elf, scenario)
                print(f"{label}: failures=0x{rc:02x}")
                failures |= rc
            if failures:
                raise SystemExit("bits 0..6: profile, meter, final flags, failure flags, stored, profile writes, meter writes")


if __name__ == "__main__":
    main()
