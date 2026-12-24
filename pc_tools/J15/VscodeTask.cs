// VS Code 终端入口。设备筛选由 WindowsLink 负责，写入、回读、试运行和确认沿用 Client。
using System;
using System.IO;

static class VscodeTask {
    // check 只读文件，status 只查设备。只有 update 且用户输入 UPDATE 后才会写备用槽。
    public static int Main(string[] args) {
        try {
            if (args.Length != 2) return 2;
            string mode = args[0];
            if (mode != "check" && mode != "status" && mode != "update") return 2;
            byte[] app = null;
            string target = null;
            if (mode != "status") {
                app = File.ReadAllBytes(args[1]);
                target = Client.ImageName(app);
                Console.WriteLine("APP OK  " + target);
                if (mode == "check") return 0;
            }
            using (var link = new WindowsLink(mode == "status")) {
                var client = new Client(link);
                var state = client.Status();
                string current = Client.VersionOf(state);
                Console.WriteLine("J15  {0}  state={1}", current, Client.StateOf(state));
                if (mode == "status") return 0;
                if (Client.StateOf(state) != 0 || !current.StartsWith("sc2336-j15-", StringComparison.Ordinal))
                    throw new IOException("设备未处于正常运行状态，请核对设备和升级状态。");
                if (target == current) throw new IOException("版本相同，未写入。");
                Console.WriteLine("即将从 {0} 升级到 {1}。保持 J15 连接。输入 UPDATE 并回车开始，其他输入取消。", current, target);
                if (Console.ReadLine() != "UPDATE") { Console.WriteLine("已取消，未写入。"); return 1; }
                client.Changed = delegate(int progress, string step) {
                    Console.WriteLine("{0}%  {1}", progress, step);
                };
                client.Update(app, delegate {
                    // 试运行时板端还会检查发帧和锐度读取。任何一项不满足都不提交。
                    Console.WriteLine("请立即打开原版 AMCAP，预览并打开视频处理属性读取锐度。试运行共 120 秒。");
                    Console.WriteLine("正常请输入 PASS 回车确认，异常请输入 FAIL 回车请求回退。");
                    return Console.ReadLine() == "PASS";
                });
                Console.WriteLine("已确认新版本 " + target);
                return 0;
            }
        } catch (Exception error) {
            Console.Error.WriteLine("STOP " + error.Message);
            return 2;
        }
    }
}

