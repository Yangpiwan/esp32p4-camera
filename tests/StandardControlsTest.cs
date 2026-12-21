// 仅绑定 ED6325 的 UVC 源。默认只读，--exercise 测亮度和工频，--camera 测数字取景与低照度。
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using SC2336.Uvc;

static class StandardControlsTest
{
    const string Parent=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    static readonly List<object> events=new List<object>();
    static readonly List<string> restoreErrors=new List<string>();
    static readonly List<string> unavailable=new List<string>();
    static readonly Dictionary<ControlId,ControlReading> originalValues=new Dictionary<ControlId,ControlReading>();
    static volatile bool cancelled;
    static bool brightnessAttempted,frequencyAttempted,ptzAttempted,lightAttempted,verified;
    static bool AnyWrite { get { return brightnessAttempted || frequencyAttempted || ptzAttempted || lightAttempted; } }
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Locate_DevNodeW(out uint node,string instance,uint flags);
    [DllImport("cfgmgr32.dll",ExactSpelling=true)]
    static extern uint CM_Get_Parent(out uint parent,uint node,uint flags);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Get_Device_IDW(uint node,StringBuilder id,uint size,uint flags);

    // 直接核对子接口的父设备实例 ID，不用摄像头序号或窗口名选择。
    static NativeDevice Select(List<NativeDevice> devices)
    {
        var matches=devices.FindAll(d=>d.IsP4x);
        if(matches.Count!=1)throw new IOException("Expected exactly one P4 camera.");
        var target=matches[0];
        var path=target.Path.Split('#');
        uint node,parent;
        var id=new StringBuilder(512);
        if(path.Length<4 || !String.Equals(path[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase)
           || CM_Locate_DevNodeW(out node,@"USB\"+path[1]+@"\"+path[2],0)!=0 || CM_Get_Parent(out parent,node,0)!=0
           || CM_Get_Device_IDW(parent,id,(uint)id.Capacity,0)!=0 || !String.Equals(id.ToString(),Parent,StringComparison.OrdinalIgnoreCase))
            throw new IOException("USB parent does not match SC2336-ED6325.");
        events.Add(NativeJson.Object("parent",id.ToString(),"path",target.Path));
        return target;
    }
    static void CheckCancel() { if(cancelled)throw new OperationCanceledException(); }
    static void Record(string action,int value)
    {
        events.Add(NativeJson.Object("action",action,"value",value));
        Console.WriteLine("{0} = {1}",action,value);
    }
    static void Exercise(StandardControls sdk,ControlRange range,int original,PowerLineFrequency hz)
    {
        int other=(long)original+range.Step<=range.Maximum ? original+range.Step : original-range.Step;
        try {
            CheckCancel();
            brightnessAttempted=true;
            Record("brightness_set_get",sdk.SetManual(ControlId.Brightness,other).Value);
            foreach(var f in hz==PowerLineFrequency.Hz60
                            ? new[]{PowerLineFrequency.Hz50,PowerLineFrequency.Hz60}
                            : new[]{PowerLineFrequency.Hz60,PowerLineFrequency.Hz50}) {
                CheckCancel();
                frequencyAttempted=true;
                Record("frequency_set_get",(int)sdk.SetPowerLine(f));
            }
            verified=true;
        } finally {
            if(frequencyAttempted)try {
                sdk.SetPowerLine(hz);
                var got=sdk.GetPowerLine();
                Record("frequency_restored",(int)got);
                if(got!=hz)throw new IOException("Frequency restoration mismatch.");
            } catch(Exception ex) { restoreErrors.Add("Power line: "+ex.Message); }
            if(brightnessAttempted)try {
                sdk.SetManual(ControlId.Brightness,original);
                var got=sdk.Get(ControlId.Brightness);
                Record("brightness_restored",got.Value);
                if(got.Automatic || got.Value!=original)throw new IOException("Brightness restoration mismatch.");
            } catch(Exception ex) { restoreErrors.Add("Brightness: "+ex.Message); }
        }
    }
    static void Recover(string label,Action operation)
    {
        try { operation(); } catch(Exception ex) { restoreErrors.Add(label+" "+ex.Message); }
    }
    static void CameraSet(StandardControls sdk,ControlId id,int value)
    {
        CheckCancel();
        Record(id+"_set_get",sdk.SetManual(id,value).Value);
    }
    static void Confirm(StandardControls sdk,ControlId id,int expected)
    {
        var got=sdk.Get(id);
        Record(id+"_confirmed",got.Value);
        if(got.Automatic || got.Value!=expected)throw new IOException("Unexpected "+id+" "+got.Value);
    }
    // 只在两轴、变焦、旋转和低照度都可读且当前为 AE 时执行。避免改动原始曝光或增益。
    static void ExerciseCamera(StandardControls sdk,bool initialLight)
    {
        if(unavailable.Count>0 || !originalValues[ControlId.Exposure].Automatic)
            throw new IOException("Camera test requires PTZ, low-light and active automatic exposure.");
        var pan=sdk.GetRange(ControlId.Pan);
        var tilt=sdk.GetRange(ControlId.Tilt);
        var zoom=sdk.GetRange(ControlId.Zoom);
        var roll=sdk.GetRange(ControlId.Roll);
        // 只接受配套固件的完整范围。若 Windows 仍缓存旧范围，报告明确记录测试覆盖的档位。
        bool expanded=zoom.Minimum==0 && roll.Minimum==-180 && (roll.Step==90 || roll.Step==1);
        bool previous=zoom.Minimum==100 && roll.Minimum==0 && roll.Step==180;
        if(!(pan.Minimum==-10 && pan.Maximum==10 && pan.Step==1 ||
             pan.Minimum==-36000 && pan.Maximum==36000 && pan.Step==3600) ||
           tilt.Minimum!=pan.Minimum || tilt.Maximum!=pan.Maximum || tilt.Step!=pan.Step ||
           !(expanded || previous) || zoom.Maximum!=200 || zoom.Step!=25 || zoom.DefaultValue!=100 ||
           roll.Maximum!=180 || roll.DefaultValue!=0)
            throw new IOException("Unexpected PTZ driver ranges. No writes attempted.");
        Record("zoom_steps",(zoom.Maximum-zoom.Minimum)/zoom.Step+1);
        Record("roll_steps",(roll.Maximum-roll.Minimum)/roll.Step+1);
        try {
            CheckCancel();
            ptzAttempted=true;
            CameraSet(sdk,ControlId.Roll,0);
            for(int z=zoom.Minimum;z<=zoom.Maximum;z+=zoom.Step) {
                CameraSet(sdk,ControlId.Zoom,z);
                if(z>100)continue;
                Confirm(sdk,ControlId.Pan,0);
                Confirm(sdk,ControlId.Tilt,0);
                CameraSet(sdk,ControlId.Pan,pan.Maximum);
                Confirm(sdk,ControlId.Zoom,125);
                CameraSet(sdk,ControlId.Tilt,tilt.Minimum);
                Confirm(sdk,ControlId.Pan,pan.Maximum);
            }
            CameraSet(sdk,ControlId.Zoom,100);
            Confirm(sdk,ControlId.Pan,0);
            Confirm(sdk,ControlId.Tilt,0);
            for(int angle=roll.Minimum;angle<=roll.Maximum;angle+=roll.Step)
                CameraSet(sdk,ControlId.Roll,angle);
            Confirm(sdk,ControlId.Zoom,100);
            CameraSet(sdk,ControlId.Roll,0);
            CheckCancel();
            lightAttempted=true;
            Record("low_light_set_get",sdk.SetLowLight(!initialLight)?1:0);
            if(!sdk.Get(ControlId.Exposure).Automatic)throw new IOException("Lost automatic exposure.");
            verified=true;
        } finally {
            if(lightAttempted)Recover("LowLight",delegate {
                Record("low_light_restored",sdk.SetLowLight(initialLight)?1:0);
                if(sdk.GetLowLight()!=initialLight || !sdk.Get(ControlId.Exposure).Automatic)
                    throw new IOException("Low-light or exposure mode mismatch.");
            });
            if(ptzAttempted) {
                // 先留出可平移区域，再恢复两轴、原倍率和翻转。单项错误不能跳过其他恢复。
                Recover("Zoom buffer",delegate { sdk.SetManual(ControlId.Zoom,200); });
                var ids=new[]{ControlId.Pan,ControlId.Tilt,ControlId.Zoom,ControlId.Roll};
                foreach(var id in ids)Recover(id.ToString(),delegate { sdk.SetManual(id,originalValues[id].Value); });
                foreach(var id in ids)Recover(id.ToString(),delegate { Confirm(sdk,id,originalValues[id].Value); });
            }
        }
    }
    static void Run(string output,string mode)
    {
        var devices=NativeDevice.Enumerate();
        object filter=null;
        try {
            var target=Select(devices);
            Guid iid=typeof(IBaseFilter).GUID;
            target.Moniker.BindToObject(null,null,ref iid,out filter);
            using(var sdk=StandardControls.Attach(filter)) {
                var range=sdk.GetRange(ControlId.Brightness);
                int original=0,count=0;
                foreach(ControlId id in Enum.GetValues(typeof(ControlId))) {
                    CheckCancel();
                    ControlRange limits;
                    if(!sdk.TryGetRange(id,out limits) && (int)id>=(int)ControlId.Pan) {
                        unavailable.Add(id.ToString());
                        Console.WriteLine("SKIP {0} unavailable",id);
                        continue;
                    }
                    if(limits==null)throw new IOException("Missing "+id);
                    var current=sdk.Get(id);
                    originalValues[id]=current;
                    if(id==ControlId.Brightness)original=current.Value;
                    if(limits.SupportsAuto!=(id==ControlId.WhiteBalance || id==ControlId.Exposure))
                        throw new IOException("Unexpected auto capability "+id);
                    events.Add(NativeJson.Object("control",id.ToString(),"min",limits.Minimum,"max",limits.Maximum,
                        "step",limits.Step,"default",limits.DefaultValue,"auto_capable",limits.SupportsAuto,
                        "value",current.Value,"automatic",current.Automatic));
                    Console.WriteLine("{0} = {1}, auto={2}",id,current.Value,current.Automatic);
                    ++count;
                }
                if(count+unavailable.Count!=14)throw new IOException("Incomplete controls.");
                var hz=sdk.GetPowerLine();
                Record("frequency_initial",(int)hz);
                bool low=false;
                try { low=sdk.GetLowLight();Record("low_light_initial",low?1:0); }
                catch(NotSupportedException) { unavailable.Add("LowLight");Console.WriteLine("SKIP LowLight unavailable"); }
                if(mode=="--read") {verified=true;return;}
                NativeJson.WriteNew(Path.Combine(output,"before.json"),events);
                if(mode=="--camera")ExerciseCamera(sdk,low);
                else Exercise(sdk,range,original,hz);
            }
        } finally { NativeCom.Release(filter); foreach(var d in devices)d.Dispose(); }
    }
    [STAThread] static int Main(string[] args)
    {
        Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){cancelled=true;e.Cancel=true;};
        if((args.Length!=2 && args.Length!=3) || args[0]!="--output" ||
           (args.Length==3 && args[2]!="--read" && args[2]!="--exercise" && args[2]!="--camera")) {
            Console.Error.WriteLine("StandardControlsTest --output NEW_DIRECTORY [--read|--exercise|--camera]");
            return 2;
        }
        try {
            var output=Path.GetFullPath(args[1]);
            if(Directory.Exists(output) || File.Exists(output))throw new IOException("Use a new output directory.");
            Directory.CreateDirectory(output);
            string mode=args.Length==3?args[2]:"--read";
            string error=null;
            try { Run(output,mode); CheckCancel(); } catch(Exception ex) { error=ex.ToString(); }
            int code=restoreErrors.Count!=0 ? 2 : error!=null || !verified ? 1 : 0;
            NativeJson.WriteNew(Path.Combine(output,"report.json"),NativeJson.Object("mode",mode,
                "exit_code",code,"verified",code==0,"set_attempted",AnyWrite,"unavailable",unavailable,
                "restore_verified",AnyWrite&&restoreErrors.Count==0,
                "error",error,"restore_errors",restoreErrors,"events",events));
            if(error!=null)Console.Error.WriteLine(error);
            foreach(string issue in restoreErrors)Console.Error.WriteLine(issue);
            Console.WriteLine("exit={0}, restored={1}",code,AnyWrite && restoreErrors.Count==0);
            return code;
        } catch(Exception ex) { Console.Error.WriteLine(ex); return 2; }
    }
}
