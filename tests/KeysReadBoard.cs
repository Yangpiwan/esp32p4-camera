// 这是实板查询入口。参数是要比对的本地 APP 镜像，读出设备状态后核对版本与标识，不负责写入镜像。
// 只用 J15 查询设备描述。对照发布的 APP 版本、ELF 标识、槽状态和参数保存状态。
using System;
using System.IO;
using System.Linq;
class KeysReadBoard {
    static int Main(string[] args) {
        if (args.Length!=1) return 2;
        byte[] image = File.ReadAllBytes(args[0]);
        Client.CheckImage(image);
        using(var wire = new WindowsLink(true)){
            var info = new Client(wire).Status();
            Console.WriteLine("SC2336-ED6325  {0}  state={1}  flags=0x{2:X8}  elf={3}",Client.VersionOf(info),
                Client.StateOf(info),Client.FlagsOf(info),BitConverter.ToString(info,56,32).Replace("-",""));
            return Client.VersionOf(info)==Client.ImageName(image) &&
                image.Skip(176).Take(32).SequenceEqual(info.Skip(56).Take(32)) &&
                Client.StateOf(info)==0 && (Client.FlagsOf(info)&24)==0 ? 0 : 1;
        }
    }
}
