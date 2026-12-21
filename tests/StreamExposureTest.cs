// ED6325 开流和重新开流前后读回自动曝光。仅 --exercise 实机运行，结束恢复原设置。
using System.Drawing;using System.Diagnostics;
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using SC2336.Uvc;

static class StreamExposureTest
{
    const string Parent=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    static NativeDevice Select(List<NativeDevice> devices)
    {
        var choices = devices.Where(d=>d.IsP4x).ToList();
        if (choices.Count != 1) throw new IOException("Expected one P4 UVC device");
        var d0=choices[0];
        var parts=d0.Path.Split('#');
        if(parts.Length<4 || !String.Equals(parts[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase)
                || d0.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)<0)
            throw new IOException("Not SC2336 MI_00");
        var list=NativePnpInventory.Read(new List<string>());
        var roots=list.FindAll(p=>p.InstanceId.StartsWith(@"USB\VID_303A&PID_8000\",StringComparison.OrdinalIgnoreCase));
        string instance=@"USB\"+parts[1]+@"\"+parts[2];
        if(roots.Count!=1 || !String.Equals(roots[0].InstanceId,Parent,StringComparison.OrdinalIgnoreCase)
                || !list.Exists(p=>String.Equals(p.InstanceId,instance,StringComparison.OrdinalIgnoreCase)))
            throw new IOException("Expected SC2336-ED6325 and matching MI_00");
        return d0;
    }



    const ControlId Ae=ControlId.Exposure,Gain=ControlId.Gain;
    static readonly List<object> events=new List<object>();
    static readonly List<string> failed=new List<string>();
    static bool attempted,restored;
    static ControlReading original;
    static int gain;
    static bool low;
    // 每次新建图表前先确认没有其他 AMCAP 正在占用。
    static void Guard(){
        foreach(var p in Process.GetProcesses())using(p)
            if(p.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase))throw new IOException("AMCAP open");
    }
    static void Idle(Action<StandardControls> act){
        var ds=NativeDevice.Enumerate();
        object filter=null;
        try {
            Guid iid=typeof(IBaseFilter).GUID;
            Select(ds).Moniker.BindToObject(null,null,ref iid,out filter);
            using(var sdk=StandardControls.Attach(filter))act(sdk);
        } finally {try{NativeCom.Release(filter);}finally{foreach(var d in ds)d.Dispose();}}
    }
    static void Sample(StandardControls s,string tag,bool? automatic,NativeCapture graph=null){
        var a=s.Get(Ae);
        int g=s.Get(Gain).Value;
        bool l=s.GetLowLight();
        var row=NativeJson.Object("utc",DateTime.UtcNow.ToString("o"),"phase",tag,"automatic",a.Automatic,"exposure",a.Value,"gain",g,"low",l);
        if(graph!=null){
            var r=graph.ReadReceiveCounters();
            row["frames"]=r.Frames;row["rejected"]=r.Rejected;row["age"]=r.LastFrameAgeSeconds;
            if(r.Frames<5 || r.Rejected>0 || r.LastFrameAgeSeconds>0.5)failed.Add(tag+" frame integrity");
        }
        events.Add(row);Console.WriteLine(NativeJson.Encode(row));
        if(automatic.HasValue && (automatic.Value!=a.Automatic || (!automatic.Value && (a.Value!=-9 || g!=41))))failed.Add(tag+" exposure");
    }
    static void Manual(StandardControls s){
        s.SetLowLight(false);
        s.SetManual(Ae,-9);s.SetManual(Gain,41);
    }
    // 两次启动均使用独立图表。首次启动后明确指定手动，防止误把定时抢回当成开流默认。
    static void Stream(bool first){
        Guard();
        var ds=NativeDevice.Enumerate();
        var graph=new NativeCapture{FrameSampler=null};
        try{
            graph.Start(Select(ds),30,IntPtr.Zero,new Size(1920,1080));
            using(var s=StandardControls.Attach(graph.ControlSource)){
                Thread.Sleep(1100);
                Sample(s,first?"first":"reopen",true,graph);
                if(first){
                    Guard();Manual(s);Thread.Sleep(1600);
                    Sample(s,"manual_live",false,graph);
                }
            }
        } finally{
            try{graph.Dispose();if(!String.IsNullOrEmpty(graph.CleanupError))failed.Add(graph.CleanupError);}
            finally{foreach(var d in ds)d.Dispose();}
        }
        Thread.Sleep(700);
    }
    static void Run(){
        Guard();
        try {
            Idle(s=>{
                original=s.Get(Ae);gain=s.Get(Gain).Value;low=s.GetLowLight();
                Sample(s,"initial",null);
                attempted=true;Manual(s);Thread.Sleep(2000);
                Sample(s,"manual_idle",false);
            });
            Stream(true);
            Idle(s=>Sample(s,"after_stop",null));
            Stream(false);
        } finally{
            if(attempted)Idle(s=>{
                if(original.Automatic)s.SetAutomatic(Ae,true);
                else {s.SetManual(Ae,original.Value);s.SetManual(Gain,gain);}
                s.SetLowLight(low);Thread.Sleep(1900);
                Sample(s,"restored",null);
                var a=s.Get(Ae);
                restored=a.Automatic==original.Automatic && s.GetLowLight()==low &&
                    (original.Automatic || (a.Value==original.Value && s.Get(Gain).Value==gain));
                if(!restored)failed.Add("restore mismatch");
            });
        }
    }
    [STAThread] static int Main(string[] args){
        if(args.Length!=3 || args[0]!="--output" || args[2]!="--exercise" || Directory.Exists(args[1]))return 2;
        Directory.CreateDirectory(args[1]);
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        string error=null;
        try {Run();}catch(Exception ex){error=ex.ToString();Console.WriteLine(error);}
        int rc=attempted&&!restored?2:error!=null?1:failed.Count>0?3:0;
        NativeJson.WriteNew(Path.Combine(args[1],"report.json"),NativeJson.Object("parent",Parent,"exit_code",rc,
           "error",error,"restoration_verified",restored,"events",events,"unmet",failed));
        return rc;
    }
}
static class FramePump { public static void Capture(IntPtr p,int n){} }

