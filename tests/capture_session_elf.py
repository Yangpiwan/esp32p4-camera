"""在编译好的 P4 固件上模拟停流重开，验证旧请求不会消耗新会话首帧。"""
import sys
from pathlib import Path
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32, UC_HOOK_CODE, UC_HOOK_MEM_READ
from unicorn.riscv_const import (
    UC_RISCV_REG_A0 as A0, UC_RISCV_REG_RA as RA, UC_RISCV_REG_SP as SP,
    UC_RISCV_REG_GP as GP, UC_RISCV_REG_PC as PC,
)


def main(path):
    """直接运行固件的取图函数，模拟硬件和系统调用，允许命令行指定待核验的 ELF。"""
    cpu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    with path.open("rb") as file:
        elf = ELFFile(file)
        symbols = {s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
        for start, size in [(0x40000000, 0x200000), (0x4ff00000, 0x100000),
                            (0x4fc00000, 0x100000), (0x200000, 0x200000)]:
            cpu.mem_map(start, size)
        for section in elf.iter_sections():
            if section["sh_flags"] & 2 and section["sh_type"] != "SHT_NOBITS" and 0x40000000 <= section["sh_addr"] < 0x50000000:
                cpu.mem_write(section["sh_addr"], section.data())
    cpu.reg_write(GP, symbols["__global_pointer$"])
    src, dst, info, end = 0x220000, 0x230000, 0x240000, 0x3fff00
    sample = b"new-frame"
    tick = 0

    def system_call(emu, pc, size, name):
        """锁总能拿到，每次读时钟前进一格，保证等待重复帧的调用有界。"""
        nonlocal tick
        result = 1
        if name == "memcpy":
            result = emu.reg_read(A0)
            data = emu.mem_read(emu.reg_read(A0 + 1), emu.reg_read(A0 + 2))
            emu.mem_write(result, bytes(data))
        elif name == "xTaskGetTickCount":
            tick += 1
            result = tick
        emu.reg_write(A0, result)
        emu.reg_write(PC, emu.reg_read(RA))

    for name in ("memcpy", "xQueueSemaphoreTake", "xQueueGenericSend", "xTaskGetTickCount"):
        address = symbols[name]
        if 0x4fc00000 <= address < 0x4fd00000:
            cpu.mem_write(address, b"\x67\x80\0\0")
        cpu.hook_add(UC_HOOK_CODE, system_call, name, address, address)

    def write_word(name, value):
        cpu.mem_write(symbols[name], value.to_bytes(4, "little"))

    def copy(capacity):
        """模拟 USB 请求复制一帧，返回本次实际取到的字节数。"""
        cpu.reg_write(SP, 0x3f0000)
        cpu.reg_write(RA, end)
        for i, arg in enumerate((dst, capacity, info)):
            cpu.reg_write(A0 + i, arg)
        cpu.emu_start(symbols["camera_service_copy_latest"], end, count=20000)
        assert cpu.reg_read(PC) == end, "取图没有在限定步数内返回"
        return cpu.reg_read(A0)

    switched = False

    def switch_stream(*args):
        """第一次检查预览开关时模拟停流再开并发布首帧，开关前后均为真。"""
        nonlocal switched
        if not switched:
            switched = True
            write_word("stream_epoch", 3)
            write_word("latest_info", 17)
            write_word("latest_size", len(sample))
            cpu.mem_write(src, sample)

    cpu.mem_write(symbols["service_ready"], b"\1")
    cpu.mem_write(symbols["streaming"], b"\1")
    write_word("latest_jpeg", src)
    write_word("stream_epoch", 1)
    cpu.hook_add(UC_HOOK_MEM_READ, switch_stream, None, symbols["streaming"], symbols["streaming"])
    result = copy(len(sample))
    assert switched and result == 0, f"旧会话请求误取新帧，返回 {result} 字节"
    assert copy(len(sample) - 1) == 0, "容量不足时不可消费首帧"
    assert copy(len(sample)) == len(sample) and cpu.mem_read(dst, len(sample)) == sample
    assert int.from_bytes(cpu.mem_read(info, 4), "little") == 17
    assert copy(len(sample)) == 0, "同一帧不可重复消费"
    print("PASS stream switch, short destination, new session first frame, duplicate rejection")


if __name__ == "__main__":
    main(Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / "build/function_ev_sc2336.elf")
