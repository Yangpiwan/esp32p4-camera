/**
 * @file  OfflineTests.cs
 * @brief 用模拟设备和合成 JPEG 检查诊断程序的成功路径、错误处理及文件保留。
 *
 * 【新人导读】SimBoard 实现与真机相同的 IPhotoWire 调用接口。这里的图像、按键和调焦结果均为测试输入。
 * Suite 还覆盖历史 SW2 槽位协议，不能据此推断 1.9.11 会在按键时暂存照片。
 */
using System;
using System.IO;
using System.Drawing;
using System.Drawing.Imaging;
using System.Linq;
using System.Text;

sealed class SimBoard : IPhotoWire {
    public string Serial { get { return "SC2336-FA1122"; } }
    // 下列开关模拟不同故障。LoseAck 是设备没收到确认，LoseAckReply 是设备已处理但应答丢失。
    public bool Ready, Test, BadStatus, BadJpeg, Reboot, LoseAckReply, LoseAck, Clash, FailChunk;
    public bool NoDriver, SimulateScan;
    public uint ExtraFlags, ClarityReply, KeyActivity;
    bool clarityQueued;
    public uint Score, LongPresses, AfState, AfResult = 3;
    public uint Ack, Shots, Frame, Boot = 0xabcdef01, Ticket = 0x1234;
    public int Queries, Chunks, Writes;
    public byte[] Jpeg;
    public string Dir;

    /** @brief 保存本次合成帧和临时输出目录，测试结束后由 Main 清理。 */
    public SimBoard(string dir, byte[] jpeg) { Dir = dir; Jpeg = jpeg; }

    /** @brief 把模拟照片设为可读，返回接收器实际解析出的 KEY1 状态。 */
    public PhotoStatus NewPhoto(uint frame) {
        Frame = frame;
        Ready = true;
        return new PhotoStatus(this);
    }

    /** @brief 按命令生成状态、切分 JPEG、模拟确认或状态切换。异常路径通过故障开关注入。 */
    public void Transfer(byte code, ushort value, ushort index, byte[] data) {
        Action<bool> check = ok => { if (!ok) throw new Exception("错误传输 " + code); };
        uint crc = PhotoStatus.Crc32(Jpeg, Jpeg.Length);
        if (code != 0x67) check(value == 0 && index == 0);
        if (code == 0x66) {
            Queries++;
            check(data.Length == 96);
            Action<int, uint> put = (offset, x) => Buffer.BlockCopy(BitConverter.GetBytes(x), 0, data, offset, 4);
            // 故意保留一次旧状态，验证程序不能把命令发出当成切换完成。
            if (clarityQueued && Queries >= 3) {
                clarityQueued = false;
                ExtraFlags = ClarityReply;
                if (Clash) LongPresses++;
                if (Reboot) Boot++;
                if (KeyActivity == 1) put(32, 1);
                if (KeyActivity == 2) put(36, 1);
            }
            put(0, 0x31554353); put(4, 22); put(8, 0x32565750); put(24, 0x3159454b);
            put(28, (Ready ? 48u : 32u) | (AfState == 1 ? 128u : 0u) |
                    (NoDriver ? 256u : 0u) | (AfState << 9) | ExtraFlags);
            put(80, LongPresses); put(84, Score);
            if (AfState == 1 && SimulateScan && Writes > 0) AfState = AfResult;
            put(44, Frame); put(48, (uint)Jpeg.Length); put(52, Ticket); put(56, crc); put(60, Boot);
            put(68, Ack); put(72, Shots); put(76, Test ? 1u : 0u);
            put(92, PhotoStatus.Crc32(data, 92));
            if (BadStatus) data[30] ^= 1;
        } else if (code == 0x67) {
            int first = value * 4096;
            check(Ready && value == Chunks && index == Ticket && data.Length == Math.Min(4096, Jpeg.Length - first));
            Chunks++;
            if (FailChunk) throw new IOException("模拟短读");
            Buffer.BlockCopy(Jpeg, first, data, 0, data.Length);
            if (BadJpeg) data[0] ^= 1;
            if (Reboot && value == 0) Boot++;
        } else if (code == 0x68) {
            Writes++;
            check(Ready && data.Length == 12 && BitConverter.ToUInt32(data, 0) == Boot &&
                  BitConverter.ToUInt32(data, 4) == Ticket && BitConverter.ToUInt32(data, 8) == crc);
            string mask = (Test ? "*_TEST_" : "*_SW2_") + Boot.ToString("X8") + "_F" + Frame.ToString("D10") + "_*.jpg";
            // 先确认本地存在唯一且字节相同的文件，再模拟板端释放槽位。
            var files = Directory.GetFiles(Dir, mask);
            check(files.Length == 1 && File.ReadAllBytes(files[0]).SequenceEqual(Jpeg));
            if (LoseAck) throw new IOException("模拟 ACK 未送达");
            Ack++; Ready = false;
            if (LoseAckReply) throw new IOException("模拟 ACK 应答丢失");
        } else if (code == 0x69) {
            Writes++;
            check(!Ready && data.Length == 8 && BitConverter.ToUInt32(data, 0) == Boot &&
                  BitConverter.ToUInt32(data, 4) == 0x544f4853);
            Ready = true; Frame++; Test = !Clash;
            if (Test) Shots++;
        } else if (code == 0x6a) {
            Writes++;
            if (data.Length == 8 && BitConverter.ToUInt32(data, 4) == 0x52414c43) {
                check(Writes == 1 && BitConverter.ToUInt32(data, 0) == Boot);
                clarityQueued = true;
                return;
            }
            check(AfState != 1 && data.Length == 8 && BitConverter.ToUInt32(data, 0) == Boot &&
                  BitConverter.ToUInt32(data, 4) == 0x53434f46);
            AfState = SimulateScan ? 1u : AfResult;
            if (Clash) LongPresses++;
            if (Reboot) Boot++;
        } else throw new Exception("意外指令");
    }
}

static class OfflineTests {
    /** @brief 检查一项断言，失败则终止本轮测试。 */
    static void Check(bool ok) { if (!ok) throw new Exception("断言失败"); }

    /** @brief 要求操作明确失败。异常类型不符或未报错都让测试失败。 */
    static void Reject(Action action) {
        try { action(); }
        catch (IOException) { return; }
        catch (InvalidDataException) { return; }
        catch (ArgumentException) { return; }
        throw new Exception("应失败但操作成功");
    }

    /** @brief 生成指定像素宽度、固定 1080 像素高的 JPEG，供正常及尺寸错误用例使用。 */
    static byte[] Image(int width) {
        using (var bitmap = new Bitmap(width, 1080))
        using (var buffer = new MemoryStream()) {
            bitmap.Save(buffer, ImageFormat.Jpeg);
            return buffer.ToArray();
        }
    }

    /** @brief 验证驱动缺失、扫描成功和中断时的返回状态，同时确认没有领取待保存的图。 */
    static void CheckFocus(string dir, byte[] jpeg) {
        Reject(() => new Options(new[] {"--test-focus", "--test-shot"}));
        Reject(() => new Options(new[] {"--status", "--test-focus"}));
        var opts = new Options(new[] {"--test-focus"});
        Check(opts.FocusTest && opts.Single && opts.DirectoryPath == null);
        var missing = new SimBoard(dir, jpeg) { Ready = true, Score = 200, LongPresses = 3, NoDriver = true };
        var text = new StringWriter();
        var original = Console.Out;
        try {
            Console.SetOut(text);
            Check(KeysPhoto.Run(missing, opts) == 3);
        } finally { Console.SetOut(original); }
        Check(text.ToString().Contains("未配置液体镜头驱动，未执行光学调焦") && !text.ToString().Contains("已合焦"));
        Console.Write(text);
        Check(missing.Queries == 2 && missing.Writes == 1 && missing.Ready && missing.Shots == 0 &&
              missing.Chunks == 0 && missing.Ack == 0 && missing.LongPresses == 3);
        Check(KeysPhoto.Run(missing, new Options(new[] {"--status"})) == 0 && missing.Writes == 1);
        var board = new SimBoard(dir, jpeg) { Score = 222, LongPresses = 3, SimulateScan = true, AfResult = 2 };
        Check(KeysPhoto.Run(board, opts) == 0);
        Check(board.Queries == 3 && board.Writes == 1 && board.LongPresses == 3 &&
              board.Shots == 0 && board.Ack == 0 && board.Chunks == 0);
        var state = new PhotoStatus(board);
        Check(state.LongPresses == 3 && !state.FocusActive && !state.NoFocusDriver &&
              state.Focus == AutofocusState.Focused && state.FocusScore == 222);
        foreach (var fail in new[] {
            new SimBoard(dir, jpeg) { AfState = 1 },
            new SimBoard(dir, jpeg) { AfResult = 4 },
            new SimBoard(dir, jpeg) { AfResult = 5, Score = 999 },
            new SimBoard(dir, jpeg) { AfResult = 6 },
            new SimBoard(dir, jpeg) { AfResult = 12 },
            new SimBoard(dir, jpeg) { AfResult = 2, NoDriver = true },
            new SimBoard(dir, jpeg) { AfResult = 2, AfState = 2 },
            new SimBoard(dir, jpeg) { AfResult = 2, Reboot = true },
            new SimBoard(dir, jpeg) { AfResult = 2, Clash = true }
        }) {
            Reject(() => KeysPhoto.Run(fail, opts));
            Check(fail.Writes == (fail.AfState == 1 ? 0 : 1) && fail.Shots == 0 && fail.Chunks == 0 && fail.Ack == 0);
        }
        Check(Directory.GetFiles(dir).Length == 0);
    }

    /** @brief 暂存一次命令的控制台输出，用于检查实际提示，异常时也恢复标准输出。 */
    static string ClarityOutput(SimBoard board, Options opts) {
        var text = new StringWriter();
        var original = Console.Out;
        try {
            Console.SetOut(text);
            Check(KeysPhoto.Run(board, opts) == 0);
        } finally { Console.SetOut(original); }
        return text.ToString();
    }

    // 高字节从 255 回绕到 0。旧失败位在新结果到达前保留，不应误报本次失败。
    /** @brief 核对增强与恢复、跨启动干扰、按键冲突、计数回绕以及超时时的拒绝路径。 */
    static void CheckClarity(string dir, byte[] jpeg) {
        var opts = new Options(new[] { "--test-clarity", "--serial", "SC2336-FA1122" });
        Check(opts.Single && opts.DirectoryPath == null);
        foreach (string action in new[] { "--test-clarity", "--test-shot", "--test-focus", "--status" }) {
            Reject(() => new Options(new[] { action, "--test-clarity" }));
            Reject(() => new Options(new[] { "--test-clarity", action }));
        }
        var status = new Options(new[] { "--status" });
        var legacy = new SimBoard(dir, jpeg) { ExtraFlags = 0xffff6000 };
        Check(!ClarityOutput(legacy, status).Contains("清晰增强"));
        Reject(() => KeysPhoto.Run(legacy, opts));
        Check(legacy.Writes == 0);
        var current = new SimBoard(dir, jpeg) { Ready = true, NoDriver = true, AfState = 3,
            LongPresses = 11, ExtraFlags = 0xff34c000, ClarityReply = 0x00ffa000 };
        string before = ClarityOutput(current, status);
        Check(current.Writes == 0 && before.Contains("52") && before.Contains("失败") &&
              before.Contains("非光学调焦") && !before.Contains("未配置液体镜头"));
        current.Queries = 0;
        string after = ClarityOutput(current, opts);
        Check(after.Contains("开启") && after.Contains("255") && !after.Contains("已合焦"));
        Check(current.Writes == 1 && current.Queries >= 3 && current.LongPresses == 11 &&
              current.Shots == 0 && current.Ready && current.Chunks == 0 && current.Ack == 0);
        var restore = new SimBoard(dir, jpeg) { ExtraFlags = 0x08ffa000, ClarityReply = 0x09008000 };
        Check(ClarityOutput(restore, opts).Contains("恢复") && restore.Writes == 1);

        foreach (uint flags in new uint[] { 0x00348001, 0x00348002 }) {
            var down = new SimBoard(dir, jpeg) { ExtraFlags = flags };
            Reject(() => KeysPhoto.Run(down, opts));
            Check(down.Writes == 0);
        }
        foreach (var fail in new[] {
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ffa000, Reboot = true },
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ffa000, Clash = true },
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ffa000, KeyActivity = 1 },
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ffa000, KeyActivity = 2 },
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ffa002 }, // 仍按着 SW2
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ff2000 }, // 能力消失
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ffe000 }, // 明确失败
            new SimBoard(dir, jpeg) { ClarityReply = 0x01ff8000 }, // 模式未翻转
            new SimBoard(dir, jpeg) { ClarityReply = 0x02ffa000 }, // 计数多跳
            new SimBoard(dir, jpeg) { ClarityReply = 0x00348000 }  // 未处理，超时
        }) {
            fail.ExtraFlags = 0x00348000;
            Reject(() => KeysPhoto.Run(fail, opts));
            Check(fail.Writes == 1 && fail.Shots == 0 && fail.Chunks == 0 && fail.Ack == 0);
        }
        Check(Directory.GetFiles(dir).Length == 0);
        Console.WriteLine("PASS 清晰增强与恢复、排队回读、回绕、旧版保护、实体干扰、失败和超时。");
    }

    /** @brief 在独立目录依次测试命令解析、图像归档和失败恢复。只读查询不能改动设备状态。 */
    static void Suite(string dir) {
        var jpeg = Image(1920);
        CheckClarity(dir, jpeg);
        CheckFocus(dir, jpeg);
        Check(jpeg.Length > 4096 && jpeg.Length % 4096 != 0);
        Check(PhotoStatus.Crc32(Encoding.ASCII.GetBytes("123456789"), 9) == 0xcbf43926u);
        Reject(() => new Options(new[] {"--status", "--test-shot"}));
        Reject(() => new Options(new[] {"--bad"}));
        var opts = new Options(new[] {"--test-shot", "--dir", dir, "--serial", "SC2336-FA1122"});
        Check(opts.Test && opts.Serial == "SC2336-FA1122");
        var b = new SimBoard(dir, jpeg) { Ready = true };
        KeysPhoto.Run(b, new Options(new[] {"--status"}));
        Check(b.Queries == 1 && b.Chunks == 0 && b.Writes == 0);
        Reject(() => KeysPhoto.Run(b, opts));
        Check(b.Writes == 0 && b.Chunks == 0);
        b.Ready = false;
        KeysPhoto.Run(b, opts);
        Check(b.Shots == 1 && b.Ack == 1 && b.Writes == 2 && b.Chunks == (jpeg.Length + 4095) / 4096);
        b = new SimBoard(dir, jpeg) { Clash = true };
        Reject(() => KeysPhoto.Run(b, opts));
        Check(b.Ready && b.Ack == 0 && b.Writes == 1 && b.Chunks == 0);

        // 按先后顺序模拟应答丢失和请求丢失。前者回读确认数即可，后者应保留待确认的原图。
        b = new SimBoard(dir, jpeg) { LoseAckReply = true };
        PhotoProtocol.Receive(b, b.NewPhoto(2), dir);
        Check(b.Ack == 1 && b.Writes == 1);
        b = new SimBoard(dir, jpeg) { LoseAck = true };
        Reject(() => PhotoProtocol.Receive(b, b.NewPhoto(3), dir));
        Check(b.Writes == 3 && b.Ack == 0 && b.Ready);
        b.LoseAck = false; b.Chunks = 0;
        string stored = PhotoProtocol.Receive(b, new PhotoStatus(b), dir);
        Check(b.Ack == 1 && Directory.GetFiles(dir, "*.jpg").Length == 3);

        // 模拟同名文件内容不同，不能覆盖，也不能错误确认。
        File.WriteAllText(stored, "KEEP");
        b = new SimBoard(dir, jpeg);
        Reject(() => PhotoProtocol.Receive(b, b.NewPhoto(3), dir));
        Check(b.Ack == 0 && File.ReadAllText(stored) == "KEEP");
        b = new SimBoard(dir, jpeg) { BadStatus = true };
        Reject(() => new PhotoStatus(b));
        b.BadStatus = false; b.Ticket = 0;
        Reject(() => b.NewPhoto(4));
        b.Ticket = 0x10000;
        Reject(() => b.NewPhoto(4));
        foreach (var fail in new[] {
            new SimBoard(dir, jpeg) { BadJpeg = true },
            new SimBoard(dir, jpeg) { Reboot = true },
            new SimBoard(dir, jpeg) { FailChunk = true },
            new SimBoard(dir, Image(640)),
            new SimBoard(dir, new byte[] { 0xff, 0xd8, 0, 0, 0xff, 0xd9 }),
            new SimBoard(dir, new byte[1048577])
        }) {
            Reject(() => PhotoProtocol.Receive(fail, fail.NewPhoto(5), dir));
            Check(fail.Writes == 0 && fail.Ready);
        }
        b = new SimBoard(dir, jpeg);
        Reject(() => PhotoProtocol.Receive(b, b.NewPhoto(6), stored));
        Check(b.Writes == 0 && Directory.GetFiles(dir).Length == 3);
    }

    /** @brief 在唯一的临时目录运行模拟用例，结束时清理合成文件。退出码 0 仅表示该套离线测试通过。 */
    static int Main() {
        string dir = Path.Combine(Path.GetTempPath(), "SC2336_Sim_" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try {
            Suite(dir);
            Console.WriteLine("PASS 离线模拟通过。无实机连接、预览或拍摄。");
            return 0;
        } catch (Exception ex) {
            Console.Error.WriteLine(ex);
            return 1;
        } finally {
            foreach (string file in Directory.GetFiles(dir)) File.Delete(file);
            Directory.Delete(dir);
        }
    }
}
