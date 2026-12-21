// ED6325 的跨重启 UVC 验证。--prepare 成功后保留黑白和手动状态，--verify 结束恢复彩色 128 和自动曝光。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Diagnostics;
using System.Threading;
using SC2336.Uvc;

static class BootColorTest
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
    const ControlId Ae=ControlId.Exposure,Gain=ControlId.Gain,Sat=ControlId.Saturation;
    const ProfileFlags Unready=ProfileFlags.Dirty|ProfileFlags.Error;
    const ProfileFlags Saved=ProfileFlags.Present|ProfileFlags.Stored;
    static readonly List<object> events=new List<object>();
    static bool prepared,restoreAttempted,restored;
    static string restoreError;

    // 独占测试只检查占用情况，不向其他进程发送消息。
    static void Guard()
    {
        foreach(var p in Process.GetProcesses())using(p)
            if(p.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase))
                throw new IOException("AMCAP open");
    }
    static void Require(bool ok,string message)
    {
        if(!ok)throw new InvalidDataException(message);
    }
    static void Record(string stage,ProfileFlags profile,params object[] fields)
    {
        var row=NativeJson.Object(fields);
        row["utc"]=DateTime.UtcNow.ToString("o");
        row["phase"]=stage;
        row["profile_bits"]=(uint)profile;
        row["profile"]=profile.ToString();
        events.Add(row);
        Console.WriteLine(NativeJson.Encode(row));
    }

    // 读实际 UVC 控制值。颜色状态来自非零饱和度，此处没有打开视频流或检查像素。
    static void Check(StandardControls sdk,Sc2336Xu xu,string stage,int saturation,bool auto,bool loaded)
    {
        var a=sdk.Get(Ae);
        int g=sdk.Get(Gain).Value,level=sdk.Get(Sat).Value;
        bool color=sdk.GetColorEnabled();
        var flags=xu.GetPersistence();
        Record(stage,flags,"saturation",level,"color",color,"automatic",a.Automatic,
               "exposure",a.Value,"gain",g,"low_light",sdk.GetLowLight());
        Require((flags&Unready)==0 && (flags&ProfileFlags.Present)!=0,"NVS not ready");
        if(loaded)Require((flags&(Saved|ProfileFlags.Loaded))==(Saved|ProfileFlags.Loaded),"NVS profile not loaded");
        Require(level==saturation && color==(saturation!=0),stage+" saturation or color mismatch");
        Require(a.Automatic==auto && (auto || (a.Value==-9 && g==41)),stage+" AE or gain mismatch");
    }

    // 必须亲眼读到 Pending→Committed。单独看到 Stored 可能只是上一次提交。
    static void WaitStored(Sc2336Xu xu,string phase)
    {
        var elapsed=Stopwatch.StartNew();
        var flags=xu.GetPersistence();
        Record(phase+"_pending",flags);
        Require((flags&ProfileFlags.Dirty)!=0,"NVS dirty transition missing");
        while((flags&ProfileFlags.Dirty)!=0 && elapsed.ElapsedMilliseconds<6500){
            Thread.Sleep(100);
            flags=xu.GetPersistence();
        }
        Record(phase+"_commit",flags,"wait_ms",elapsed.ElapsedMilliseconds);
        Require((flags&(Unready|Saved))==Saved,"NVS commit not confirmed");
    }

    // 恢复时分别尝试彩色和 AE，一项失败也继续另一项。任何错误均保留在报告。
    static void Restore(StandardControls sdk,Sc2336Xu xu)
    {
        restoreAttempted=true;
        var failures=new List<string>();
        try{sdk.SetManual(Sat,128);}catch(Exception e){failures.Add(e.ToString());}
        try{sdk.SetAutomatic(Ae,true);}catch(Exception e){failures.Add(e.ToString());}
        try{WaitStored(xu,"restore");}catch(Exception e){failures.Add(e.ToString());}
        try{Check(sdk,xu,"restored",128,true,false);}catch(Exception e){failures.Add(e.ToString());}
        restored=failures.Count==0;
        if(!restored)restoreError=String.Join(Environment.NewLine,failures);
    }

    // 不开流，避免新固件的开流 AE 掩盖开机 AE。两阶段之间由外部 J15 记录证明重启。
    internal static void Run(bool prepare, bool inspectOnly=false)
    {
        Guard();
        var devices=NativeDevice.Enumerate();
        object filter=null;
        try {
            Guid iid=typeof(IBaseFilter).GUID;
            Select(devices).Moniker.BindToObject(null,null,ref iid,out filter);
            using(var sdk=StandardControls.Attach(filter))
            using(var xu=Sc2336Xu.Attach(filter)){
                if(inspectOnly){
                    Check(sdk,xu,"trial_before_stream",137,true,true);
                    return;
                }
                if(prepare)Check(sdk,xu,"baseline",128,true,false);
                Guard();
                try {
                    if(prepare){
                        var read=sdk.SetManual(Sat,137);
                        sdk.SetManual(Sat,0);
                        Record("color_to_mono",xu.GetPersistence(),"previous_saturation",read.Value,"saturation",sdk.Get(Sat).Value);
                        sdk.SetManual(Ae,-9);
                        sdk.SetManual(Gain,41);
                        WaitStored(xu,"prepare");
                        Check(sdk,xu,"prepared",0,false,false);
                        prepared=true;
                    } else {
                        Check(sdk,xu,"after_reboot",137,true,true);
                    }
                } finally {
                    if(!prepared)Restore(sdk,xu);
                }
            }
        } finally {
            try{NativeCom.Release(filter);}finally{foreach(var d in devices)d.Dispose();}
        }
    }

    [STAThread] static int Main(string[] args)
    {
        if(args.Length!=3 || args[0]!="--output" || Directory.Exists(args[1]) ||
           (args[2]!="--prepare" && args[2]!="--verify")){
            Console.Error.WriteLine("BootColorTest --output NEW_DIRECTORY --prepare|--verify");
            return 2;
        }
        Directory.CreateDirectory(args[1]);
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        string error=null;
        int rc=0;
        try{Run(args[2]=="--prepare");}
        catch(Exception ex){error=ex.ToString();rc=ex is InvalidDataException?3:1;}
        if(restoreAttempted && !restored)rc=2;
        if(error!=null)Console.WriteLine(error);
        if(restoreError!=null)Console.WriteLine(restoreError);
        NativeJson.WriteNew(Path.Combine(args[1],"report.json"),NativeJson.Object("parent",Parent,
            "mode",args[2],"stream_started",false,"events",events,"prepared_for_reboot",prepared,
            "restoration_attempted",restoreAttempted,"restoration_verified",restored,
            "error",error,"restore_error",restoreError,"exit_code",rc));
        return rc;
    }
}
#if !BOOT_COLOR_CHECK
static class FramePump { public static void Capture(IntPtr p,int n){} }
#endif

