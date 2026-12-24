// 这是实板工具，按参数选择只读或控制测试。通过系统相机接口操作时应与纯离线测试分开记录。
// Windows 标准 UVC 实板验收。只连接指定 ED6325 的 MI_00，不打开 WinUSB，不启动 AMCAP。
// --output 全新目录 默认只读。--exercise 实测固定场景、自动调节、PTZ 和低照度，逐项恢复。
// --extended 加测五档逆光、PTZ 每档接收帧率、低照度切手动的联动。--only extended 仅跑这三类。
// 旋转、缩放均按 GET_RANGE 选择可用档。--extended 在支持 90° 时另测竖幅变焦。
// --exercise --only live 单独验收连续旋转、手动/自动低照与颜色开关，默认锁定 -6、增益 58。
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
    internal static string firstRejected;
    internal static volatile Action<IntPtr,int> live;
    public static void Capture(IntPtr p, int n)
    {
        // 独立记录首个异常样本的长度与边界，保留原统计和判失败规则。
        bool safe=p!=IntPtr.Zero && n>=4 && n<=NativeReceiveStatistics.MaximumSampleBytes;
        if(!safe || Marshal.ReadByte(p)!=255 || Marshal.ReadByte(p,1)!=216 ||
           Marshal.ReadByte(p,n-2)!=255 || Marshal.ReadByte(p,n-1)!=217) {
            string ends=safe?String.Format("{0:X2}{1:X2}...{2:X2}{3:X2}",Marshal.ReadByte(p),
                Marshal.ReadByte(p,1),Marshal.ReadByte(p,n-2),Marshal.ReadByte(p,n-1)):"invalid pointer or length";
            Interlocked.CompareExchange(ref firstRejected,DateTime.UtcNow.ToString("o")+" "+n+" "+ends,null);
        }
        var receiver=live;
        if(safe && receiver!=null)receiver(p,n);
        if(!safe || Interlocked.CompareExchange(ref requested,0,1)!=1)return;
        var copy = new byte[n];
        Marshal.Copy(p,copy,0,n);
        Interlocked.Exchange(ref sample,copy);
    }
}

static class WindowsUvcSceneTest
{
    const int Saturation=3, Sharpness=4, White=7, Light=8, Gain=9, Exposure=10, Pan=11, Tilt=12, Roll=13, Zoom=14, Manual=2, Auto=1;
    const string Parent = @"USB\VID_303A&PID_8000\SC2336-ED6325";
    static readonly string[] names = {"brightness","contrast","hue","saturation","sharpness","gamma","color","wb","backlight","gain","exposure","pan","tilt","roll","zoom","iris","focus"};
    static readonly List<int> ids = new List<int>();
    static readonly List<string> skipped = new List<string>();
    static string only = "all";
    static int? lockExposure, lockGain, lockWb;
    static int midGain = 96;
    static readonly HashSet<int> touched = new HashSet<int>();
    static readonly List<string> failures = new List<string>(), recoveryErrors = new List<string>(), passed = new List<string>();
    static readonly List<object> events = new List<object>();
    static readonly Dictionary<int,Limits> limits = new Dictionary<int,Limits>();
    static readonly Stopwatch clock = Stopwatch.StartNew();
    static string output;
    static bool exercise,dark,extended,restoring,warmSharp;
    static volatile bool cancelled;
    static int frames = 3;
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

    struct Reading
    {
        public int value, flags;
        public Reading(int v,int f) { value=v;flags=f; }
    }
    sealed class Limits
    {
        public int lo,hi,step,def,caps;
        public bool Allows(int n) { return n>=lo && n<=hi && (n-lo)%step==0; }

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

    // 结构包含 24 字节 KSPROPERTY 和三项 32 位数据，按 KSIDENTIFIER 的 8 字节边界补齐。
    const int Priority=19;
    static Guid cameraSet=new Guid("C6E13370-30AC-11D0-A18C-00A0C9118956");
    [StructLayout(LayoutKind.Sequential,Size=40)]
    struct PriorityData {
        public Guid set;
        public uint id,operation;
        public int value;
        public uint flags,capabilities;
    }
    [ComImport,Guid("31EFAC30-515C-11D0-A9AA-00AA0061BE93"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsPropertySet {
        [PreserveSig] int Set(ref Guid set,uint id,ref PriorityData instance,uint instanceSize,ref PriorityData data,uint length);
        [PreserveSig] int Get(ref Guid set,uint id,ref PriorityData instance,uint instanceSize,ref PriorityData data,uint length,out uint copied);
        [PreserveSig] int QuerySupported(ref Guid set,uint id,out uint support);
    }
    [ComImport,Guid("28F54685-06FD-11D2-B27A-00A0C9223196"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsControl {
        [PreserveSig] int KsProperty(ref PriorityData prop,uint length,ref PriorityData data,uint size,out uint copied);
    }
    static IKsPropertySet properties;
    static IKsControl ks;
    static bool priorityReady,priorityAttempted,scalarPriority;
    static int currentPriority;
    static PriorityData initialPriority;
    static uint prioritySupport;
    static bool AnyWrite { get { return touched.Count>0 || priorityAttempted; } }

    static PriorityData PriorityRequest(bool write,int value,uint flags)
    {
        var data=new PriorityData { set=cameraSet,id=Priority,operation=write?2u:1u,value=value,flags=flags };
        var source=data;
        uint n=(uint)Marshal.SizeOf(typeof(PriorityData)),copied=0;
        // 部分驱动单独返回操作数据 ULONG，其他驱动回传整个 KSPROPERTY_CAMERACONTROL_S。
        uint dataLength=scalarPriority ? 4u : n;
        if(scalarPriority && write)data.set=new Guid(value,0,0,new byte[8]);
        int hr;
        if(properties!=null)hr=write ? properties.Set(ref cameraSet,Priority,ref source,n,ref data,dataLength)
                                      : properties.Get(ref cameraSet,Priority,ref source,n,ref data,dataLength,out copied);
        else hr=ks.KsProperty(ref source,n,ref data,dataLength,out copied);
        if(hr==0 && !write && copied==4){
            data.value=BitConverter.ToInt32(data.set.ToByteArray(),0);
            data.flags=data.capabilities=0;
        }
        Record(write?(restoring?"priority_restore":"priority_set"):"priority_get",
            Obj("api",properties!=null?"IKsPropertySet":"IKsControl","property",Priority,"hr",hr.ToString("X8"),
                "bytes_returned",copied,"value",data.value,"flags",data.flags,"caps",data.capabilities));
        if(hr!=0 || (!write && ((copied!=4 && copied<32) || data.value<0 || data.value>1 || data.flags>2)))
            throw new IOException("Exposure priority "+(write?"SET":"GET")+" failed or invalid response, HRESULT "+hr.ToString("X8"));
        if(!write){
            currentPriority=data.value;
            scalarPriority=copied==4;
        }
        return data;
    }

    // 只有首次读取允许更换 KS 接口。读不回原始值时不写，不重发可能部分生效的 SET。
    static void ProbePriority()
    {
        properties=graph.ControlSource as IKsPropertySet;
        if(properties!=null){
            int hr=properties.QuerySupported(ref cameraSet,Priority,out prioritySupport);
            Record("priority_support",Obj("hr",hr.ToString("X8"),"support",prioritySupport));
            if(hr==0 && (prioritySupport&1)!=0){
                try { initialPriority=PriorityRequest(false,-1,0);priorityReady=true; }
                catch(IOException) { properties=null; }
            } else properties=null;
        }
        if(!priorityReady){
            ks=graph.ControlSource as IKsControl;
            if(ks!=null)try { initialPriority=PriorityRequest(false,-1,0);priorityReady=true; }catch(IOException){}
        }
        if(!priorityReady){
            Record("priority","unavailable");
            return;
        }
        NativeJson.WriteNew(FileAt("priority_initial.json"),Obj("id",Priority,"value",initialPriority.value,
            "flags",initialPriority.flags,"capabilities",initialPriority.capabilities,"values","0=normal 1=low-light"));
        Console.WriteLine("Exposure priority GET {0}, flags {1}",initialPriority.value,initialPriority.flags);
    }


    static void Skip(string label,string reason)
    {
        skipped.Add(label+": "+reason);
        Record("skipped",Obj("name",label,"reason",reason));
        Console.WriteLine("SKIP {0} {1}",label,reason);
    }
    static void SetPriority(int n)
    {
        if(!restoring && cancelled)throw new OperationCanceledException("Ctrl+C");
        priorityAttempted=true;
        PriorityRequest(true,n,initialPriority.flags==0 ? Manual : initialPriority.flags);
        for(int j=0;j<5;j++){
            Wait(120);
            var got=PriorityRequest(false,-1,0);
            if(got.value==n && got.flags==initialPriority.flags){
                var r=new Limits();
                int hr=cam.GetRange(CameraId(Exposure),out r.lo,out r.hi,out r.step,out r.def,out r.caps);
                Record("exposure_range_after_priority",Obj("priority",n,"hr",hr.ToString("X8"),
                    "min",r.lo,"max",r.hi,"step",r.step,"caps",r.caps));
                return;
            }
        }
        throw new IOException("Auto exposure priority readback mismatch");
    }

    // 先把内部编号转换成 Windows CameraControlProperty 值，图像控件使用 ProcAmp 原编号。
    static int CameraId(int id) {return id==Exposure?4:id>=15?id-10:id-Pan;}
    static Reading Read(int id)
    {
        int value,flags;
        int hr=id>=Exposure ? cam.Get(CameraId(id),out value,out flags) : amp.Get(id,out value,out flags);
        if(hr!=0) throw new IOException("GET "+names[id]+" HRESULT "+hr.ToString("X8"));
        // 低照度允许 AE 延长至约 1/15 秒，Windows 可能仍然缓存常规曝光上限 -5。
        bool longAe=id==Exposure && flags==Auto && value==-4 && priorityReady && currentPriority==1;
        if((flags!=Manual && flags!=Auto) || (!limits[id].Allows(value) && !longAe))
            throw new IOException("Unexpected GET "+names[id]+" "+value+"/"+flags);
        return new Reading(value,flags);
    }

    // 旧固件缺少 PTZ 和低照度。枚举全部范围及初始值，不能回读的属性不写。
    static void Probe()
    {
        amp=graph.ControlSource as ProcAmp;
        cam=graph.ControlSource as CameraControl;
        if(amp==null || cam==null) throw new IOException("Missing IAMVideoProcAmp or IAMCameraControl");
        ProbePriority();
        for(int id=0;id<names.Length;id++){
            var r=new Limits();
            int hr=id>=Exposure ? cam.GetRange(CameraId(id),out r.lo,out r.hi,out r.step,out r.def,out r.caps)
                                : amp.GetRange(id,out r.lo,out r.hi,out r.step,out r.def,out r.caps);
            bool ok=hr==0 && r.lo<r.hi && r.step>0 && (r.hi-r.lo)%r.step==0 && (r.caps&Manual)!=0;
            string reason="";
            if(ok){
                limits.Add(id,r);
                try { Read(id); ids.Add(id); }
                catch(IOException e){ ok=false; limits.Remove(id); reason=e.Message; }
            }
            Record("range",Obj("name",names[id],"hr",hr.ToString("X8"),"min",r.lo,"max",r.hi,
                "step",r.step,"default",r.def,"caps",r.caps,"testable",ok,"read_error",reason));
            Console.WriteLine("{0} {1}..{2} step {3} caps {4} enabled={5} {6}",names[id],r.lo,r.hi,r.step,r.caps,ok,reason);
        }
        if(ids.Count==0)throw new IOException("No readable UVC controls");
    }
    static bool Can(int id,params int[] values)
    {
        return limits.ContainsKey(id) && values.All(x=>limits[id].Allows(x));
    }
    static bool AutoCap(int id) { return Can(id) && (limits[id].caps & Auto)!=0; }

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
    // 先记入可能被修改的集合，再进行 SET，即使返回异常也会尝试恢复。驱动值必须经 GET 确认。
    static bool TrySet(int id,Reading desired)
    {
        if(!restoring && cancelled) throw new OperationCanceledException("Ctrl+C");
        // 自动模式的数值参数只供驱动检验合法区间，不能将 AE 的 -4 当手动曝光写回。
        if(id==Exposure && desired.flags==Auto && desired.value==-4)desired.value=-5;
        if(!limits[id].Allows(desired.value)) throw new IOException("Out of range "+names[id]);
        touched.Add(id);
        int hr=id>=Exposure ? cam.Set(CameraId(id),desired.value,desired.flags) : amp.Set(id,desired.value,desired.flags);
        Record(restoring?"restore_set":"set",Obj("control",names[id],"value",desired.value,
            "flags",desired.flags,"hr",hr.ToString("X8")));
        if(hr!=0) return false;
        for(int i=0;i<4;i++){
            Wait(100);
            var got=Read(id);
            Record("readback",Obj("control",names[id],"value",got.value,"flags",got.flags));
            if(got.flags==desired.flags && (desired.flags==Auto || got.value==desired.value))return true;
        }
        return false;
    }

    static void Set(int id,Reading desired)
    {
        if(!TrySet(id,desired))throw new IOException("SET/GET mismatch "+names[id]+" target "+desired.value+"/"+desired.flags);
    }
    static void Set(int id,int value,int mode=Manual){ Set(id,new Reading(value,mode)); }

    // 等到新的原始回调才取样。JPEG 按接收字节直接落盘，解码只用于尺寸检查和图像差异统计。
    static long Shot(string label,int settleMs=340,int requestedFrames=0)
    {
        if(settleMs>0)Wait(settleMs);
        int countFrames=requestedFrames==0 ? frames : requestedFrames;
        long sampleTime=0;
        var start=ReadAll(label+"_state");
        double[] sum=new double[4];
        for(int j=0;j<countFrames;j++){
            if(j!=0) Wait(65);
            Interlocked.Exchange(ref FramePump.sample,null);
            Interlocked.Exchange(ref FramePump.requested,1);
            long until=clock.ElapsedMilliseconds+2600;
            byte[] raw;
            while((raw=Interlocked.Exchange(ref FramePump.sample,null))==null){
                if(clock.ElapsedMilliseconds>until) throw new IOException("No fresh JPEG "+label);
                Wait(5);
            }
            sampleTime=clock.ElapsedMilliseconds;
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
            sum[0]+=red/countFrames;sum[1]+=green/countFrames;sum[2]+=blue/countFrames;sum[3]+=spread/countFrames;
            Record("original_mjpeg",Obj("file",file,"received_ms",sampleTime,"bytes",raw.Length,"sha256",hash,"mean_r",red,
                "mean_g",green,"mean_b",blue,"mean_y",mean,"luma_sd",spread));
        }
        var end=ReadAll(label+"_end");
        foreach(int i in ids)if(!Same(i,start,end[i]))failures.Add(label+" changed during shot: "+names[i]);
        double lumaMean=.299*sum[0]+.587*sum[1]+.114*sum[2];
        Record("sample_group",Obj("name",label,"mean_y",lumaMean,"frames",countFrames));
        Console.WriteLine("SAMPLE {0} Y={1:F1} WB={2}/{3} E={4}/{5} gain={6}",label,lumaMean,
            end[White].value,end[White].flags,end[Exposure].value,end[Exposure].flags,end[Gain].value);
        return sampleTime;
    }

    static bool Wants(string name)
    {
        return only=="all" || only==name ||
            (only=="extended" && (name=="ptz" || name=="backlight" || name=="light"));
    }
    static void Check(int id,int value,int mode=Manual)
    {
        var got=Read(id);
        if(got.flags!=mode || (mode==Manual && got.value!=value))
            throw new IOException("Unexpected "+names[id]+" before capture "+got.value+"/"+got.flags);
    }

    // 曝光、增益、白平衡先锁定。只有明确要求时才覆盖相机原值。
    static void Lock(int e,int g,int w)
    {
        Set(White,w);
        Set(Exposure,e);
        Set(Gain,g);
        Wait(600);
        Check(White,w); Check(Exposure,e); Check(Gain,g);
        ReadAll("locked");
    }

    static void Levels(int id,int[] values)
    {
        if(!Can(id,values)){ Skip(names[id],"requested values not available"); return; }
        var state=ReadAll(names[id]+"_locked");
        foreach(int n in values){
            Set(id,n); Wait(260);
            var got=ReadAll(names[id]+"_"+n+"_compare");
            foreach(int i in ids)if(i!=id && !Same(i,state,got[i]))
                throw new IOException(names[i]+" moved during "+names[id]+" comparison");
            Check(id,n); Shot(names[id]+"_"+n);
        }
        // 用相同设置再拍一次，给离线分析区分光照变化、机位移动和真实锐度差异。
        if(id==Sharpness && Can(Sharpness,52)){
            Set(id,52);Wait(260);Check(id,52);Shot("sharpness_52_repeat");
        }
        Set(id,state[id]);
        passed.Add(names[id]);
    }

    // 保留切自动后的连续读数，单张图不能证明自动调节已经收敛。
    static void AutoTransition(int id,int n,string suffix="")
    {
        string label=names[id]+suffix;
        if(!Can(id,n) || !AutoCap(id)){Skip(label+"_auto","manual point or auto unavailable");return;}
        Set(id,n);
        Wait(500);
        Check(id,n);
        Shot(label+"_manual");
        long switched=clock.ElapsedMilliseconds;
        Set(id,n,Auto);
        int sample=0;
        // 用单调时钟记录调用 SET 到新帧抵达主机的实际间隔。目标时刻不等于传感器曝光时间。
        foreach(int target in new[]{120,300,600,1000,1600,2500,3600}){
            long remaining=switched+target-clock.ElapsedMilliseconds;
            if(remaining>0)Wait((int)remaining);
            Check(id,0,Auto);
            string group=label+"_track_"+(++sample).ToString("D2");
            long received=Shot(group,0,1);
            var current=ReadAll(label+"_tracking");
            Record("auto_sample",Obj("name",label,"group",group,"control",names[id],"manual_value",n,
                "target_ms",target,"received_after_set_ms",received-switched,
                "read_after_set_ms",clock.ElapsedMilliseconds-switched,"value",current[id].value,
                "flags",current[id].flags,"gain",current[Gain].value));
        }
        Check(id,0,Auto);
        Shot(label+"_auto");
        passed.Add(label+"_auto");
    }

    // 旧固件可能拒绝自动曝光中的手动增益，记录实际行为并保留之后的独立测试。
    static void AutoGain()
    {
        if(!Can(Gain,midGain,0) || !AutoCap(Exposure)){Skip("ae_gain","unavailable");return;}
        Set(Exposure,Read(Exposure).value,Auto);
        Wait(1800);
        Shot("ae_gain_before");
        Check(Exposure,0,Auto);
        int goal=Read(Gain).value==midGain?0:midGain;
        bool ack=TrySet(Gain,new Reading(goal,Manual));
        Wait(600);
        var got=ReadAll("ae_gain_readback");
        bool switched=got[Exposure].flags==Manual && got[Gain].value==goal && got[Gain].flags==Manual;
        Record("ae_gain_transition",Obj("set_readback",ack,"expected_gain",goal,"switched",switched));
        Shot("ae_gain_after");
        if(ack && switched)passed.Add("ae_gain");
        else failures.Add("Gain under AE did not switch to manual at requested value");
        Set(Exposure,Read(Exposure).value,Auto);
        Wait(1000);
    }

    static void Backlight()
    {
        if(!Can(Light,0) || !AutoCap(Exposure)){ Skip("backlight","AE or level 0 unavailable");return; }
        Set(Exposure,Read(Exposure).value,Auto);
        foreach(int level in extended ? new[]{0,1,2,3,4} : new[]{0,2,4,1}){
            if(!extended && level==1 && Can(Light,2))continue;
            if(!Can(Light,level)){Skip("backlight_"+level,"level unavailable");continue;}
            Set(Light,level);
            Wait(2000);
            Check(Exposure,0,Auto);
            Check(Light,level);
            Shot("backlight_"+level);
            passed.Add("backlight_"+level);
        }
        if(extended){
            Set(Light,0);
            Wait(2000);
            Check(Exposure,0,Auto); Check(Light,0);
            Shot("backlight_0_repeat");
        }
        Set(Light,original[Light]);
    }

    // 实际收帧计数和时间取自同一个空闲观察窗口，中间不做 JPEG 解码或属性操作。
    // PTZ 的 30 fps 为参考值，独立记录是否达到。AE 的暗场 15 fps 仅在 --dark 时强制验证。
    static void FpsWindow(string label,string kind,int? priority,int ms,int expected,bool enforce)
    {
        var first=graph.ReadReceiveCounters();
        long start=clock.ElapsedMilliseconds;
        Wait(ms);
        var end=graph.ReadReceiveCounters();
        double sec=(clock.ElapsedMilliseconds-start)*.001;
        double fps=(end.Frames-first.Frames)/sec;
        bool matched=Math.Abs(fps-expected)<=1.0;
        Record("fps_window",Obj("name",label,"kind",kind,"priority",priority,"received",end.Frames-first.Frames,
            "seconds",sec,"fps",fps,"rejected",end.Rejected-first.Rejected,"last_age_s",end.LastFrameAgeSeconds,
            "target_fps_if_dark",expected,"within_1fps",matched,"enforced",enforce));
        Console.WriteLine("FPS {0} {1:F2} target={2} match={3} enforced={4}",label,fps,expected,matched,enforce);
        if(enforce && !matched)failures.Add(label+" FPS differs from target "+expected);
        if(end.LastFrameAgeSeconds>.5 || end.Rejected!=first.Rejected || end.Frames<=first.Frames)
            failures.Add(label+" compressed video unstable");
    }

    // 保留明示关闭的基准路径，然后重新开启低照度，单独写手动曝光。
    // 第二轮在回读和帧率取证完成前不写 priority，避免用测试工具自身的 SET 覆盖联动结果。
    static void ManualFromLowLight()
    {
        if(!Can(Exposure,-5)){Skip("light_manual","-5 outside manual range");return;}
        int before=failures.Count;
        SetPriority(1);
        Wait(2200);
        Check(Exposure,0,Auto);
        Shot("light_before_manual");
        FpsWindow("light_before_manual","ae",1,2000,15,dark);
        var prior=PriorityRequest(false,-1,0);
        if(prior.value!=1)throw new IOException("Low light not enabled before manual transition");
        Check(Exposure,0,Auto);
        Set(Exposure,-5);
        Wait(900);
        var after=PriorityRequest(false,-1,0);
        Check(Exposure,-5);
        Shot("light_manual");
        FpsWindow("light_manual","manual",after.value,2000,30,true);
        var final=PriorityRequest(false,-1,0);
        Check(Exposure,-5);
        ReadAll("light_manual_fps_end");
        Record("manual_clears_priority",Obj("before",prior.value,"after",after.value,"final",final.value));
        if(after.value!=0 || final.value!=0)failures.Add("Manual exposure did not clear low-light priority");
        if(failures.Count==before)passed.Add("light_manual");
    }

    // 记录 DirectShow 压缩帧接收计数，不将其称为 AMCAP 预览帧率。
    static void LowLight()
    {
        if(!AutoCap(Exposure) || !priorityReady || (properties!=null && (prioritySupport&2)==0)){
            Skip("light","AE or writable KS priority unavailable");return;
        }
        Set(Exposure,Read(Exposure).value,Auto);
        foreach(int n in new[]{0,1,0}){
            string label=n==1?"light_on":passed.Contains("light_off")?"light_off_repeat":"light_off";
            SetPriority(n);
            Wait(2200);
            Check(Exposure,0,Auto);
            Shot(label);
            FpsWindow(label,"ae",n,4000,n==0?30:15,n==0 || dark);
            if(PriorityRequest(false,-1,0).value!=n)throw new IOException("Priority changed mid-measurement");
            Check(Exposure,0,Auto);
            ReadAll(label+"_fps_end");
            passed.Add(label);
        }
        if(extended)ManualFromLowLight();
    }

    static void PtzSample(string label)
    {
        Shot(label);
        if(!extended)return;
        var initial=ReadAll(label+"_fps_start");
        FpsWindow(label,"ptz",null,2000,30,false);
        var final=ReadAll(label+"_fps_end");
        foreach(int id in ids)if(!Same(id,initial,final[id]))
            failures.Add(label+" control changed during FPS window: "+names[id]);
    }

    // 变焦后再移轴。Pan 和 Tilt 共用 UVC 写包，两项都需可读且每次确认另一轴保持零。
    static void Ptz()
    {
        bool zoom=Can(Zoom,100,200);
        bool rotate=Can(Roll,0,180);
        int unit=Can(Pan,-36000,36000) && Can(Tilt,-36000,36000)?3600:1;
        bool axes=Can(Pan,-10*unit,0,10*unit) && Can(Tilt,-10*unit,0,10*unit);
        if(rotate) Set(Roll,0);
        if(zoom){
            if(axes){ Set(Zoom,200); Set(Pan,0); Set(Tilt,0); }
            foreach(int z in new[]{0,25,50,75,100,125,150,175,200}){
                if(z<100 && limits[Zoom].lo>=100)continue;
                if(!Can(Zoom,z)){Skip("zoom_"+z,"unsupported step");continue;}
                Set(Zoom,z);Wait(320);Check(Zoom,z);PtzSample("zoom_"+z);
            }
            passed.Add("zoom");
        } else Skip("zoom","100 and 200 unavailable");
        if(zoom && axes){
            foreach(int axis in new[]{Pan,Tilt}){
                foreach(int n in new[]{-10,10}){
                    Set(axis,n*unit);Wait(320);
                    Check(axis==Pan?Tilt:Pan,0); Check(Zoom,200);
                    PtzSample(names[axis]+(n<0?"_minus10":"_plus10"));
                }
                Set(axis,0);
                passed.Add(names[axis]);
            }
            if(Can(Zoom,125)){
                Set(Zoom,100);
                Set(Pan,10*unit);
                Wait(320);
                Check(Tilt,0);
                Check(Zoom,125);
                PtzSample("pan_autozoom");
                Set(Pan,0);
                passed.Add("pan_autozoom");
            } else Skip("pan_autozoom","125 not available");
        }else Skip("pan_tilt","need zoom=200 and both axes");
        if(zoom) Set(Zoom,100);
        if(rotate){
            foreach(int angle in new[]{0,-180,-90,90,180}){
                if(!Can(Roll,angle))continue;
                Set(Roll,angle);Wait(320);Check(Roll,angle);
                if(zoom)Check(Zoom,100);
                string label=angle<0?"roll_minus"+(-angle):"roll_"+angle;
                PtzSample(label);
                // 在 +90° 下验证竖屏使用的缩放取整和居中留黑，100 档已由 roll_90 取样。
                if(extended && zoom && angle==90){
                    foreach(int z in new[]{0,25,50,75,125,150,175,200}){
                        if(!Can(Zoom,z))continue;
                        Set(Zoom,z);Wait(320);Check(Zoom,z);Check(Roll,angle);
                        PtzSample("portrait_"+z);
                    }
                    Set(Zoom,100);
                    passed.Add("portrait_zoom");
                }
            }
            Set(Roll,0);
            passed.Add("roll");
        }else Skip("roll","0 and 180 unavailable");
        if(zoom && axes){Set(Zoom,200);Set(Pan,original[Pan]);Set(Tilt,original[Tilt]);}
        if(zoom)Set(Zoom,original[Zoom]);
        if(rotate)Set(Roll,original[Roll]);
    }


    // 连续扫角期间只在回调内复制 JPEG。内存设置上限，写盘和哈希都延后到停止采集以后处理。
    sealed class Burst
    {
        sealed class Item
        {
            public long ms;
            public byte[] raw;
        }
        readonly List<Item> list=new List<Item>();
        int total,dropped;
        bool closed;
        public void Receive(IntPtr ptr,int n)
        {
            long stamp=clock.ElapsedMilliseconds;
            lock(list){
                if(closed)return;
                if(list.Count>=180 || total+n>64*1024*1024){dropped++;return;}
                try{
                    var item=new Item{ms=stamp, raw=new byte[n]};
                    Marshal.Copy(ptr,item.raw,0,n);
                    total+=n;list.Add(item);
                }catch(Exception){dropped++;}
            }
        }
        public void Close()
        {
            lock(list)closed=true;
            Record("burst",Obj("received",list.Count,"dropped",dropped,"bytes",total));
            if(dropped>0 || list.Count<2)failures.Add("Insufficient or overflowed burst");
            int i=0;
            using(var sha=SHA256.Create())foreach(var item in list){
                string file="live_sweep_"+(++i).ToString("D4")+".jpg";
                var raw=item.raw;
                using(var s=new FileStream(FileAt(file),FileMode.CreateNew,FileAccess.Write))s.Write(raw,0,raw.Length);
                string hash=BitConverter.ToString(sha.ComputeHash(raw)).Replace("-","");
                Record("original_mjpeg",Obj("file",file,"received_ms",item.ms,"bytes",raw.Length,"sha256",hash,"burst",true));
                if(raw[0]!=255 || raw[1]!=216 || raw[raw.Length-2]!=255 || raw[raw.Length-1]!=217)
                    failures.Add("Bad JPEG boundary "+file);
            }
        }
    }

    // 在同一时钟下记录控制调用开始、返回、GET 和每个 JPEG 到达的时刻。
    // 快速拖动不等待逐帧生效，停止后再取一次稳定读数。画面方向由离线脚本验证。
    static void Sweep()
    {
        if(!Can(Roll,-90,-89,-24)){ Skip("live_sweep","one degree roll unavailable");return; }
        Set(Roll,-90);Wait(550);ReadAll("live_sweep_state");
        var burst=new Burst();
        FramePump.live=burst.Receive;
        int errors=0;
        try{
            Wait(300);
            var goals=Enumerable.Range(0,21).Select(i=>-90+3*i).Concat(Enumerable.Range(-29,6)).ToArray();
            foreach(int a in goals){
                if(cancelled)throw new OperationCanceledException("Ctrl+C");
                if(!Can(Roll,a))throw new IOException("Unexpected sweep step");
                touched.Add(Roll);
                long start=clock.ElapsedMilliseconds;
                int hr=cam.Set(CameraId(Roll),a,Manual);
                long written=clock.ElapsedMilliseconds;
                int value,flags;
                int get=cam.Get(CameraId(Roll),out value,out flags);
                Record("sweep_set",Obj("angle",a,"start_ms",start,"written_ms",written,"get_ms",clock.ElapsedMilliseconds,
                    "hr",hr.ToString("X8"),"get_hr",get.ToString("X8"),"value",value,"flags",flags));
                if(hr!=0 || get!=0 || flags!=Manual)errors++;
                int left=65-(int)(clock.ElapsedMilliseconds-start);
                if(left>0)Wait(left);
            }
            Wait(950);
        } finally {FramePump.live=null;burst.Close();}
        Check(Roll,-24);Shot("sweep_stop");
        if(errors>0)failures.Add("Sweep control errors: "+errors);
        else passed.Add("live_sweep");
    }

    static void LiveRoll()
    {
        if(!Can(Roll,0,-90,90) || !Can(Zoom,100,200) || !Can(Pan,0) || !Can(Tilt,0)){
            Skip("live_roll","cannot restore uncropped view");return;
        }
        // 回到原倍率会连带清空两轴。预先登记这两个值，以便任何中断后都能恢复。
        touched.Add(Pan);touched.Add(Tilt);
        Set(Roll,0);Set(Zoom,100);Wait(500);
        Check(Pan,0);Check(Tilt,0);
        Shot("live_reference");
        Sweep();
        foreach(int a in new[]{-90,-81,-45,1,20,45,90,179,0}){
            string name="angle_"+(a<0?"minus":"plus")+Math.Abs(a);
            if(!Can(Roll,a)){ Skip(name,"outside advertised roll steps");continue; }
            Set(Roll,a);Wait(550);Check(Roll,a);
            Shot(name);
            FpsWindow(name,"roll",null,2000,30,false);
            Check(Roll,a);Check(Zoom,100);
            passed.Add(name);
        }
    }

    // 颜色开关是独立可选的 IAMVideoProcAmp 属性。缺少读写能力时不试写，仍独立测试饱和度。
    static void LiveColor()
    {
        int value,flags,hr=amp.Get(6,out value,out flags);
        Record("color_enable_support",Obj("property",6,"get_hr",hr.ToString("X8"),"value",value,
            "flags",flags,"writable_range",Can(6,0,1)));
        if(Can(6,0,1))Levels(6,new[]{0,1});
        else Skip("color_enable","IAMVideoProcAmp::ColorEnable unavailable or not restorable");
        Levels(Saturation,new[]{0,128});
    }

    // 操作与低照度复选框相同的 KS 属性。手动下 Windows 驱动可能拒绝写入。
    // 失败时仍保存实际读数和照片，并在经过复核的自动模式中做独立的下一组。
    static void LivePriority(int? exposure,int gain)
    {
        bool manual=exposure.HasValue;
        string label=manual?"manual"+(-exposure.Value):"automatic";
        if(!priorityReady || !AutoCap(Exposure) || (properties!=null && (prioritySupport&2)==0) ||
            (manual && !Can(Exposure,exposure.Value))){Skip(label,"KS priority or exposure unavailable");return;}
        Set(Exposure,-5,Auto);
        SetPriority(0);
        if(manual){
            Set(Exposure,exposure.Value);
            Set(Gain,gain);
        }
        int start=failures.Count;
        foreach(string phase in new[]{"off","on","repeat"}){
            int requested=phase=="on"?1:0;
            string name=label+"_"+phase;
            string error=null;
            if(phase!="off" && (requested==1 || currentPriority!=0)){
                try {SetPriority(requested);}
                catch(IOException ex){error=ex.Message;}
            }
            Wait(manual?950:2200);
            int actual=PriorityRequest(false,-1,0).value;
            var seen=ReadAll(name+"_measured");
            Record("live_priority",Obj("name",name,"requested",requested,"actual",actual,
                "exposure",seen[Exposure].value,"flags",seen[Exposure].flags,"gain",seen[Gain].value,"error",error));
            if(error!=null || requested!=actual)failures.Add(name+" priority "+requested+" got "+actual+" "+error);
            if(seen[Exposure].flags!=(manual?Manual:Auto))failures.Add(name+" AE mode changed");
            if(manual && (seen[Exposure].value!=exposure.Value || seen[Gain].value!=gain))
                failures.Add(name+" manual exposure or gain changed");
            Shot(name);
            FpsWindow(name,manual?"manual":"ae",actual,2000,manual || actual==0?30:15,
                !manual && (actual==0 || dark));
            if(PriorityRequest(false,-1,0).value!=actual)failures.Add(name+" priority changed");
            var final=ReadAll(name+"_fps_end");
            if(manual && (final[Exposure].flags!=Manual || final[Exposure].value!=exposure.Value ||
                final[Gain].value!=gain))failures.Add(name+" manual lock lost during FPS window");
        }
        if(start==failures.Count)passed.Add(label);
    }

    // 检验低照开启后，单独切换曝光模式能否复位。命令后只读 KS，切勿先主动清零。
    static void LiveReset(int gain)
    {
        if(!priorityReady || !AutoCap(Exposure) || !Can(Exposure,-6) ||
           (properties!=null && (prioritySupport&2)==0))return;
        foreach(bool fromManual in new[]{true,false}){
            string name=fromManual?"manual_to_auto":"auto_to_manual";
            Set(Exposure,-6,fromManual?Manual:Auto);
            if(fromManual)Set(Gain,gain);
            try {SetPriority(1);}
            catch(IOException e){
                Skip(name,"cannot enable priority before transition: "+e.Message);
                continue;
            }
            Wait(1200);
            int before=PriorityRequest(false,-1,0).value;
            ReadAll(name+"_before");
            Set(Exposure,-6,fromManual?Auto:Manual);
            Wait(850);
            int after=PriorityRequest(false,-1,0).value;
            ReadAll(name+"_after");
            Record("live_mode_reset",Obj("name",name,"priority_before",before,"priority_after",after));
            if(before!=1 || after!=0)failures.Add(name+" priority not cleared by mode change");
            else passed.Add(name);
        }
    }

    static void Live(int e,int g,int w)
    {
        Record("live_plan",Obj("locked_exposure",e,"locked_gain",g,"locked_wb",w,
            "ae_initial",original[Exposure].flags==Auto,"awb_initial",original[White].flags==Auto));
        Lock(e,g,w);
        LiveRoll();
        LiveColor();
        LivePriority(-10,g);
        LivePriority(-6,g);
        LivePriority(null,g);
        LiveReset(g);
    }

    static void Exercise()
    {
        if(!Can(Exposure) || !Can(Gain) || !Can(White))
            throw new IOException("Missing initial exposure, gain or white balance. No changes allowed.");
        int e=lockExposure??(only=="live"?-6:Math.Min(-5,original[Exposure].value));
        int g=lockGain??(only=="live"?58:original[Gain].value);
        int w=lockWb??original[White].value;
        if(e>-5 || !Can(Exposure,e) || !Can(Gain,g) || !Can(White,w))
            throw new IOException("Lock values unavailable");
        if(priorityReady && initialPriority.value==1 && only!="light"){
            if(!AutoCap(Exposure) || (properties!=null && (prioritySupport&2)==0))
                throw new IOException("Cannot restore initial exposure priority");
            Set(Exposure,e,Auto);
            SetPriority(0);
            Wait(1000);
        }
        if(only=="sharp"){
            Lock(e,g,w);
            // 先用最费码率的档位预热，避免刚好在采样中途被迫降低 JPEG 质量。
            // 预热不计入样本，各组量化表仍由独立脚本逐帧核验。
            if(warmSharp){
                var saved=ReadAll("pre_sharp_warm");
                Set(Sharpness,255); Wait(700); Check(Sharpness,255);
                Set(Sharpness,saved[Sharpness]); Wait(160);
            }
            Levels(Sharpness,new[]{0,52,128,192,255});return;
        }
        if(only=="live"){Live(e,g,w);return;}
        if(only=="zoom175"){
            if(!Can(Zoom,175) || !Can(Roll,0))throw new IOException("175 unsupported");
            Lock(e,g,w);
            Set(Roll,0);
            Set(Zoom,100);
            Set(Zoom,175);
            Wait(400);
            Check(Zoom,175);
            Shot("zoom_175_start");
            FpsWindow("zoom_175_soak","ptz",null,60000,30,false);
            Check(Zoom,175);
            Shot("zoom_175_end");
            passed.Add("zoom175");
            return;
        }
        if(Wants("image") || Wants("ptz") || Wants("auto")){
            Lock(e,g,w);
            if(Wants("image")){
                Levels(Gain,new[]{0,midGain});
                Levels(Sharpness,new[]{0,52,128,192,255});
                Levels(Saturation,new[]{0,128});
            }
            if(Wants("ptz"))Ptz();
            if(Wants("auto")){
                AutoTransition(White,3100);
                AutoTransition(White,10000,"_10000");
                Set(White,w);
                AutoTransition(Exposure,-10);
                Lock(e,g,w);
                AutoTransition(Exposure,-8,"_minus8");
                AutoGain();
            }
        }
        if(Wants("backlight"))Backlight();
        if(Wants("light"))LowLight();
    }

    static void RecoverOne(int id,Reading setting)
    {
        try { Set(id,setting); }
        catch(Exception e) { recoveryErrors.Add("restore "+names[id]+" "+e.Message); }
    }

    // 每个控件独立恢复。原为 AE 时直接交回自动曝光，不把采样时的增益写回去。
    static void Restore()
    {
        restoring=true;
        try {
            bool restoreManualPriority=priorityAttempted && original[Exposure].flags==Manual && initialPriority.value==1;
            if(priorityAttempted && !restoreManualPriority)try {
                if(Read(Exposure).flags!=Auto)Set(Exposure,-5,Auto);
                SetPriority(initialPriority.value);
            }
                catch(Exception e){recoveryErrors.Add("restore priority "+e.Message);}
            bool axes=touched.Contains(Pan)||touched.Contains(Tilt);
            if(axes){
                RecoverOne(Zoom,new Reading(200,Manual));
                RecoverOne(Pan,original[Pan]);
                RecoverOne(Tilt,original[Tilt]);
            }
            if(touched.Contains(Zoom))RecoverOne(Zoom,original[Zoom]);
            foreach(int i in ids)if(touched.Contains(i) && (i==Roll || i<White || i==Light))RecoverOne(i,original[i]);
            if(touched.Contains(White)) RecoverOne(White,original[White]);
            if(touched.Contains(Exposure)||touched.Contains(Gain)){
                RecoverOne(Exposure,original[Exposure]);
                if(original[Exposure].flags==Manual) RecoverOne(Gain,original[Gain]);
            }
            if(restoreManualPriority)try {SetPriority(1);}
                catch(Exception e){recoveryErrors.Add("restore manual priority "+e.Message);}
            Thread.Sleep(1900);
            if(priorityReady)try{
                var value=PriorityRequest(false,-1,0);
                if(value.value!=initialPriority.value || value.flags!=initialPriority.flags)
                    recoveryErrors.Add("Final mismatch priority");
            }catch(Exception e){ recoveryErrors.Add("Final GET priority "+e.Message); }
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
            graph=new NativeCapture{FrameSampler=null};
            try {
                graph.Start(selected,30,IntPtr.Zero,new Size(1920,1080));
                Wait(1250);
                Probe();
                original=ReadAll("initial");
                NativeJson.WriteNew(FileAt("initial.json"),Obj("source","Windows DirectShow","parent",Parent,
                    "exposure_unit","log2 seconds","controls",Values(original)));
                var first=graph.ReadReceiveCounters();
                long start=clock.ElapsedMilliseconds;
                try {
                    Shot("initial");
                    if(exercise) Exercise();
                } finally {
                    if(AnyWrite) Restore();
                }
                if(AnyWrite && recoveryErrors.Count==0) Shot("restored");
                var end=graph.ReadReceiveCounters();
                double elapsed=(clock.ElapsedMilliseconds-start)/1000.0;
                double fps=(end.Frames-first.Frames)/elapsed;
                reception=Obj("mode",graph.ReceivedMode.ToString(),"elapsed_s",elapsed,"received",end.Frames-first.Frames,
                    "session_rejected",end.Rejected,"first_rejected",FramePump.firstRejected,"mean_rx_fps",fps,"last_age_s",end.LastFrameAgeSeconds,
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
            else if(opt=="--warm-sharp")warmSharp=true;
            else if(opt=="--dark")dark=true;
            else if(opt=="--extended")extended=true;
            else if(opt=="--only" && i+1<args.Length)only=args[++i];
            else if(opt=="--lock-exposure" && i+1<args.Length)lockExposure=Int32.Parse(args[++i]);
            else if(opt=="--lock-gain" && i+1<args.Length)lockGain=Int32.Parse(args[++i]);
            else if(opt=="--lock-wb" && i+1<args.Length)lockWb=Int32.Parse(args[++i]);
            else if(opt=="--gain" && i+1<args.Length)midGain=Int32.Parse(args[++i]);
            else if(opt=="--output" && i+1<args.Length)output=Path.GetFullPath(args[++i]);
            else if(opt=="--frames" && i+1<args.Length)frames=Int32.Parse(args[++i],CultureInfo.InvariantCulture);
            else throw new ArgumentException("Bad argument "+opt);
        }
        if(only=="extended")extended=true;
        if(warmSharp && (only!="sharp" || !exercise))
            throw new ArgumentException("--warm-sharp requires --exercise --only sharp");
        if(output==null || frames<1 || frames>8 || !new[]{"all","light","auto","image","ptz","backlight","extended","zoom175","live","sharp"}.Contains(only) || (!exercise && (only!="all" || dark || extended)) || midGain<=0)
            throw new ArgumentException("Use --output NEW_DIRECTORY [--frames 1..8] [--exercise [--only all|image|auto|backlight|ptz|light|extended|zoom175|live|sharp] [--extended] [--dark] [--lock-exposure -5 --lock-gain 124 --lock-wb 5700 --gain 96]]");
        if(Directory.Exists(output)||File.Exists(output))throw new IOException("Use a new output directory");
        Directory.CreateDirectory(output);
    }

    [STAThread] static int Main(string[] args)
    {
        Thread.CurrentThread.CurrentCulture = CultureInfo.InvariantCulture;
        Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){ e.Cancel=true;cancelled=true; };
        try{
            Parse(args);
            using(log=new StreamWriter(new FileStream(FileAt("events.jsonl"),FileMode.CreateNew,FileAccess.Write,FileShare.Read),new UTF8Encoding(false))){
                log.AutoFlush=true;
                Record("request",Obj("exercise",exercise,"only",only,"dark",dark,"extended",extended,"lock_exposure",lockExposure,"lock_gain",lockGain,"lock_wb",lockWb,"test_gain",midGain,"frames_per_group",frames,"warm_sharp",warmSharp));
                try{ Run(); }catch(Exception e){failures.Add(e.ToString());}
            }
            if(cancelled)failures.Add("Cancelled");
            int code=recoveryErrors.Count!=0 ? 2 : failures.Count!=0 ? 1 : 0;
            NativeJson.WriteNew(FileAt("report.json"),Obj("source","hardware_uvc_directshow","only",only,"dark",dark,"exercise",exercise,"extended",extended,
                "set_attempted",AnyWrite,"skipped",skipped,"passed_cases",passed,"exit_code",code,"errors",failures,
                "recovery_or_cleanup_errors",recoveryErrors,"restoration_verified",AnyWrite && recoveryErrors.Count==0,
                "reception",reception,"events",events,
                "scope","Original MJPEG samples and driver readback. Auto values may change. Exposure is Windows log2 seconds. No proof of NVS, raw sensor precision, rendered FPS, zero frame loss or visual quality."));
            foreach(string error in failures.Concat(recoveryErrors))Console.Error.WriteLine(error);
            Console.WriteLine("exit={0} cases={1} SET_attempted={2} recovery_errors={3} report={4}",code,passed.Count,AnyWrite,recoveryErrors.Count,FileAt("report.json"));
            return code;
        }catch(Exception e){Console.Error.WriteLine(e);return 2;}
    }
}
