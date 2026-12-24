/**
 * @file  PhotoProtocol.cs
 * @brief 解析 KEY1 状态，发出独立的诊断命令，校验并归档诊断 JPEG。
 *
 * 【新人导读】从 PhotoStatus 对照 main/camera_keys.c 的 camera_keys_status() 看状态布局。
 * 接着看 TestShot → Receive → Confirm。板端就绪、电脑落盘、板端收到确认分三步。
 * 正常 SW2 拍照走 UVC，不能从这组 WinUSB 诊断接口取回 AMCAP 的照片。
 */
using System;
using System.IO;
using System.Diagnostics;
using System.Threading;

// 设备版接到 PhotoUsb.cs，离线用例接到 SimBoard。请求码决定 data 是读入还是发出。
interface IPhotoWire {
    string Serial { get; }
    void Transfer(byte code, ushort value, ushort index, byte[] data);
}

// 与板端返回的光学调焦状态编号对应。电脑请求的 ISP 增强另读 ClarityOn。
enum AutofocusState : uint { Idle, Scanning, Focused, MissingDriver, Aborted, Unreliable, Busy }

sealed class PhotoStatus {
    // Sw2 是实体短按次数。Drops、Timeouts、Acks、Tests 在 1.9.14 只描述诊断请求。
    // Ready 有效时按 Size 字节接收。Boot 区分启动周期，Ticket 辨认本次分片，Crc 校验整图。
    public readonly uint Flags, Sw1, Sw2, Drops, Frame, Size, Ticket, Crc, Boot, Timeouts, Acks, Tests;
    // Test 表示由软件请求的诊断图。它可来自真实传感器，离线模拟用例才使用合成图。
    public readonly bool Test;
    public readonly uint LongPresses, FocusScore;
    // 仅小窗用第 20 字节起的 LE32。高位表明纹理有效，序号 7 位、冲突数 8 位、分数 16 位。
    public readonly uint AssistWord;
    public bool FocusActive { get { return (Flags & 128) != 0; } }
    public bool NoFocusDriver { get { return (Flags & 256) != 0; } }
    public AutofocusState Focus { get { return (AutofocusState)((Flags >> 9) & 15u); } }

    // 旧固件不解释第 13 位以上的扩展字段。现版计数只反映电脑增强命令的处理次数，失败也计一次。
    public bool SupportsClarity { get { return (Flags & 0x8000) != 0; } }
    public bool ClarityOn { get { return SupportsClarity && (Flags & 0x2000) != 0; } }
    public bool ClarityFailed { get { return SupportsClarity && (Flags & 0x4000) != 0; } }
    public uint Sharpness { get { return SupportsClarity ? (Flags >> 16) & 255u : 0u; } }
    public uint ClarityCount { get { return SupportsClarity ? Flags >> 24 : 0u; } }
    public bool KeyDown { get { return (Flags & 3) != 0; } }

    // 分数仅供诊断。只有设备报告完成且驱动存在，才显示合焦。
    public string FocusDescription() {
        switch (Focus) {
            case AutofocusState.Idle: return "空闲";
            case AutofocusState.Scanning: return "扫描中";
            case AutofocusState.Focused: return NoFocusDriver || FocusActive ? "状态不一致，无法确认合焦" : "已合焦";
            case AutofocusState.MissingDriver: return "未配置液体镜头驱动，未执行光学调焦";
            case AutofocusState.Aborted: return "驱动失败或已中止";
            case AutofocusState.Unreliable: return "无可靠焦点";
            case AutofocusState.Busy: return "忙";
            default: return "未知状态 " + (uint)Focus;
        }
    }
    // Ready 已可读取。Busy 包括等帧、复制和待确认三个阶段。Initialized 仅表示按键服务已启动。
    public bool Ready { get { return (Flags & 16) != 0; } }
    public bool Busy { get { return (Flags & (8 | 16 | 64)) != 0; } }
    public bool Initialized { get { return (Flags & 32) != 0; } }

    // 与固件 esp_rom_crc32_le(0, ...) 一致，状态覆盖前 92 字节，图片覆盖全部字节。
    public static uint Crc32(byte[] data, int length) {
        uint crc = 0xffffffffu;
        for (int i = 0; i < length; i++) {
            crc ^= data[i];
            for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ ((crc & 1) == 0 ? 0 : 0xedb88320u);
        }
        return ~crc;
    }

    // 需要版本、类型和校验同时匹配。空槽中的帧信息不用于分配内存或发确认。
    /**
     * @brief 读取 96 字节的小端 KEY1 状态。先核对协议和 CRC32，再解释图像信息。
     * @param wire 只使用 0x66 第 0 页。此处没有请求取图或清空槽位。
     */
    public PhotoStatus(IPhotoWire wire) {
        byte[] data = new byte[96];
        wire.Transfer(0x66, 0, 0, data);
        Func<int, uint> read = offset => BitConverter.ToUInt32(data, offset);
        if (read(0) != 0x31554353 || read(4) != 22 || read(8) != 0x32565750 ||
            read(24) != 0x3159454b || read(92) != Crc32(data, 92))
            throw new InvalidDataException("按键状态协议或 CRC32 不匹配。");
        AssistWord = read(20); Flags = read(28); Sw1 = read(32); Sw2 = read(36); Drops = read(40);
        Frame = read(44); Size = read(48); Ticket = read(52); Crc = read(56);
        Boot = read(60); Timeouts = read(64); Acks = read(68); Tests = read(72); Test = read(76) == 1;
        LongPresses = read(80); FocusScore = read(84);
        // 1 MiB 是接收器的防御性上限。1.9.14 固件给诊断 JPEG 的容量为 220 KiB。
        if (Ready && ((Flags & (8 | 64)) != 0 || Ticket == 0 || Ticket > 65535 ||
                      Size < 4 || Size > 1024 * 1024 || read(76) > 1))
            throw new InvalidDataException("图片状态、票号或长度无效，不会确认。");
    }

    // 读取和保存期间可能发生重启，不能单凭帧序号或票号认定是同一张照片。
    public bool SamePhoto(PhotoStatus next) {
        return Ready && next.Ready && Boot == next.Boot && Ticket == next.Ticket &&
               Frame == next.Frame && Crc == next.Crc && Size == next.Size && Test == next.Test;
    }

    // 新固件显示软件增强模式和当前档位。保留旧版长按对焦状态供旧设备使用。
    string LongPressDescription() {
        if (SupportsClarity)
            return String.Format(" 长按={0}次 清晰增强={1} 清晰度={2}/255 切换计数={3}（非光学调焦）{4}",
                LongPresses, ClarityOn ? "开启" : "关闭", Sharpness, ClarityCount,
                ClarityFailed ? " 上次切换失败" : "");
        return String.Format(" 长按={0}次 AF={1} 运行={2}", LongPresses, FocusDescription(), FocusActive ? 1 : 0) +
            (NoFocusDriver && Focus != AutofocusState.MissingDriver ? " 未接入调焦驱动" : "");
    }

    // 灯控仅表示板端输出电平，灯环是否实际点亮需看实物。
    public override string ToString() {
        string state = Ready ? (Test ? "软件测试待保存" : "SW2待保存") :
            (Flags & 64) != 0 ? "复制中" : (Flags & 8) != 0 ? "等下一帧" : "空闲";
        return String.Format("初始化={0} SW1={1}/{2}次 SW2={3}/短按{4}次 灯控EN={5} {6} 忙或丢弃={7} 超时={8} 已确认={9} 测试={10} 启动号={11:X8}",
            Initialized ? "就绪" : "未就绪", (Flags & 1) != 0 ? "按下" : "松开", Sw1,
            (Flags & 2) != 0 ? "按下" : "松开", Sw2, (Flags >> 2) & 1, state, Drops, Timeouts, Acks, Tests, Boot) +
            LongPressDescription() +
            (Ready ? String.Format(" 帧={0} 票={1} 字节={2} CRC32={3:X8}", Frame, Ticket, Size, Crc) : "");
    }
}

static class PhotoProtocol {
    // .NET Framework Windows x86/x64 的整数按小端存放。
    static byte[] Words(params uint[] words) {
        var data = new byte[words.Length * 4];
        Buffer.BlockCopy(words, 0, data, 0, data.Length);
        return data;
    }

    /**
     * @brief 请求一次独立的 SHOT 诊断拍摄，主机最多轮询约 8 秒。
     * @return 仅同次启动、测试次数增加一次且标记为 Test 的可读状态。超时后先查询，避免重拍。
     */
    public static PhotoStatus TestShot(IPhotoWire wire, PhotoStatus start) {
        if (!start.Initialized) throw new IOException("按键服务尚未就绪。");
        if (start.Busy) throw new IOException("已有拍照请求或待保存照片，请先用常驻模式收取。");
        // 0x544f4853 按小端传输为 SHOT。与同请求码下仅模拟硬件通知的 UVCT 分开。
        try { wire.Transfer(0x69, 0, 0, Words(start.Boot, 0x544f4853)); }
        catch (IOException ex) { Console.Error.WriteLine("软件快门结果待核实，不重发。" + ex.Message); }
        var timer = Stopwatch.StartNew();
        do {
            var now = new PhotoStatus(wire);
            if (now.Boot != start.Boot) throw new IOException("设备重新启动，软件快门未确认。");
            if (now.Timeouts != start.Timeouts) throw new IOException("板端等待有效画面超时。");
            if (now.Ready) {
                if (now.Test && now.Tests == unchecked(start.Tests + 1)) return now;
                throw new IOException("槽内照片不属于本次软件快门，保留给常驻模式。");
            }
            Thread.Sleep(60);
        } while (timer.ElapsedMilliseconds < 8000);
        throw new IOException("未收到本次测试图，请检查按键固件和相机状态，再用 --status 查询。");
    }

    /**
     * @brief 切换 ISP 增强并回读状态。检测到实体操作干扰时放弃对这次命令的归因。
     * @return 同次启动中切换成功的状态。主机等待约 3 秒，模式改变后保持，直到下次切换。
     */
    public static PhotoStatus TestClarity(IPhotoWire wire, PhotoStatus start) {
        if (!start.Initialized || !start.SupportsClarity)
            throw new IOException("按键服务未就绪或固件不支持清晰增强，未发送命令。");
        if (start.KeyDown) throw new IOException("请先松开两个按键，未发送命令。");
        try { wire.Transfer(0x6a, 0, 0, Words(start.Boot, 0x52414c43)); }
        catch (IOException ex) {
            throw new IOException("清晰增强命令未确认，未重发。先用 --status 查看当前模式。" + ex.Message, ex);
        }
        var timer = Stopwatch.StartNew();
        do {
            var now = new PhotoStatus(wire);
            if (now.Boot != start.Boot || !now.Initialized || !now.SupportsClarity)
                throw new IOException("设备重启或服务状态变化，无法确认本次清晰增强切换。");
            if (now.KeyDown || now.Sw1 != start.Sw1 || now.Sw2 != start.Sw2 ||
                now.LongPresses != start.LongPresses)
                throw new IOException("检测到实体按键操作，无法确认本次软件切换，请用 --status 查询。");
            // 切换计数只有 8 位，255 后回到 0。处理失败也会计数，还要检查失败位和模式。
            if (now.ClarityCount != start.ClarityCount) {
                if (now.ClarityCount != ((start.ClarityCount + 1) & 255u))
                    throw new IOException("切换计数跳变，无法确认本次软件切换。");
                if (now.ClarityFailed) throw new IOException("设备报告本次清晰增强切换失败。");
                if (now.ClarityOn == start.ClarityOn)
                    throw new IOException("切换计数已更新，增强模式未改变，请用 --status 核对。");
                return now;
            }
            Thread.Sleep(50);
        } while (timer.ElapsedMilliseconds < 3000);
        throw new IOException("等待清晰增强切换超时，未重发。先用 --status 查看当前模式。");
    }

    /**
     * @brief 通过 FOCS 请求一次光学调焦。没有镜头驱动时直接报告，不能用纹理分数替代结果。
     * @return 板端确认本次合焦返回 0，缺少驱动返回 3。其他无法确认的状态抛出异常。
     */
    public static int TestFocus(IPhotoWire wire, PhotoStatus start) {
        if (!start.Initialized || start.FocusActive || start.Focus == AutofocusState.Scanning)
            throw new IOException("按键服务未就绪或已有自动对焦任务。");
        wire.Transfer(0x6a, 0, 0, Words(start.Boot, 0x53434f46));
        var timer = Stopwatch.StartNew();
        bool sawScan = false;
        do {
            var now = new PhotoStatus(wire);
            if (now.Boot != start.Boot || !now.Initialized || now.LongPresses != start.LongPresses)
                throw new IOException("设备重启、服务异常或实体长按介入，本次自动对焦结果无法确认。");
            switch (now.Focus) {
                case AutofocusState.MissingDriver:
                    Console.WriteLine(now.FocusDescription());
                    return 3;
                case AutofocusState.Scanning:
                    if (!sawScan) Console.WriteLine("自动对焦扫描中。");
                    sawScan = true;
                    break;
                case AutofocusState.Focused:
                    if (now.NoFocusDriver || now.FocusActive ||
                        (!sawScan && start.Focus == AutofocusState.Focused))
                        throw new IOException("无法确认本次自动对焦结果，未采用历史状态或分数。");
                    Console.WriteLine("设备报告已合焦，清晰度分数={0}。", now.FocusScore);
                    return 0;
                case AutofocusState.Idle:
                    break;
                default:
                    throw new IOException("自动对焦未完成，" + now.FocusDescription() + "。");
            }
            Thread.Sleep(100);
        } while (timer.ElapsedMilliseconds < 30000);
        throw new IOException("30 秒内未收到本次自动对焦结果，请用 --status 查询。");
    }

    /**
     * @brief 按票号拼接一个完整 JPEG，先存盘，再向板端确认。
     * @param photo 开始分片前读取的状态。分片号从 0 算起，每片最多 4096 字节。
     * @param dir 诊断图输出目录，与 AMCAP 的“另存为”路径无关。
     * @return 校验并确认后的文件路径。确认失败时，已提交的本地文件仍然保留。
     */
    public static string Receive(IPhotoWire wire, PhotoStatus photo, string dir) {
        if (!photo.Ready) throw new InvalidOperationException("暂无可读照片。");
        var jpeg = new byte[photo.Size];
        const int chunk = 4096;
        for (int offset = 0; offset < jpeg.Length; offset += chunk) {
            byte[] part = new byte[Math.Min(chunk, jpeg.Length - offset)];
            wire.Transfer(0x67, (ushort)(offset / chunk), (ushort)photo.Ticket, part);
            Buffer.BlockCopy(part, 0, jpeg, offset, part.Length);
        }
        // 整图校验排除坏块，再读状态排除跨重启、跨票号混帧。任一步失败都不发 ACK。
        if (PhotoStatus.Crc32(jpeg, jpeg.Length) != photo.Crc) throw new InvalidDataException("照片 CRC32 不匹配。");
        if (!photo.SamePhoto(new PhotoStatus(wire))) throw new IOException("接收期间照片发生变化，取消本次保存。");
        string path = PhotoArchive.Commit(dir, wire.Serial, photo, jpeg);
        Console.WriteLine("已核对本地文件 " + path);
        Confirm(wire, photo);
        Console.WriteLine("板端已确认，可继续拍摄。");
        return path;
    }

    /**
     * @brief 用启动号、票号和整图 CRC 确认归档。最多尝试三次，每次都回读核对。
     * 若确认结果不明，保留本地文件。下次在原目录重试，避免建立第二份档案。
     */
    static void Confirm(IPhotoWire wire, PhotoStatus photo) {
        var now = new PhotoStatus(wire);
        for (int attempt = 0; attempt < 3; attempt++) {
            if (!photo.SamePhoto(now) || now.Acks != photo.Acks) break;
            try { wire.Transfer(0x68, 0, 0, Words(photo.Boot, photo.Ticket, photo.Crc)); }
            catch (IOException ex) { Console.Error.WriteLine("确认结果待核实。" + ex.Message); }
            now = new PhotoStatus(wire);
            if (now.Boot == photo.Boot && now.Acks == unchecked(photo.Acks + 1) &&
                (!now.Ready || now.Ticket != photo.Ticket)) return;
        }
        throw new IOException("本地已存，板端释放状态尚未确认。请用同一目录运行常驻模式。");
    }
}
