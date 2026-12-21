// Windows 标准 UVC 实板验收。只连接指定 ED6325 的 MI_00，不打开 WinUSB，不启动 AMCAP。
// 默认 --output 全新目录 只读。--exercise 才写入九项并恢复，--backlight 另测标准逆光补偿。
// --frequency 读 KS 工频，配合 --exercise 才测试 50/60 Hz 的 SET 与恢复。
// Windows 只能恢复 log2 秒曝光的驱动档位。自动调节中的读数不是固定目标，不证明机内保存。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;

// 复用 NativeMjpegReceiver 的 STUDIO 路径。回调指针只在当前调用内有效，只复制明确请求的一帧。
static class FramePump
{
    internal static byte[] sample;
    internal static int requested;
    public static void Capture(IntPtr p, int n)
    {
        if (p == IntPtr.Zero || n < 4 || n > NativeReceiveStatistics.MaximumSampleBytes ||
            Interlocked.CompareExchange(ref requested,0,1) != 1) return;
        var copy = new byte[n];
        Marshal.Copy(p,copy,0,n);
        Interlocked.Exchange(ref sample,copy);
    }
}

static class WindowsUvcAcceptance
{
    const int White = 7, Gain = 9, Exposure = 10, Manual = 2, Auto = 1;
    const string Parent = @"USB\VID_303A&PID_8000\SC2336-ED6325";
    static readonly string[] names = {"brightness","contrast","hue","saturation","sharpness","gamma","color","wb","backlight","gain","exposure"};
    static readonly int[] deltas = {24,40,3000,56,64,30,0,1200,1,24,1};
    static readonly List<int> ids = new List<int>{0,1,3,4,2,5,White,Exposure,Gain};
    static readonly HashSet<int> touched = new HashSet<int>();
    static readonly List<string> failures = new List<string>(), recoveryErrors = new List<string>(), passed = new List<string>();
    static readonly List<object> events = new List<object>();
    static readonly Dictionary<int,Limits> limits = new Dictionary<int,Limits>();
    static readonly Stopwatch clock = Stopwatch.StartNew();
    static string output;
    static bool exercise,backlight,restoring;
    static volatile bool cancelled;
    static int frames = 2;
    static NativeCapture graph;
    static ProcAmp amp;
    static CameraControl cam;
    static Reading[] original;
    static StreamWriter log;
    static bool logFailure;
    static object reception;
    static string utc { get { return DateTime.UtcNow.ToString("o",CultureInfo.InvariantCulture); } }
    static string FileAt(string name) { return Path.Combine(output,name); }
    static Dictionary<string,object> Obj(params object[] pairs) { return NativeJson.Object(pairs); }

    // Windows SDK ksmedia.h 的 PROPSETID_VIDCAP_VIDEOPROCAMP，第 13 项是工频。
    // 结构包含 24 字节 KSPROPERTY 和三项 32 位数据，按 KSIDENTIFIER 的 8 字节边界补齐。
    const int PowerLine=13;
    static Guid videoAmp=new Guid("C6E13360-30AC-11D0-A18C-00A0C9118956");
    [StructLayout(LayoutKind.Sequential,Size=40)]
    struct FrequencyData {
        public Guid set;
        public uint id,operation;
        public int value;
        public uint flags,capabilities;
    }
    [ComImport,Guid("31EFAC30-515C-11D0-A9AA-00AA0061BE93"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsPropertySet {
        [PreserveSig] int Set(ref Guid set,uint id,ref FrequencyData instance,uint instanceSize,ref FrequencyData data,uint length);
        [PreserveSig] int Get(ref Guid set,uint id,ref FrequencyData instance,uint instanceSize,ref FrequencyData data,uint length,out uint copied);
        [PreserveSig] int QuerySupported(ref Guid set,uint id,out uint support);
    }
    [ComImport,Guid("28F54685-06FD-11D2-B27A-00A0C9223196"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsControl {
        [PreserveSig] int KsProperty(ref FrequencyData prop,uint length,ref FrequencyData data,uint size,out uint copied);
    }
    static IKsPropertySet properties;
    static IKsControl ks;
    static bool frequency,freqReady,freqDirty,freqAttempted;
    static FrequencyData initialFreq;
    static uint freqSupport;
    static bool AnyWrite { get { return touched.Count>0 || freqAttempted; } }

    static FrequencyData FrequencyRequest(bool write,int value,uint flags)
    {
        var data=new FrequencyData { set=videoAmp,id=PowerLine,operation=write?2u:1u,value=value,flags=flags };
        var source=data;
        uint n=(uint)Marshal.SizeOf(typeof(FrequencyData)),copied=0;
        int hr;
        if(properties!=null)hr=write ? properties.Set(ref videoAmp,PowerLine,ref source,n,ref data,n)
                                      : properties.Get(ref videoAmp,PowerLine,ref source,n,ref data,n,out copied);
        else hr=ks.KsProperty(ref source,n,ref data,n,out copied);
        Record(write?(restoring?"frequency_restore":"frequency_set"):"frequency_get",
            Obj("api",properties!=null?"IKsPropertySet":"IKsControl","property",PowerLine,"hr",hr.ToString("X8"),
                "bytes_returned",copied,"value",data.value,"flags",data.flags,"caps",data.capabilities));
        if(hr!=0 || (!write && (copied<32 || data.value<0 || data.value>3 || data.flags>2)))
            throw new IOException("Power-line "+(write?"SET":"GET")+" failed or invalid response, HRESULT "+hr.ToString("X8"));
        return data;
    }

    // 只有首次读取允许更换 KS 接口。读不回原始值时不写，不重发可能部分生效的 SET。
    static void ProbeFrequency()
    {
        properties=graph.ControlSource as IKsPropertySet;
        if(properties!=null){
            int hr=properties.QuerySupported(ref videoAmp,PowerLine,out freqSupport);
            Record("frequency_support",Obj("hr",hr.ToString("X8"),"support",freqSupport));
            if(hr==0 && (freqSupport&1)!=0){
                try { initialFreq=FrequencyRequest(false,-1,0);freqReady=true; }
                catch(IOException) { properties=null; }
            } else properties=null;
        }
        if(!freqReady){
            ks=graph.ControlSource as IKsControl;
            if(ks!=null)try { initialFreq=FrequencyRequest(false,-1,0);freqReady=true; }catch(IOException){}
        }
        if(!freqReady){
            failures.Add("KS power-line GET unavailable. No frequency SET attempted.");
            Record("frequency","unavailable");
            return;
        }
        NativeJson.WriteNew(FileAt("frequency_initial.json"),Obj("id",PowerLine,"value",initialFreq.value,
            "flags",initialFreq.flags,"capabilities",initialFreq.capabilities,"values","0=off 1=50Hz 2=60Hz 3=auto"));
        Console.WriteLine("Power-line GET {0}, flags {1}",initialFreq.value,initialFreq.flags);
    }

    static void VerifyFrequency(int value,uint flags)
    {
        // 工频是离散枚举，只允许读回目标档。允许驱动延迟生效，未提供模式位时以数值为准。
        for(int attempt=0;attempt<5;attempt++){
            Wait(120);
            var got=FrequencyRequest(false,-1,0);
            if(got.value==value && (got.flags==flags || (got.flags==0 && flags==Manual && initialFreq.flags==0)))return;
        }
        throw new IOException("Power-line readback mismatch, expected "+value+" flags "+flags);
    }
    static void RestoreFrequency()
    {
        if(freqDirty){
            uint flags=initialFreq.flags==0 ? Manual : initialFreq.flags;
            FrequencyRequest(true,initialFreq.value,flags);
            VerifyFrequency(initialFreq.value,flags);
            freqDirty=false;
        }
    }
    // 反复切换实际 IPA 配置，逐次核对 Windows 读值并检查视频是否连续。
    static void MeterCycle()
    {
        if(properties!=null && (freqSupport&2)==0)throw new IOException("Read-only power line");
        for(int i=0;i<4;i++)foreach(int n in new[]{2,0,1}){
            freqDirty=freqAttempted=true;
            FrequencyRequest(true,n,Manual);
            VerifyFrequency(n,Manual);
            Wait(i==0 ? 1550 : 300);
            VerifyFrequency(n,Manual);
            Shot("cycle_"+i+"_"+n);
        }
        RestoreFrequency();
        passed.Add("meter_cycle");
        Console.WriteLine("PASS 12 power-line switches with MJPEG");
    }

    static void ExerciseFrequency()
    {
        if(properties!=null && (freqSupport&2)==0){
            failures.Add("KS power-line control is read-only");
            return;
        }
        // 在九项测试锁定自动曝光之前执行。初值为关闭或自动时，也要恢复对应枚举。
        foreach(int v in initialFreq.value==1 ? new[]{2,1} : new[]{1,2}){
            if(cancelled)throw new OperationCanceledException();
            freqDirty=freqAttempted=true;
            FrequencyRequest(true,v,Manual);
            VerifyFrequency(v,Manual);
            Shot(v==1?"frequency_50Hz":"frequency_60Hz");
        }
        RestoreFrequency();
        passed.Add("powerline_frequency");
        Console.WriteLine("PASS power-line 50/60 Hz SET/GET and restore");
    }

    struct Reading
    {
        public int value, flags;
        public Reading(int v,int f) { value=v;flags=f; }
    }
    sealed class Limits
    {
        public int lo,hi,step,def,caps;
        public bool Allows(int n) { return n>=lo && n<=hi && (n-lo)%step==0; }
        public int Alternative(int n,int delta)
        {
            int jump=Math.Max(step,delta/step*step);
            int candidate=n>=(lo+hi)/2 ? n-jump : n+jump;
            return Allows(candidate) ? candidate : n==lo ? hi : lo;
        }
    }

    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Locate_DevNodeW(out uint node,string id,uint flags);
    [DllImport("cfgmgr32.dll",ExactSpelling=true)]
    static extern uint CM_Get_Parent(out uint parent,uint node,uint flags);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Get_Device_IDW(uint node,StringBuilder id,uint size,uint flags);

    // DirectShow 路径只含复合设备子节点，沿该节点查真实父设备，不以友好名称猜序列号。
    static NativeDevice Select(List<NativeDevice> devices)
    {
        var list=devices.FindAll(d=>d.IsP4x);
        if(list.Count!=1) throw new IOException("Expected exactly one P4 UVC device, got "+list.Count);
        var d0=list[0];
        string[] path=d0.Path.Split('#');
        if(path.Length<4 || !String.Equals(path[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase) ||
            d0.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)<0) throw new IOException("Unexpected UVC identity "+d0.Path);
        string instance=@"USB\"+path[1]+@"\"+path[2];
        uint node,parent;
        var id=new StringBuilder(512);
        if(CM_Locate_DevNodeW(out node,instance,0)!=0 || CM_Get_Parent(out parent,node,0)!=0 ||
            CM_Get_Device_IDW(parent,id,(uint)id.Capacity,0)!=0 ||
            !String.Equals(id.ToString(),Parent,StringComparison.OrdinalIgnoreCase))
            throw new IOException("USB parent identity mismatch "+id);
        Record("device",Obj("name",d0.Name,"moniker",d0.Path,"parent",id.ToString()));
        return d0;
    }

    // 异常记录不能妨碍后续独立恢复。首次写设备前另保存初始值文件。
    static void Record(string action,object data)
    {
        var row=Obj("utc",utc,"elapsed_ms",clock.ElapsedMilliseconds,"action",action,"data",data);
        events.Add(row);
        try { log.WriteLine(NativeJson.Encode(row)); }
        catch(Exception ex) {
            if(!logFailure) failures.Add("log: "+ex.Message);
            logFailure=true;
            if(!restoring) throw;
        }
    }

    static void Wait(int ms)
    {
        if(restoring){Thread.Sleep(ms);return;}
        long end=clock.ElapsedMilliseconds+ms;
        do {
            if(cancelled) throw new OperationCanceledException("Ctrl+C");
            Application.DoEvents();
            string issue=graph.PollError();
            if(!String.IsNullOrEmpty(issue)) throw new IOException(issue);
            Thread.Sleep(4);
        } while(clock.ElapsedMilliseconds<end);
    }

    static Reading Read(int id)
    {
        int value,flags;
        int hr=id==Exposure ? cam.Get(4,out value,out flags) : amp.Get(id,out value,out flags);
        if(hr!=0) throw new IOException("GET "+names[id]+" HRESULT "+hr.ToString("X8"));
        if((flags!=Manual && flags!=Auto) || !limits[id].Allows(value))
            throw new IOException("Unexpected GET "+names[id]+" "+value+"/"+flags);
        return new Reading(value,flags);
    }

    // 逆光补偿是标准属性 8。缺少该控件就标记不支持，不以伽马替代。
    static void Probe()
    {
        amp=graph.ControlSource as ProcAmp;
        cam=graph.ControlSource as CameraControl;
        if(amp==null || cam==null) throw new IOException("Missing IAMVideoProcAmp or IAMCameraControl");
        foreach(int id in ids.Concat(new[]{8}).ToArray()){
            var r=new Limits();
            int hr=id==Exposure ? cam.GetRange(4,out r.lo,out r.hi,out r.step,out r.def,out r.caps)
                                : amp.GetRange(id,out r.lo,out r.hi,out r.step,out r.def,out r.caps);
            bool ok=hr==0 && r.lo<r.hi && r.step>0 && (r.hi-r.lo)%r.step==0 &&
                (r.caps&Manual)!=0 && ((id!=White && id!=Exposure)||(r.caps&Auto)!=0);
            Record("range",Obj("name",names[id],"hr",hr.ToString("X8"),"min",r.lo,"max",r.hi,
                "step",r.step,"default",r.def,"caps",r.caps,"testable",ok));
            if(id==8 && (!ok || !backlight)){
                if(backlight && !ok) failures.Add("Backlight requested but unavailable");
                Record("backlight",!ok ? "unsupported_or_no_manual_range" : "not_requested");
                continue;
            }
            if(!ok) throw new IOException("Invalid range "+names[id]+" HRESULT "+hr.ToString("X8"));
            limits.Add(id,r);
            if(id==8) ids.Add(id);
        }
    }

    static object Values(Reading[] readings)
    {
        var data=Obj();
        foreach(int i in ids) data[names[i]]=Obj("value",readings[i].value,"flags",readings[i].flags);
        return data;
    }
    static Reading[] ReadAll(string phase)
    {
        var readings=new Reading[names.Length];
        foreach(int i in ids) readings[i]=Read(i);
        Record(phase,Values(readings));
        return readings;
    }

    // 自动白平衡下色温会变化，自动曝光时曝光和增益都会变化。其余手动值和所有模式逐项核对。
    static bool Same(int i,Reading[] expected,Reading actual)
    {
        return expected[i].flags==actual.flags && (expected[i].flags==Auto ||
            (i==Gain && expected[Exposure].flags==Auto) || expected[i].value==actual.value);
    }
    static void Verify(Reading[] expected,string phase)
    {
        var actual=ReadAll(phase);
        foreach(int i in ids) if(!Same(i,expected,actual[i]))
            throw new IOException(phase+" unexpected "+names[i]+" "+actual[i].value+"/"+actual[i].flags);
    }

    // 先记入可能被修改的集合，再进行 SET，即使返回异常也会尝试恢复。驱动值必须经 GET 确认。
    static void Set(int id,Reading desired)
    {
        if(!restoring && cancelled) throw new OperationCanceledException("Ctrl+C");
        if(!limits[id].Allows(desired.value)) throw new IOException("Out of range "+names[id]);
        touched.Add(id);
        int hr=id==Exposure ? cam.Set(4,desired.value,desired.flags) : amp.Set(id,desired.value,desired.flags);
        Record(restoring?"restore_set":"set",Obj("control",names[id],"value",desired.value,
            "flags",desired.flags,"hr",hr.ToString("X8")));
        if(hr!=0) throw new IOException("SET "+names[id]+" HRESULT "+hr.ToString("X8"));
        Wait(95);
        var got=Read(id);
        Record("readback",Obj("control",names[id],"value",got.value,"flags",got.flags));
        if(got.flags!=desired.flags || (desired.flags==Manual && got.value!=desired.value))
            throw new IOException("Readback mismatch "+names[id]+" target "+desired.value+"/"+desired.flags+" got "+got.value+"/"+got.flags);
    }

    // 等到新的原始回调才取样。JPEG 按接收字节直接落盘，解码只用于尺寸检查和图像差异统计。
    static double[] Shot(string label)
    {
        Wait(340);
        ReadAll(label+"_state");
        double[] sum=new double[4];
        for(int j=0;j<frames;j++){
            if(j!=0) Wait(65);
            Interlocked.Exchange(ref FramePump.sample,null);
            Interlocked.Exchange(ref FramePump.requested,1);
            long until=clock.ElapsedMilliseconds+2600;
            byte[] raw;
            while((raw=Interlocked.Exchange(ref FramePump.sample,null))==null){
                if(clock.ElapsedMilliseconds>until) throw new IOException("No fresh JPEG "+label);
                Wait(5);
            }
            string file=label+"_"+(j+1).ToString("D2")+".jpg";
            using(var s=new FileStream(FileAt(file),FileMode.CreateNew,FileAccess.Write))s.Write(raw,0,raw.Length);
            if(raw.Length<4 || raw[0]!=255 || raw[1]!=216 || raw[raw.Length-2]!=255 || raw[raw.Length-1]!=217)
                throw new IOException("Bad JPEG boundary "+file);
            string hash;
            using(var sha=SHA256.Create())hash=BitConverter.ToString(sha.ComputeHash(raw)).Replace("-","");
            double red=0,green=0,blue=0,y2=0;int count=0;
            using(var s=new MemoryStream(raw))
            using(var b=new Bitmap(s)){
                if(b.Width!=1920 || b.Height!=1080)throw new IOException("JPEG dimensions "+file);
                for(int y=7;y<b.Height;y+=17)for(int x=7;x<b.Width;x+=17){
                    Color c=b.GetPixel(x,y);
                    red+=c.R;green+=c.G;blue+=c.B;count++;
                    double luma=.299*c.R+.587*c.G+.114*c.B;
                    y2+=luma*luma;
                }
            }
            red/=count;green/=count;blue/=count;
            double mean=.299*red+.587*green+.114*blue;
            double spread=Math.Sqrt(Math.Max(0,y2/count-mean*mean));
            sum[0]+=red/frames;sum[1]+=green/frames;sum[2]+=blue/frames;sum[3]+=spread/frames;
            Record("original_mjpeg",Obj("file",file,"bytes",raw.Length,"sha256",hash,"mean_r",red,
                "mean_g",green,"mean_b",blue,"luma_sd",spread));
        }
        return sum;
    }

    // 每次从固定的手动基线出发，控件回读与照片对照分别记录。自动曝光允许增益随动。
    static void Case(Reading[] locked,int id,bool automatic)
    {
        string label=names[id]+(automatic?"_auto":"");
        Verify(locked,label+"_baseline");
        double[] a=Shot(label+"_before");
        var goal=(Reading[])locked.Clone();
        goal[id]=new Reading(automatic?locked[id].value:limits[id].Alternative(locked[id].value,deltas[id]),automatic?Auto:Manual);
        Set(id,goal[id]);
        double[] b=Shot(label+"_after");
        Verify(goal,label+"_verified");
        Record("comparison",Obj("name",label,"delta_mean_r",b[0]-a[0],"delta_mean_g",b[1]-a[1],
            "delta_mean_b",b[2]-a[2],"delta_luma_sd",b[3]-a[3]));
        Set(id,locked[id]);
        if(automatic && id==Exposure) Set(Gain,locked[Gain]);
        Verify(locked,label+"_reset");
        passed.Add(label);
        Console.WriteLine("PASS {0} SET/GET and JPEG pair",label);
    }

    static bool match171,sharpSweep,cycle,gainBoundary;
    static int soakSeconds;

    // 沿用 ED6325 旧版存档的实际手动读数，避免自动值漂移造成网纹对比失真。
    static void Match171()
    {
        Set(White,new Reading(5600,Manual));
        Set(Exposure,new Reading(-5,Manual));
        Set(Gain,new Reading(124,Manual));
        var locked=ReadAll("matched171");
        if(locked[4].value!=52 || locked[0].value!=0 || locked[1].value!=128 ||
           locked[2].value!=0 || locked[3].value!=128 || locked[5].value!=100 ||
           (ids.Contains(8) && locked[8].value!=0))throw new IOException("Reference controls differ");
        Wait(1200);
        Case(locked,4,false);
        if(gainBoundary){
            // 8× 与 12× 节点的中点是 10×，在相邻的菜单档往返，记录真实输出。
            int run=0;
            foreach(int g in new[]{104,105,104,105,124}){
                Set(Gain,new Reading(g,Manual)); Wait(650);
                Shot("boundary_"+run+++"_"+g);
            }
            Verify(locked,"boundary_reset");
        }
        if(sharpSweep){
            foreach(int level in new[]{0,8,16,24,32,36,40,44,48,50,52,54,56,60,64,72,80,96,52}){
                Set(4,new Reading(level,Manual));
                Shot("level_"+level.ToString("D3")+(level==52 && passed.Contains("level52")?"_repeat":""));
                if(level==52)passed.Add("level52");
            }
            Verify(locked,"sweep_reset");
        }
    }

    // 计数仅表示 USB 接收回调，不能推算显示帧率和传感器丢帧。
    static void Soak()
    {
        var first=graph.ReadReceiveCounters();
        long start=clock.ElapsedMilliseconds;
        for(int i=0;i<soakSeconds;i++){
            Wait(1000);
            var now=graph.ReadReceiveCounters();
            if(now.LastFrameAgeSeconds>.5 || now.Rejected!=first.Rejected)throw new IOException("Stream stalled");
        }
        double seconds=(clock.ElapsedMilliseconds-start)*.001;
        var end=graph.ReadReceiveCounters();
        double fps=(end.Frames-first.Frames)/seconds;
        Record("soak",Obj("seconds",seconds,"received",end.Frames-first.Frames,"fps",fps,
            "rejected",end.Rejected-first.Rejected,"session_max_gap_ms",end.MaxInterFrameGapSeconds*1000));
        if(fps<29 || fps>31)throw new IOException("Mean frame rate outside 29..31");
        Console.WriteLine("PASS continuous stream {0:F2}s {1:F3} FPS",seconds,fps);
    }

    static void Exercise()
    {
        if(original[White].flags==Auto) Set(White,new Reading(original[White].value,Manual));
        if(backlight && ids.Contains(8) && original[Exposure].flags==Auto){
            Wait(1400); Shot("backlight_auto_before");
            Set(8,new Reading(1-original[8].value,Manual));
            Wait(1800); Shot("backlight_auto_after");
            Set(8,original[8]); Wait(1800);
            passed.Add("backlight_auto");
        }
        if(original[Exposure].flags==Auto) Set(Exposure,new Reading(original[Exposure].value,Manual));
        var locked=ReadAll("locked");
        foreach(int id in ids)if(locked[id].flags!=Manual)throw new IOException("Not manual "+names[id]);
        foreach(int id in ids) Case(locked,id,false);
        Case(locked,White,true);
        Case(locked,Exposure,true);
    }

    static void RecoverOne(int id,Reading setting)
    {
        try { Set(id,setting); }
        catch(Exception e) { recoveryErrors.Add("restore "+names[id]+" "+e.Message); }
    }

    // 不因前一项失败而跳过后面的恢复。自动模式最后交回，相机继续决定当前曝光与增益。
    static void Restore()
    {
        restoring=true;
        try {
            if(freqDirty)try { RestoreFrequency(); }catch(Exception e){recoveryErrors.Add("frequency restore "+e.Message);}
            foreach(int i in ids)if(touched.Contains(i) && i!=White && i!=Gain && i!=Exposure) RecoverOne(i,original[i]);
            if(touched.Contains(White)) RecoverOne(White,original[White]);
            if(touched.Contains(Exposure)||touched.Contains(Gain)){
                RecoverOne(Exposure,new Reading(original[Exposure].value,Manual));
                RecoverOne(Gain,original[Gain]);
                if(original[Exposure].flags==Auto) RecoverOne(Exposure,original[Exposure]);
            }
            Thread.Sleep(1600);
            if(freqAttempted)try { VerifyFrequency(initialFreq.value,initialFreq.flags); }
                catch(Exception e){recoveryErrors.Add("frequency final GET "+e.Message);}
            foreach(int i in ids)try {
                Reading value=Read(i);
                bool same=Same(i,original,value);
                Record("final_check",Obj("control",names[i],"value",value.value,"flags",value.flags,"matched",same));
                if(!same)recoveryErrors.Add("Final mismatch "+names[i]);
            }catch(Exception e){recoveryErrors.Add("Final GET "+names[i]+" "+e.Message);}
        } finally { restoring=false; }
    }

    static void Run()
    {
        foreach(var p in Process.GetProcesses())using(p){
            if(p.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase))
                throw new IOException("AMCAP is running. Close it before UVC testing.");
        }
        var devices=NativeDevice.Enumerate();
        try {
            var selected=Select(devices);
            graph=new NativeCapture();
            try {
                graph.Start(selected,30,IntPtr.Zero,new Size(1920,1080));
                Wait(1250);
                Probe();
                if(frequency) ProbeFrequency();
                original=ReadAll("initial");
                NativeJson.WriteNew(FileAt("initial.json"),Obj("source","Windows DirectShow","parent",Parent,
                    "exposure_unit","log2 seconds","controls",Values(original)));
                var first=graph.ReadReceiveCounters();
                long start=clock.ElapsedMilliseconds;
                try {
                    Shot("initial");
                    if(soakSeconds>0) Soak();
                    if(match171) Match171();
                    if(cycle && freqReady) MeterCycle();
                    if(exercise && freqReady) ExerciseFrequency();
                    if(exercise) Exercise();
                } finally {
                    if(AnyWrite) Restore();
                }
                if(AnyWrite && recoveryErrors.Count==0) Shot("restored");
                var end=graph.ReadReceiveCounters();
                double elapsed=(clock.ElapsedMilliseconds-start)/1000.0;
                double fps=(end.Frames-first.Frames)/elapsed;
                reception=Obj("mode",graph.ReceivedMode.ToString(),"elapsed_s",elapsed,"received",end.Frames-first.Frames,
                    "session_rejected",end.Rejected,"mean_rx_fps",fps,"last_age_s",end.LastFrameAgeSeconds,
                    "session_max_callback_gap_ms",1000*end.MaxInterFrameGapSeconds);
                Record("reception",reception);
                if(end.Frames<=first.Frames || end.Rejected!=0 || end.LastFrameAgeSeconds>.5)
                    failures.Add("No recent valid compressed video or rejected frames");
            } finally {
                Interlocked.Exchange(ref FramePump.requested,0);
                amp=null;cam=null;properties=null;ks=null;
                try { graph.Dispose(); } catch(Exception e) { recoveryErrors.Add("Graph release "+e.Message); }
                if(!String.IsNullOrEmpty(graph.CleanupError))recoveryErrors.Add(graph.CleanupError);
            }
        } finally {
            foreach(var device in devices)try{device.Dispose();}catch(Exception e){recoveryErrors.Add("Moniker release "+e.Message);}
        }
    }

    static void Parse(string[] args)
    {
        var seen=new HashSet<string>();
        for(int i=0;i<args.Length;i++){
            string opt=args[i];
            if(!seen.Add(opt))throw new ArgumentException("Duplicate option "+opt);
            if(opt=="--exercise")exercise=true;
            else if(opt=="--meter-cycle")cycle=frequency=true;
            else if(opt=="--gain-boundary")gainBoundary=match171=true;
            else if(opt=="--match171")match171=true;
            else if(opt=="--sharp-sweep")sharpSweep=match171=true;
            else if(opt=="--soak-seconds" && i+1<args.Length)soakSeconds=Int32.Parse(args[++i]);
            else if(opt=="--frequency")frequency=true;
            else if(opt=="--backlight")backlight=true;
            else if(opt=="--output" && i+1<args.Length)output=Path.GetFullPath(args[++i]);
            else if(opt=="--frames" && i+1<args.Length)frames=Int32.Parse(args[++i],CultureInfo.InvariantCulture);
            else throw new ArgumentException("Bad argument "+opt);
        }
        if(output==null || (cycle && (exercise || match171)) || (match171 && exercise) || soakSeconds<0 || soakSeconds>600 || frames<1 || frames>8 || (backlight && !exercise))
            throw new ArgumentException("Use --output NEW_DIRECTORY [--frames 1..8] [--frequency] [--soak-seconds N] [--exercise [--backlight] | --meter-cycle | --match171 | --sharp-sweep | --gain-boundary]");
        if(Directory.Exists(output)||File.Exists(output))throw new IOException("Use a new output directory");
        Directory.CreateDirectory(output);
    }

    [STAThread] static int Main(string[] args)
    {
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){ e.Cancel=true;cancelled=true; };
        try{
            Parse(args);
            using(log=new StreamWriter(new FileStream(FileAt("events.jsonl"),FileMode.CreateNew,FileAccess.Write,FileShare.Read),new UTF8Encoding(false))){
                log.AutoFlush=true;
                Record("request",Obj("exercise",exercise,"gain_boundary",gainBoundary,"meter_cycle",cycle,"match171",match171,"soak_seconds",soakSeconds,"backlight",backlight,"frequency",frequency,"frames_per_group",frames));
                try{ Run(); }catch(Exception e){failures.Add(e.ToString());}
            }
            if(cancelled)failures.Add("Cancelled");
            int code=recoveryErrors.Count!=0 ? 2 : failures.Count!=0 ? 1 : 0;
            NativeJson.WriteNew(FileAt("report.json"),Obj("source","hardware_uvc_directshow","exercise",exercise,
                "set_attempted",AnyWrite,"frequency_requested",frequency,"frequency_read",freqReady,"frequency_write_attempted",freqAttempted,
                "passed_cases",passed,"exit_code",code,"errors",failures,
                "recovery_or_cleanup_errors",recoveryErrors,"restoration_verified",AnyWrite && recoveryErrors.Count==0,
                "reception",reception,"events",events,
                "scope","Original MJPEG samples and driver readback. Auto values may change. Exposure is Windows log2 seconds. No proof of NVS, raw sensor precision, rendered FPS, zero frame loss or visual quality."));
            foreach(string error in failures.Concat(recoveryErrors))Console.Error.WriteLine(error);
            Console.WriteLine("exit={0} cases={1} SET_attempted={2} recovery_errors={3} report={4}",code,passed.Count,AnyWrite,recoveryErrors.Count,FileAt("report.json"));
            return code;
        }catch(Exception e){Console.Error.WriteLine(e);return 2;}
    }
}
