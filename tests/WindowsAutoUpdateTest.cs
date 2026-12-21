// 只绑定 ED6325 的 UVC 筛选器，订阅 Windows KS 自动更新事件。无视频图、无属性 SET、无 AMCAP。
// --output 全新目录 [--seconds 90]。ready.json 出现后，可在另一进程运行系统属性页试验。
// events.jsonl 按 UTC 和单调时钟记录唤醒。事件无控件标识，多个通知可能合并成一次唤醒。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

static class WindowsAutoUpdateTest
{
    const string Parent=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    // Windows SDK ksmedia.h 中 KSEVENTSETID_VIDCAPNotify 复用 VIDCAPTOSTI，自动更新的枚举值为 1。
    static readonly Guid Notify=new Guid("DB47DE20-F628-11D1-BA41-00A0C90D2B05");
    const uint AutoUpdate=1, BasicSupport=0x200, Enable=1, EventHandle=1;
    static readonly Stopwatch clock=Stopwatch.StartNew();
    static readonly Dictionary<string,object> report=NativeJson.Object("source","DirectShow source filter IKsControl::KsEvent",
        "event_set",Notify.ToString(),"event_id",AutoUpdate,"event_name","KSEVENT_VIDCAP_AUTO_UPDATE",
        "property_writes",false,"stream_opened",false,"registered",false,"disabled",false,"started_utc",Utc(),
        "scope","Auto-reset event wakeups can coalesce and do not identify the property or prove that a UI updated.");
    static volatile bool cancelled;
    static int seconds=90;
    static string output;
    static StreamWriter log;
    static long signals;
    static bool registered,disabled;
    static string Utc(){return DateTime.UtcNow.ToString("o",CultureInfo.InvariantCulture);}
    static string At(string file){return Path.Combine(output,file);}

    // KSEVENT 位于筛选器上，不带节点号。x86 的 KSEVENTDATA 是一个 ULONG 加三个指针宽度字段。
    [StructLayout(LayoutKind.Sequential)]
    struct KsEventHeader { public Guid Set; public uint Id,Flags; }
    [StructLayout(LayoutKind.Sequential)]
    struct KsEventData { public uint Type; public IntPtr Handle,Reserved0,Reserved1; }
    [ComImport,Guid("28F54685-06FD-11D2-B27A-00A0C9223196"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsControl
    {
        [PreserveSig] int KsProperty(IntPtr p,uint n,IntPtr data,uint length,out uint bytes);
        [PreserveSig] int KsMethod(IntPtr p,uint n,IntPtr data,uint length,out uint bytes);
        [PreserveSig] int KsEvent(IntPtr p,uint n,IntPtr data,uint length,out uint bytes);
    }

    static void Record(string action,object data)
    {
        log.WriteLine(NativeJson.Encode(NativeJson.Object("utc",Utc(),"elapsed_ms",clock.ElapsedMilliseconds,
            "action",action,"data",data)));
    }

    // 同型号只允许一台。MI_00 与同一台 USB 复合设备的父设备实例均须存在。
    static NativeDevice Select(List<NativeDevice> all)
    {
        var p4=all.Where(d=>d.IsP4x).ToList();
        if(p4.Count!=1)throw new IOException("Expected one P4 UVC device");
        var d0=p4[0];
        var parts=d0.Path.Split('#');
        if(parts.Length<4 || !String.Equals(parts[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase) ||
           d0.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)<0)throw new IOException("Not SC2336 MI_00");
        var warnings=new List<string>();
        var list=NativePnpInventory.Read(warnings);
        string instance=@"USB\"+parts[1]+@"\"+parts[2];
        var roots=list.FindAll(p=>p.InstanceId.StartsWith(@"USB\VID_303A&PID_8000\",StringComparison.OrdinalIgnoreCase));
        if(roots.Count!=1 || !String.Equals(roots[0].InstanceId,Parent,StringComparison.OrdinalIgnoreCase) ||
           !list.Exists(p=>String.Equals(p.InstanceId,instance,StringComparison.OrdinalIgnoreCase)))
            throw new IOException("Expected one ED6325 USB parent and matching MI_00");
        report["device"]=NativeJson.Object("name",d0.Name,"moniker",d0.Path,"parent",Parent);
        return d0;
    }

    // 查询支持与实际注册分别取证。某些代理不转发 BASICSUPPORT，仍要尝试真正的 ENABLE。
    static void Listen(object source)
    {
        var ks=source as IKsControl;
        if(ks==null)throw new IOException("Source filter does not expose IKsControl");
        int n=Marshal.SizeOf(typeof(KsEventHeader)),size=Marshal.SizeOf(typeof(KsEventData));
        if(IntPtr.Size!=4 || n!=24 || size!=16)throw new InvalidDataException("Unexpected x86 KS layout");
        using(var signal=new AutoResetEvent(false)){
            IntPtr header=IntPtr.Zero,data=IntPtr.Zero;
            try {
                header=Marshal.AllocHGlobal(n);
                data=Marshal.AllocHGlobal(size);
                var key=new KsEventHeader{Set=Notify,Id=AutoUpdate,Flags=BasicSupport};
                Marshal.StructureToPtr(key,header,false);
                Marshal.WriteInt32(data,0);
                uint bytes;
                int hr=ks.KsEvent(header,(uint)n,data,4,out bytes);
                report["basic_support"]=NativeJson.Object("hr",hr.ToString("X8"),"bytes",bytes,
                    "mask",hr==0 && bytes==4?(object)Marshal.ReadInt32(data):null);
                Record("basic_support",report["basic_support"]);
                key.Flags=Enable;
                Marshal.StructureToPtr(key,header,false);
                Marshal.StructureToPtr(new KsEventData{Type=EventHandle,Handle=signal.SafeWaitHandle.DangerousGetHandle()},data,false);
                hr=ks.KsEvent(header,(uint)n,data,(uint)size,out bytes);
                registered=hr==0;
                report["registered"]=registered;
                report["enable_hr"]=hr.ToString("X8");
                Record("enable",NativeJson.Object("hr",hr.ToString("X8"),"registered",registered,"bytes",bytes));
                if(!registered)return;

                long begin=clock.ElapsedMilliseconds;
                report["enabled_utc"]=Utc();
                NativeJson.WriteNew(At("ready.part"),NativeJson.Object("utc",Utc(),"registered",true,
                    "seconds",seconds,"pid",Process.GetCurrentProcess().Id,"device",report["device"]));
                File.Move(At("ready.part"),At("ready.json"));
                Console.WriteLine("READY seconds={0} output={1}",seconds,output);
                long last=begin;
                while(!cancelled && clock.ElapsedMilliseconds-begin<seconds*1000L){
                    Application.DoEvents();
                    if(File.Exists(At("stop.request")))break;
                    if(!signal.WaitOne(50))continue;
                    long now=clock.ElapsedMilliseconds;
                    string stamp=Utc();
                    if(++signals==1)report["first_signal_utc"]=stamp;
                    report["last_signal_utc"]=stamp;
                    Record("signal",NativeJson.Object("index",signals,"after_enable_ms",now-begin,"gap_ms",now-last));
                    last=now;
                }
                report["listen_ms"]=clock.ElapsedMilliseconds-begin;
                report["stop"]=cancelled?"ctrl_c":File.Exists(At("stop.request"))?"stop.request":"timeout";
            } finally {
                try {
                    // 使用与 ENABLE 相同的 KSEVENTDATA 地址。仅撤销本进程注册，先撤销再关闭句柄。
                    if(registered){
                        uint bytes;
                        int hr=ks.KsEvent(IntPtr.Zero,0,data,(uint)size,out bytes);
                        disabled=hr==0;
                        report["disabled"]=disabled;
                        report["disable_hr"]=hr.ToString("X8");
                        Record("disable",NativeJson.Object("hr",hr.ToString("X8"),"bytes",bytes));
                    }
                } finally {
                    GC.KeepAlive(signal);
                    if(data!=IntPtr.Zero)Marshal.FreeHGlobal(data);
                    if(header!=IntPtr.Zero)Marshal.FreeHGlobal(header);
                }
            }
        }
    }

    static void Run()
    {
        var all=NativeDevice.Enumerate();
        object filter=null;
        try {
            var dev=Select(all);
            Record("device",report["device"]);
            Guid iid=typeof(IBaseFilter).GUID;
            dev.Moniker.BindToObject(null,null,ref iid,out filter);
            Listen(filter);
        } finally {
            try {NativeCom.Release(filter);}
            finally {foreach(var dev in all)dev.Dispose();}
        }
    }

    static void Parse(string[] args)
    {
        var options=new HashSet<string>();
        for(int i=0;i<args.Length;i++){
            string option=args[i];
            if(!options.Add(option) || ++i>=args.Length)throw new ArgumentException("Bad option "+option);
            if(option=="--output")output=Path.GetFullPath(args[i]);
            else if(option=="--seconds")seconds=Int32.Parse(args[i]);
            else throw new ArgumentException("Unknown option "+option);
        }
        if(output==null || seconds<1 || seconds>3600)throw new ArgumentException("Use --output NEW_DIRECTORY [--seconds 1..3600]");
        if(Directory.Exists(output)||File.Exists(output))throw new IOException("Use a new output directory");
        Directory.CreateDirectory(output);
    }

    [STAThread] static int Main(string[] args)
    {
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){e.Cancel=true;cancelled=true;};
        try {
            Parse(args);
            report["requested_seconds"]=seconds;
            using(log=new StreamWriter(new FileStream(At("events.jsonl"),FileMode.CreateNew,FileAccess.Write,FileShare.Read),new UTF8Encoding(false))){
                log.AutoFlush=true;
                try{Run();}
                catch(Exception e){report["error"]=e.ToString();Console.Error.WriteLine(e);}
            }
            int code=report.ContainsKey("error") || (registered&&!disabled)?2:!registered?3:signals==0?1:0;
            report["signals"]=signals;
            report["exit_code"]=code;
            report["finished_utc"]=Utc();
            NativeJson.WriteNew(At("report.json"),report);
            Console.WriteLine("exit={0} registered={1} signals={2} disabled={3}",code,registered,signals,disabled);
            return code;
        } catch(Exception e){Console.Error.WriteLine(e);return 2;}
    }
}
