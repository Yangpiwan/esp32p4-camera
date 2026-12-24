/**
 * @file  KeysPhoto.cs
 * @brief 命令行诊断入口。通过 J15 的 WinUSB 接口读按键状态或试取一张诊断图。
 *
 * 【新人导读】先读 Options，确认本次是否会给设备发命令，再看 Run 如何处理结果。
 * 1.9.14 只把显式 SHOT 的照片交给本工具，SW2 和 F3 的照片由原版 AMCAP 接收。
 */
using System;
using System.IO;
using System.Threading;

sealed class Options {
    public bool Status, Test, FocusTest, ClarityTest;
    // 单次操作四选一。目录仅在常驻接收或 --test-shot 归档时使用。
    public bool Single { get { return Status || Test || FocusTest || ClarityTest; } }
    public bool SavesPhotos { get { return !Single || Test; } }
    public string DirectoryPath, Serial;

    /**
     * @brief 把参数解析为一种诊断模式并确定输出目录。
     * @param args 不含程序名。未选单次模式时持续轮询可读的槽位。
     */
    public Options(string[] args) {
        for (int i = 0; i < args.Length; i++) {
            string key = args[i];
            if (key == "--status" && !Single) Status = true;
            else if (key == "--test-shot" && !Single) Test = true;
            else if (key == "--test-focus" && !Single) FocusTest = true;
            else if (key == "--test-clarity" && !Single) ClarityTest = true;
            else if ((key == "--dir" || key == "--serial") && i + 1 < args.Length) {
                string value = args[++i];
                if (String.IsNullOrWhiteSpace(value) || value.StartsWith("--"))
                    throw new ArgumentException("请提供 " + key + " 的值。");
                if (key == "--dir" && DirectoryPath == null) DirectoryPath = Path.GetFullPath(value);
                else if (key == "--serial" && Serial == null) Serial = value;
                else throw new ArgumentException("参数重复 " + key);
            } else throw new ArgumentException("参数无效或冲突 " + key + "，用 --help 查看用法。");
        }
        if (DirectoryPath == null && SavesPhotos) {
            string pictures = Environment.GetFolderPath(Environment.SpecialFolder.MyPictures,
                                                         Environment.SpecialFolderOption.DoNotVerify);
            if (String.IsNullOrEmpty(pictures)) throw new ArgumentException("请通过 --dir 指定保存目录。");
            DirectoryPath = Path.Combine(pictures, "SC2336");
        }
    }
}

static class KeysPhoto {
    // Ctrl+C 通知常驻循环退出，当前操作仍可继续执行到检查退出标志的位置。
    static volatile bool stop = false;

    /**
     * @brief 按模式查询状态、执行一次测试或接收待确认图。
     * @param wire 由调用方管理的连接。离线用例传入 SimBoard。
     * @param opts 已完成检查的命令行选项。
     * @return 操作成功或正常结束返回 0。光学驱动缺失返回 3。其余异常交给 Main 处理。
     */
    public static int Run(IPhotoWire wire, Options opts) {
        var status = new PhotoStatus(wire);
        if (opts.ClarityTest) {
            var result = PhotoProtocol.TestClarity(wire, status);
            Console.WriteLine("{0} {1}，清晰度从 {2} 到 {3}，切换计数={4}。未拍照，非光学调焦。",
                wire.Serial, result.ClarityOn ? "已开启自动清晰增强" : "已恢复普通模式",
                status.Sharpness, result.Sharpness, result.ClarityCount);
            return 0;
        }
        if (opts.FocusTest) {
            Console.WriteLine(wire.Serial + " 请求一次自动对焦，不拍照，不计入实体长按。");
            return PhotoProtocol.TestFocus(wire, status);
        }
        if (!opts.Single) {
            Console.WriteLine(status.SupportsClarity ?
                "当前固件 SW2 长按只计数。电脑可单独请求 ISP 增强，镜头位置保持不变。" :
                "旧固件的 SW2 长按请求自动对焦，不支持软件清晰增强。");
        }
        Console.WriteLine(wire.Serial + " " + status);
        if (opts.Status) {
            if (!status.SupportsClarity)
                Console.WriteLine("清晰度分数={0}，以 AF 状态判断结果。", status.FocusScore);
            return 0;
        }
        if (!status.Initialized) throw new IOException("按键服务未就绪，请检查对应版本的固件。");
        Directory.CreateDirectory(opts.DirectoryPath);
        // SHOT 单独申请诊断帧。它不会触发 AMCAP 的 PhotoDisplay，也不增加 SW2 次数。
        if (opts.Test) {
            Console.WriteLine("将请求一次软件快门，此操作不能验证物理按键。");
            status = PhotoProtocol.TestShot(wire, status);
            Console.WriteLine(status);
            PhotoProtocol.Receive(wire, status, opts.DirectoryPath);
            return 0;
        }

        // 每隔约 150 毫秒查一次 KEY1。只有 Ready 表示能取图，Sw2 计数变化不足以触发读取。
        string last = status.ToString();
        while (!stop) {
            if (status.Ready) PhotoProtocol.Receive(wire, status, opts.DirectoryPath);
            Thread.Sleep(150);
            status = new PhotoStatus(wire);
            if (!status.Initialized) throw new IOException("按键服务尚未就绪。");
            string current = status.ToString();
            if (current != last) { Console.WriteLine(current); last = current; }
        }
        return 0;
    }

#if BOARD_LAB
    /**
     * @brief 打开指定 J15 设备，运行诊断并在退出时释放连接。
     * @return 常规结果由 Run 给出。参数、连接或单次命令异常返回 1。
     */
    static int Main(string[] args) {
        try {
            // 分清诊断槽与标准 UVC 拍照，避免用户误以为窗口已存图。
            if (Array.Exists(args, s => s == "--help" || s == "-h" || s == "/?")) {
                Console.WriteLine("SC2336_KeysPhoto.exe [--status | --test-shot | --test-clarity | --test-focus] [--dir 文件夹] [--serial 串号]");
                Console.WriteLine("无模式参数时等待诊断槽，默认存到“图片”下的 SC2336。SW2 和 F3 照片请在 AMCAP 另存。");
                Console.WriteLine("--status 只读一次状态，不取图。--test-shot 用软件触发一次并保存，不能验证按键。");
                Console.WriteLine("--test-clarity 切换一次自动清晰增强或恢复，非光学调焦。不拍照，保持切换后的模式。");
                Console.WriteLine("--test-focus 请求一次自动对焦。已合焦返回 0，未配置液体镜头驱动返回 3，其他失败返回 1。");
                Console.WriteLine("只接一台 J15。--serial 可额外核对设备串号。Ctrl+C 结束常驻。");
                return 0;
            }
            var opts = new Options(args);
            if (opts.SavesPhotos) Console.WriteLine("照片目录 " + opts.DirectoryPath);
            if (!opts.Single) {
                Console.WriteLine("正在等待诊断图。日常拍照用 AMCAP 预览后短按 SW2 或按 F3。");
                Console.WriteLine("看到“板端已确认”后再拍。按 Ctrl+C 结束。");
                Console.CancelKeyPress += (sender, e) => { e.Cancel = true; stop = true; };
            }
            string lastError = null;
            do {
                try {
                    using (var wire = new WindowsLink(opts.Serial)) {
                        if (opts.Serial == null) opts.Serial = wire.Serial;
                        return Run(wire, opts);
                    }
                } catch (Exception ex) {
                    // 自动重试限于常驻读取。单次切换或试拍的应答丢失时，盲目重发可能重复操作。
                    if (opts.Single) throw;
                    if (ex.Message != lastError) {
                        Console.Error.WriteLine(ex.Message + " 2 秒后重试。请勿将尚未保存的设备断电。");
                        lastError = ex.Message;
                    }
                    for (int i = 0; i < 20 && !stop; ++i) Thread.Sleep(100);
                }
            } while (!stop);
            return 0;
        } catch (Exception ex) {
            Console.Error.WriteLine("未完成。 " + ex.Message);
            return 1;
        }
    }
#endif
}
