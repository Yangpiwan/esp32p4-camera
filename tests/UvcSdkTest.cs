// 使用真正的 UVC 源筛选器和已编译 SDK。默认仅读取。--exercise 暂改 RGB，--defaults 单独验证复位。
// 写入前保存初始状态。自动白平衡、自动曝光和随动增益验证模式，不将瞬时值当作固定目标。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using SC2336.Uvc;

static class UvcSdkTest
{
    const int White=7,Backlight=8,Gain=9,Exposure=10,Auto=1,Manual=2;
    const string Parent=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    static readonly int[] ids={0,1,2,3,4,5,White,Exposure,Gain,Backlight};
    static readonly string[] labels={"brightness","contrast","hue","saturation","sharpness","gamma","color","wb","backlight","gain","exposure"};
    static readonly int[] fixedDefaults={0,128,0,128,52,100};
    static readonly List<string> errors=new List<string>(),restoreErrors=new List<string>();
    static readonly List<object> events=new List<object>();
    static string mode="--read",output;
    static bool changed,resetAttempted,rgbAttempted,verified;
    static volatile bool cancelled;
    static ProcAmp proc;
    static CameraControl camera;
    static Sc2336Xu xu;
    static RgbLevels oldRgb;
    static Control[] original;
    static int oldHz;

    static void Require(bool condition,string issue){if(!condition)throw new IOException(issue);}
    static void Record(string action,object data)
    {
        events.Add(NativeJson.Object("utc",DateTime.UtcNow.ToString("o"),"action",action,"data",data));
    }
    static int[] Triple(RgbLevels v){return new[]{v.Red,v.Green,v.Blue};}
    static bool Neutral(RgbLevels r){return r.Red==50 && r.Green==50 && r.Blue==50;}
    static void CheckCancel(){if(cancelled)throw new OperationCanceledException("Cancelled");}

    // 核对唯一的 MI_00 与 USB 父设备，不从视频友好名称推断序列号。
    static NativeDevice Select(List<NativeDevice> devices)
    {
        var p4=devices.Where(d=>d.IsP4x).ToList();
        Require(p4.Count==1,"Require exactly one P4 UVC device");
        var target=p4[0];
        var parts=target.Path.Split('#');
        Require(parts.Length>=4 && String.Equals(parts[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase)
            && target.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)>=0,"Unexpected MI_00");
        var list=NativePnpInventory.Read(new List<string>());
        var roots=list.FindAll(p=>p.InstanceId.StartsWith(@"USB\VID_303A&PID_8000\",StringComparison.OrdinalIgnoreCase));
        string instance=@"USB\"+parts[1]+@"\"+parts[2];
        Require(roots.Count==1 && String.Equals(roots[0].InstanceId,Parent,StringComparison.OrdinalIgnoreCase)
            && list.Exists(p=>String.Equals(p.InstanceId,instance,StringComparison.OrdinalIgnoreCase)),"Expected SC2336-ED6325");
        Record("device",NativeJson.Object("name",target.Name,"moniker",target.Path,"parent",Parent));
        return target;
    }

    // 与工频验收工具相同的标准 KS 属性。仅复位测试需要工频快照和恢复。
    [StructLayout(LayoutKind.Sequential,Size=40)]
    struct Frequency {public Guid set;public uint id,operation;public int value;public uint flags,caps;}
    [ComImport,Guid("31EFAC30-515C-11D0-A9AA-00AA0061BE93"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsPropertySet {
        [PreserveSig] int Set(ref Guid set,uint id,ref Frequency instance,uint instanceSize,ref Frequency data,uint length);
        [PreserveSig] int Get(ref Guid set,uint id,ref Frequency instance,uint instanceSize,ref Frequency data,uint length,out uint copied);
    }
    static IKsPropertySet ks;
    static int PowerLine(int value=-1)
    {
        Guid set=new Guid("C6E13360-30AC-11D0-A18C-00A0C9118956");
        var data=new Frequency{set=set,id=13,operation=value<0?1u:2u,value=value,flags=value<0?0u:2u};
        var copy=data;uint n=0;
        int hr=value<0?ks.Get(ref set,13,ref copy,40,ref data,40,out n):ks.Set(ref set,13,ref copy,40,ref data,40);
        Require(hr==0 && (value>=0 || (n>=32 && data.value>=0 && data.value<=2)),"Power line HRESULT "+hr.ToString("X8"));
        return data.value;
    }

    struct Control { public int value,flags,def; }
    static Control Read(int i)
    {
        Control x=new Control();
        int min,max,step,caps;
        int hr=i==Exposure ? camera.GetRange(4,out min,out max,out step,out x.def,out caps)
                           : proc.GetRange(i,out min,out max,out step,out x.def,out caps);
        Require(hr==0,"Range unavailable "+labels[i]);
        hr=i==Exposure ? camera.Get(4,out x.value,out x.flags) : proc.Get(i,out x.value,out x.flags);
        Require(hr==0 && x.value>=min && x.value<=max && (x.flags==Auto || x.flags==Manual),"Invalid GET "+labels[i]);
        return x;
    }
    static Control[] ReadControls(string stage)
    {
        var result=new Control[labels.Length];
        var values=NativeJson.Object();
        foreach(int i in ids){
            var x=result[i]=Read(i);
            values[labels[i]]=NativeJson.Object("raw",x.value,"flags",x.flags,"default",x.def);
        }
        Record(stage,values);
        return result;
    }
    static void Apply(int i,int value,int flags)
    {
        int hr=i==Exposure?camera.Set(4,value,flags):proc.Set(i,value,flags);
        Record("standard_set",NativeJson.Object("id",labels[i],"value",value,"flags",flags,"hr",hr.ToString("X8")));
        Require(hr==0,"SET failed "+labels[i]);
        Thread.Sleep(160);
        Control read=Read(i);
        Require(read.flags==flags && (flags==Auto || read.value==value),"SET readback "+labels[i]);
    }

    // 只看真实测量状态。未接检测板允许通信成功，数值为空。
    static RgbLevels ReadXu(string stage)
    {
        var t=xu.GetTemperature();
        var v=xu.GetVoltage();
        var a=xu.GetCurrent();
        var rgb=xu.GetRgb();
        byte reset=xu.GetResetCode();
        var flags=xu.GetPersistence();
        var values=NativeJson.Object("node",xu.NodeId,"temperature_status",t.Status.ToString(),"celsius",t.Celsius,
            "voltage_status",v.Status.ToString(),"mV",v.Millivolts,"current_status",a.Status.ToString(),"mA",a.Milliamps,
            "rgb",Triple(rgb),"reset_get",reset,"profile_bits",(uint)flags,"profile",flags.ToString());
        Record(stage,values);
        Console.WriteLine("{0} {1}",stage,NativeJson.Encode(values));
        Require(t.Status!=TemperatureStatus.Valid || t.IsValid,"Invalid temperature");
        Require(v.IsValid || (v.Status!=PowerStatus.Valid && v.Status!=PowerStatus.VoltageOnly && v.Status!=PowerStatus.CurrentFault),"Invalid supply");
        Require(a.Status!=PowerStatus.Valid || a.IsValid,"Invalid current");
        return rgb;
    }
    static void CheckProfile(bool wait)
    {
        var state=xu.GetPersistence();
        for(int n=0;wait && n<45 && (state&ProfileFlags.Dirty)!=0;n++){
            Thread.Sleep(100);state=xu.GetPersistence();
        }
        Record(wait?"profile_after_restore":"profile_before_write",(uint)state);
        Require((state&(ProfileFlags.Present|ProfileFlags.Dirty|ProfileFlags.Error))==ProfileFlags.Present,"Profile not ready "+state);
        if(wait)Require((state&ProfileFlags.Stored)!=0,"Profile not stored");
    }

    // 自动模式的 WB、曝光、增益会随光变化。其余图像值必须与设备声明及口内场景默认同时吻合。
    static void CheckDefaults(Control[] values,RgbLevels rgb,bool afterReset)
    {
        for(int i=0;i<6;i++)Require(values[i].flags==Manual && values[i].def==fixedDefaults[i] &&
            values[i].value==fixedDefaults[i],"Non-default "+labels[i]);
        Require(values[White].def==5700 && values[White].flags==(afterReset?Manual:Auto) &&
            (!afterReset || values[White].value==5700),"White balance mode or default mismatch");
        Require(values[Exposure].flags==Auto && values[Exposure].def==-6 && values[Gain].def==0 &&
            values[Gain].flags==Manual,"Exposure or coupled gain mode mismatch");
        Require(values[Backlight].flags==Manual && values[Backlight].value==0 && values[Backlight].def==0,"Backlight must be off");
        Require(Neutral(rgb),"RGB must be neutral");
    }
    static void Exercise()
    {
        var wb=original[White];
        changed=true;
        if(wb.flags==Auto)Apply(White,5700,Manual);
        Require(Read(White).flags==Manual,"Manual WB required");
        CheckCancel();
        int red=oldRgb.Red>=100?99:oldRgb.Red+1;
        rgbAttempted=true;
        var check=xu.SetRgb(red,oldRgb.Green,oldRgb.Blue);
        Record("temporary_rgb_readback",Triple(check));
        Thread.Sleep(150);
        Require(Triple(xu.GetRgb()).SequenceEqual(Triple(check)),"RGB changed after readback");
        verified=true;
    }
    static void Defaults()
    {
        CheckDefaults(original,oldRgb,false);
        oldHz=PowerLine();
        Record("power_line_before",oldHz);
        CheckCancel();
        resetAttempted=changed=true;
        xu.RequestDefaults();
        Thread.Sleep(500);
        CheckDefaults(ReadControls("post_reset"),ReadXu("post_reset_xu"),true);
        int current=PowerLine();Record("power_line_reset",current);
        Require(current==1,"Expected 50 Hz dental default");
        verified=true;
    }
    static void Recover(string step,Action action)
    {
        try{action();}catch(Exception e){restoreErrors.Add(step+" "+e.Message);}
    }

    // RGB 先在手动档恢复，再交还原来的白平衡模式。每个恢复项独立，不能因一项读错停止其余恢复。
    static void Restore()
    {
        if(rgbAttempted)Recover("RGB",delegate{
            var result=xu.SetRgb(oldRgb.Red,oldRgb.Green,oldRgb.Blue);
            Record("restored_rgb",Triple(result));
        });
        if(resetAttempted){
            Recover("power line",delegate{
                if(PowerLine()!=oldHz){PowerLine(oldHz);Thread.Sleep(150);}
                Require(PowerLine()==oldHz,"Power line restore mismatch");
            });
            foreach(int id in new[]{0,1,2,3,4,5,Backlight})Recover(labels[id],delegate{
                var now=Read(id);
                if(now.value!=original[id].value || now.flags!=original[id].flags)Apply(id,original[id].value,original[id].flags);
            });
            Recover("auto exposure",delegate{
                if(Read(Exposure).flags!=Auto)Apply(Exposure,original[Exposure].value,Auto);
            });
        }
        if(original[White].flags==Auto || resetAttempted)
            Recover("white balance",delegate{Apply(White,original[White].value,original[White].flags);});
        Recover("profile",delegate{Thread.Sleep(1450);CheckProfile(true);});
        Recover("verify",delegate{
            var rgb=ReadXu("restored_xu");
            Require(Triple(rgb).SequenceEqual(Triple(oldRgb)),"RGB restore mismatch");
            if(resetAttempted)CheckDefaults(ReadControls("restored"),rgb,false);
            var wb=Read(White);
            Record("restored_wb",NativeJson.Object("value",wb.value,"flags",wb.flags));
            Require(wb.flags==original[White].flags && (wb.flags==Auto || wb.value==original[White].value),"WB restore mismatch");
        });
    }
    static void Run()
    {
        var devices=NativeDevice.Enumerate();
        object filter=null;
        try{
            var device=Select(devices);
            Guid iid=typeof(IBaseFilter).GUID;
            device.Moniker.BindToObject(null,null,ref iid,out filter);
            using(xu=Sc2336Xu.Attach(filter)){
                oldRgb=ReadXu("initial_xu");
                if(mode=="--read"){verified=true;return;}
                proc=filter as ProcAmp;
                Require(proc!=null,"IAMVideoProcAmp not available");
                if(mode=="--defaults"){
                    camera=filter as CameraControl;
                    ks=filter as IKsPropertySet;
                    Require(camera!=null && ks!=null,"Cannot verify or restore exposure and frequency");
                    original=ReadControls("initial_controls");
                }else{
                    original=new Control[labels.Length];
                    original[White]=Read(White);
                    Record("initial_wb",NativeJson.Object("value",original[White].value,"flags",original[White].flags));
                }
                CheckProfile(false);
                CheckCancel();
                NativeJson.WriteNew(Path.Combine(output,"before.json"),events);
                try{
                    if(mode=="--exercise")Exercise();
                    else Defaults();
                }finally{if(changed)Restore();}
            }
        }finally{
            xu=null;proc=null;camera=null;ks=null;
            try{NativeCom.Release(filter);}finally{foreach(var d in devices)d.Dispose();}
        }
    }
    [STAThread] static int Main(string[] args)
    {
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){cancelled=true;e.Cancel=true;};
        try{
            bool option=false;
            for(int i=0;i<args.Length;i++){
                if(args[i]=="--output" && output==null && i+1<args.Length) output=Path.GetFullPath(args[++i]);
                else if(!option && (args[i]=="--read" || args[i]=="--exercise" || args[i]=="--defaults")){mode=args[i];option=true;}
                else throw new ArgumentException("Use --output NEW_DIRECTORY [--read | --exercise | --defaults]");
            }
            if(output==null || Directory.Exists(output) || File.Exists(output))throw new ArgumentException("Specify --output NEW_DIRECTORY");
            Directory.CreateDirectory(output);
            try {Run();}catch(Exception e){errors.Add(e.ToString());}
            if(cancelled)errors.Add("Cancelled");
            int code=restoreErrors.Count>0 ? 2 : errors.Count>0 || !verified ? 1 : 0;
            foreach(string error in errors.Concat(restoreErrors))Console.Error.WriteLine(error);
            NativeJson.WriteNew(Path.Combine(output,"report.json"),NativeJson.Object("mode",mode,"exit_code",code,
                "source","SC2336.Uvc.dll via DirectShow source filter","verified",verified,"set_attempted",changed,
                "reset_attempted",resetAttempted,"rgb_attempted",rgbAttempted,"restore_verified",changed && restoreErrors.Count==0,
                "errors",errors,"restore_errors",restoreErrors,"events",events));
            Console.WriteLine("exit={0}, verified={1}, set_attempted={2}, restore_errors={3}",code,verified,changed,restoreErrors.Count);
            return code;
        }catch(Exception e){Console.Error.WriteLine(e);return 2;}
    }
}
