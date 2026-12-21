// Windows 上位机协议。默认程序只允许标准输入输出的板端模拟器。
// 裸 APP 的内部 SHA、目标项目和传输 SHA 分开检查。每个命令只允许一个未完成的应答。
using System;
using System.IO;
using System.Text;
using System.Security.Cryptography;
using System.Threading;

// 只有兼容新版的预览连接使用 EP0。旧设备及固件更新继续使用既有批量协议。
interface IPreviewTransport {
    byte[] Query(uint op,uint at);
    bool SetColor(byte[] rgb);
}
interface ILink : IDisposable {
    byte[] Exchange(byte[] request);
    void Reconnect();
}
sealed class Offline : ILink {
    readonly Stream input=Console.OpenStandardInput(),output=Console.OpenStandardOutput();
    public byte[] Exchange(byte[] frame) {
        output.Write(frame,0,frame.Length);output.Flush();
        byte[] response=new byte[96];
        int pos=0;
        while(pos<96) {
            int n=input.Read(response,pos,96-pos);
            if(n==0) throw new EndOfStreamException("Device removed");
            pos+=n;
        }
        return response;
    }
    public void Reconnect(){}
    public void Dispose(){}
}
sealed partial class Client {
    const uint Magic=0x31554353;
    readonly ILink link;
    readonly uint id;
    static readonly string[] errors={"OK","FORMAT","STATE","IMAGE","SEQUENCE","WRITE","INTEGRITY","BOOT","PROOF"};
    public Client(ILink wire) {
        link=wire;
        byte[] b=new byte[4];
        using(var rng=RandomNumberGenerator.Create())rng.GetBytes(b);
        id=Read(b,0)|1u;
    }
    static void Put(byte[] b,int at,uint v){Buffer.BlockCopy(BitConverter.GetBytes(v),0,b,at,4);}
    static uint Read(byte[] b,int at){return BitConverter.ToUInt32(b,at);}
    static bool Equal(byte[] a,int x,byte[] b,int y,int n){
        for(int k=0;k<n;k++)if(a[k+x]!=b[k+y])return false;
        return true;
    }
    // 与 esp_rom_crc32_le 相同的 CRC32。跳过请求头内的 CRC 自身。
    static uint Crc(byte[] b,int n,bool request) {
        uint v=0xffffffffu;
        for(int i=0;i<n;i++){
            if(request && i>=20 && i<24)continue;
            v^=b[i];
            for(int j=0;j<8;j++)v=(v>>1)^((v&1)!=0?0xedb88320u:0u);
        }
        return ~v;
    }
    static string Name(byte[] b,int start){return Encoding.ASCII.GetString(b,start,32).Split('\0')[0];}
    byte[] Send(uint op,int at,byte[] src,int start,int n) {
        byte[] req=new byte[4096];
        Put(req,0,Magic);Put(req,4,op);Put(req,8,id);Put(req,12,(uint)at);Put(req,16,(uint)n);
        if(n>0)Buffer.BlockCopy(src,start,req,24,n);
        Put(req,20,Crc(req,24+n,true));
        var preview=link as IPreviewTransport;
        byte[] reply=(preview==null || n!=0)?null:preview.Query(op,unchecked((uint)at));
        uint expectedId=reply==null?id:0x32565750u;
        if(reply==null)reply=link.Exchange(req);
        if(reply.Length!=96 || Read(reply,0)!=Magic || Read(reply,4)!=op || Read(reply,8)!=expectedId ||
           Read(reply,92)!=Crc(reply,92,false))throw new IOException("ACK mismatch");
        uint status=Read(reply,12);
        if(status!=0)throw new IOException("device "+(status<errors.Length?errors[status]:"UNKNOWN"));
        return reply;
    }
    static void Expect(byte[] r,int phase,int at){
        if(Read(r,20)!=phase || Read(r,16)!=at)throw new IOException("Unexpected phase or offset");
    }
    // 唯一允许的镜像为 USB 单口工程，不接受全片文件、旧版 IQ3 或 C6 应用。
    public static void CheckImage(byte[] b) {
        if(b.Length<320 || b.Length>0x1e0000 || b[0]!=0xe9 || b[23]!=1 ||
           BitConverter.ToUInt16(b,12)!=0x12 || Read(b,32)!=0xabcd5432 ||
           Name(b,80)!="function_ev_sc2336" || !Name(b,48).StartsWith("sc2336-j15-",StringComparison.Ordinal))
            throw new IOException("Wrong image family");
        using(var sha=SHA256.Create())
            if(!Equal(b,b.Length-32,sha.ComputeHash(b,0,b.Length-32),0,32))throw new IOException("Image SHA mismatch");
    }
    // 选槽后等待原接口重枚举。新版本和 ELF 摘要均正确，且收到出图和参数证据才允许确认。
    public Action<int,string> Changed;
    void Step(int n,string text){ if(Changed!=null)Changed(n,text); }
    public static string ImageName(byte[] b){CheckImage(b);return Name(b,48);}
    // 扩展命令共用序列号、CRC 和应答，偏移字段返回 RGB 或无线状态。
    public uint Control(uint op,byte[] value){
        if(op<9||op>16||value==null||value.Length>4000)throw new ArgumentException("命令参数不正确");
        return Read(Send(op,0,value,0,value.Length),16);
    }
    public byte[] Rgb(byte[] rgb){
        var preview=link as IPreviewTransport;
        bool verify=rgb!=null && preview!=null && preview.SetColor(rgb);
        uint v=rgb==null||verify?Control(9,new byte[0]):Control(10,rgb);
        byte[] b={(byte)v,(byte)(v>>8),(byte)(v>>16)};
        for(int j=0;j<3;j++)if(b[j]>100||(rgb!=null&&b[j]!=rgb[j]))throw new IOException("RGB 通道未正确回读");
        return b;
    }
    // 电源包不含 APP 版本和摘要。校验序号，防止把迟到的旧应答当实时值。
    public uint SupplyFlags{get;private set;}
    public uint[] Supply(uint seq){
        var r=Send(17,unchecked((int)seq),null,0,0);
        if(Read(r,20)!=0 || Read(r,16)!=seq)throw new IOException("电源记录序号不匹配");
        uint[] f=new uint[16];
        for(int i=0;i<f.Length;i++)f[i]=Read(r,24+i*4);
        bool onlyV=f[1]==7||f[1]==8;
        if(f[0]!=0x31525750 || f[1]>8 || f[4]>32 || f[4]>f[3] ||
           ((f[1]==2 || onlyV) && (f[5]!=seq || f[9]<3500 || f[9]>5700 || (onlyV?f[10]!=65535:f[10]>3000) ||
           (seq==0 && ((f[2]&1)==0 || f[15]>1500)) ||
           (seq!=0 && (f[6]==0 || f[6]>seq || f[11]<3500 || f[11]>f[9] || f[12]<f[9] ||
             f[12]>5700 || (onlyV?(f[13]!=65535 || f[14]!=65535):(f[13]>f[10] || f[14]<f[10] || f[14]>3000)) || f[15]<2 || f[15]>300 ||
             unchecked(f[8]-f[7])>62000)))))throw new IOException("电源记录校验失败");
        SupplyFlags=FlagsOf(r);
        return f;
    }
    public byte[] Status(){return Send(1,0,null,0,0);}
    public static string VersionOf(byte[] r){return Name(r,24);}
    public static uint StateOf(byte[] r){return Read(r,20);}
    public static uint FlagsOf(byte[] r){return Read(r,88);}
    public void Update(byte[] b,Func<bool> inspect) {
        CheckImage(b);
        var first=Send(1,0,null,0,0);
        Expect(first,0,0);
        if(!Name(first,24).StartsWith("sc2336-j15-",StringComparison.Ordinal) ||
           Name(first,24)==Name(b,48))throw new IOException("Wrong device or same version");
        Console.Error.WriteLine("START {0} -> {1}",Name(first,24),Name(b,48));
        byte[] info=new byte[324];
        Put(info,0,(uint)b.Length);
        using(var sha=SHA256.Create())Buffer.BlockCopy(sha.ComputeHash(b),0,info,4,32);
        Buffer.BlockCopy(b,0,info,36,288);
        int at=0;
        bool sending=false;
        try{
            Step(4,"准备备用分区");
            Expect(Send(2,0,info,0,info.Length),1,0);sending=true;
            while(at<b.Length){
                int n=Math.Min(4000,b.Length-at);
                Expect(Send(3,at,b,at,n),1,at+n);
                at+=n;
                Step(6+(int)(69L*at/b.Length),"正在写入   "+(at+1023)/1024+" / "+(b.Length+1023)/1024+" KB");
                if(at%100000==0 || at==b.Length)Console.Error.WriteLine("BYTES "+at);
            }
            Step(78,"回读设备并核对 SHA-256");
            Expect(Send(4,at,null,0,0),2,at);
            sending=false; // 切换应答丢失时必须重新查询版本，不能盲目再次提交
            Expect(Send(5,at,null,0,0),3,at);
        } catch {
            if(sending)try{Send(6,at,null,0,0);}catch(IOException){}
            throw;
        }
        Step(84,"等待相机重新连接");
        link.Reconnect();
        var trial=Send(1,0,null,0,0);
        Expect(trial,4,0);
        if(!Equal(trial,56,b,176,32) || Name(trial,24)!=Name(b,48))throw new IOException("Trial identity mismatch");
        Step(90,"验证新版本的图像与参数");
        bool accepted=inspect();
        var status=Send(1,0,null,0,0);
        Expect(status,4,0);
        if(!Equal(status,56,b,176,32))throw new IOException("Reconnected to another image");
        if(!accepted || (Read(status,88)&3)!=3){
            Expect(Send(8,0,b,176,32),3,0);
            throw new IOException("REVERT requested");
        }
        Step(97,"提交已验证版本");
        Expect(Send(7,0,b,176,32),0,0);
        var final=Send(1,0,null,0,0);
        Expect(final,0,0);
        if(!Equal(final,56,b,176,32))throw new IOException("Final identity mismatch");
        Console.Error.WriteLine("ACCEPT "+Name(final,24));
    }
    public static int Main(string[] args) {
        try{
            if(args.Length==2 && args[0]=="--check"){CheckImage(File.ReadAllBytes(args[1]));Console.Error.WriteLine("APP OK");return 0;}
            if(args.Length==2 && args[0]=="--pipe"){
                using(var wire=new Offline())new Client(wire).Update(File.ReadAllBytes(args[1]),delegate{return true;});
                return 0;
            }
#if BOARD_LAB
            if(args.Length==3 && args[0]=="--bench" && args[1]=="SC2336-ED6325"){
                using(var usb=new WindowsLink())new Client(usb).Update(File.ReadAllBytes(args[2]),delegate{
                    Console.Error.WriteLine("在 120 秒内打开 AMCap，确认画面正常并读取锐度。输入 PASS 接受，其他输入请求回退。");
                    return Console.ReadLine()=="PASS";
                });
                return 0;
            }
#endif
            Console.Error.WriteLine("Use --check APP.bin or --pipe APP.bin with tests/j15_roundtrip.py");return 1;
        } catch(Exception e) {Console.Error.WriteLine("STOP "+e.Message);return 2;}
    }
}
