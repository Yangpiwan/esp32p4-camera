// 仅限试验室使用。传入已核对的源和目标 APP，既有 J15 流程只写备用槽。
// 两次身份校验之间，必须由系统自带的 UVC 驱动完成真实取帧、解码、参数回读。
using System;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
class J15UvcProof {
    static string Hash(byte[] data) {return BitConverter.ToString(data).Replace("-","");}
    [STAThread] public static int Main(string[] args) {
        try {
            if(args.Length!=4 || args[0]!="--trial-ED6325") throw new ArgumentException("Require exact images");
            var active=File.ReadAllBytes(args[1]);
            var next=File.ReadAllBytes(args[2]);
            Client.CheckImage(active);Client.CheckImage(next);
            using(var sha=SHA256.Create()){
                string digest=Hash(sha.ComputeHash(next));
                if(!String.Equals(digest,args[3],StringComparison.OrdinalIgnoreCase))throw new IOException("Destination mismatch");
                Console.WriteLine("BIN "+digest);
            }
            using(var wire=new WindowsLink()){
                var client=new Client(wire);var s=client.Status();
                if(Client.StateOf(s)!=0 || (Client.FlagsOf(s)&24)!=0 || Client.VersionOf(s)!=Client.ImageName(active)
                    || !active.Skip(176).Take(32).SequenceEqual(s.Skip(56).Take(32)))throw new IOException("Not the verified running image or settings not saved");
                Console.WriteLine("BEFORE "+Client.VersionOf(s)+" "+Hash(s.Skip(56).Take(32).ToArray()));
                client.Update(next,delegate{
                    try{
#if BOOT_COLOR_CHECK
                        // 试运行第一次开流前单独核对 NVS。始终执行原视频及控制验证。
                        bool boot=false;
                        for(int i=0;i<4 && !boot;i++){
                            try{BootColorTest.Run(false,true);boot=true;}
                            catch(Exception error){Console.WriteLine("preflight: "+error.Message);System.Threading.Thread.Sleep(350);}
                        }
                        return Lens.Inspect(Console.WriteLine) && boot;
#else
                        return Lens.Inspect(Console.WriteLine);
#endif
                    }catch(Exception e){Console.Error.WriteLine(e);return false;}
                });
                var t=client.Status();
                Console.WriteLine("AFTER "+Client.VersionOf(t)+" "+Hash(t.Skip(56).Take(32).ToArray())+" state="+Client.StateOf(t));
                return 0;
            }
        }catch(Exception ex){Console.Error.WriteLine(ex);return 1;}
    }
}
