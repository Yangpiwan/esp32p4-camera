// 默认离线程序只构造内存筛选器；实机程序必须显式 --output 全新目录 并指定 --hardware、--pages 或 --color 才枚举指定相机。
// 实机使用同一 STA 源和真实消息循环，测实时更新、饱和度开关和手动低照度。全程未打开任何第三方窗口。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using SC2336.Uvc;
using S=SC2336.Uvc.StandardControls;
#if LIVE_SIM
using D=SC2336.Uvc.StandardControls.FrequencyData;
#else
static class FramePump
{
    public static void Capture(IntPtr p,int n) {} // 接收计数来自 NativeCapture，这里不保留借用图像。
}
#endif

static class LiveControlsTest
{
    const ControlId Wb=ControlId.WhiteBalance,Ae=ControlId.Exposure,Gain=ControlId.Gain,Sat=ControlId.Saturation;
    static readonly Stopwatch clock=Stopwatch.StartNew();
    static readonly List<LiveReadings> samples=new List<LiveReadings>();
    static readonly int uiThread=Thread.CurrentThread.ManagedThreadId;
    static volatile bool cancelled=false;
    // 仅对同一次 USB 配置、相隔不足一整圈的样本有意义。两个字段独立按 16 位回绕。
    static int Delta(ushort after,ushort before) { return (after-before)&0xffff; }
    static Exception fault;
    static void Check(bool ok,string reason) { if(!ok)throw new IOException(reason); }
    static void Wait(int ms)
    {
        long stop=clock.ElapsedMilliseconds+ms;
        do {
            if(cancelled)throw new OperationCanceledException();
            Application.DoEvents();
            if(fault!=null)throw new IOException("Live callback failed",fault);
            Thread.Sleep(5);
        } while(clock.ElapsedMilliseconds<stop);
    }
    static void Receive(LiveReadings v)
    {
        Check(uiThread==Thread.CurrentThread.ManagedThreadId && v.SampledUtc.Kind==DateTimeKind.Utc,"Wrong thread or timestamp");
        samples.Add(v);
#if !LIVE_SIM
        Record("sample",Obj("utc",v.SampledUtc.ToString("o"),"wb",Reading(v.WhiteBalance),
               "exposure",Reading(v.Exposure),"gain",Reading(v.Gain),"thread",Thread.CurrentThread.ManagedThreadId));
#endif
    }
    static void Fail(Exception e) { fault=e; }
    // 等待新回调，不把调整前保存的旧值当成新结果。
    static LiveReadings Next(int count)
    {
        int until=samples.Count+count;
        long end=clock.ElapsedMilliseconds+4500;
        while(samples.Count<until && clock.ElapsedMilliseconds<end)Wait(15);
        Check(samples.Count>=until,"No new UI timer samples");
        return samples[samples.Count-1];
    }
    static void CheckColor(S sdk)
    {
        sdk.SetManual(Sat,137);
        Check(sdk.GetColorEnabled(),"Color initially off");
        Check(!sdk.SetColorEnabled(false) && !sdk.GetColorEnabled() && sdk.Get(Sat).Value==0,"Disable color failed");
        Check(!sdk.SetColorEnabled(false),"Repeated disable");
        Check(sdk.SetColorEnabled(true) && sdk.GetColorEnabled() && sdk.Get(Sat).Value==137,"Memory loss after enabling color");
        Check(sdk.SetColorEnabled(true) && sdk.Get(Sat).Value==137,"Repeated enable");
    }
    static void CheckManualLight(S sdk)
    {
        int before=sdk.Get(Gain).Value;
        foreach(bool on in new[]{true,false}) {
            Check(sdk.SetLowLight(on)==on && sdk.GetLowLight()==on,"Low light readback mismatch");
            var now=Next(2);
            Check(!now.Exposure.Automatic && now.Exposure.Value==-10 && now.Gain.Value==before,"Manual lock changed");
#if !LIVE_SIM
            Record("manual_low_light",Obj("ks",sdk.GetLowLight(),"exposure",now.Exposure.Value,"gain",now.Gain.Value));
#endif
        }
    }
#if LIVE_SIM
    // 只实现本测试用的接口，模拟自动算法读数、旧版拒绝和断流，不枚举任何 USB 或 DirectShow 设备。
    sealed class Fake : S.IAMVideoProcAmp,S.IAMCameraControl,S.IKsPropertySet
    {
        public int exposure=-10,wb=8300,gain=33,sat=0,wbMode=2,aeMode=2,low,gets,sets;
        public bool disconnect,old;
        public int GetRange(int id,out int min,out int max,out int step,out int def,out int caps)
        {
            min=id==7?2600:0;max=id==7?10000:255;step=id==7?100:1;def=id==7?5700:128;caps=id==7?3:2;
            return id==7 || id==3 || id==9 ? 0:-1;
        }
        public int Get(int id,out int value,out int flags)
        {
            ++gets;
            value=id==7?wb:id==3?sat:gain;flags=id==7?wbMode:2;
            return disconnect?unchecked((int)0x8007001F):0;
        }
        public int Set(int id,int value,int flags)
        {
            ++sets;
            if(id==7) { wbMode=flags;wb=flags==1?5600:value; }
            else if(id==3)sat=value;
            else return -1;
            return 0;
        }
        int S.IAMCameraControl.GetRange(int id,out int min,out int max,out int step,out int def,out int caps)
        {
            min=-11;max=-5;step=1;def=-6;caps=3;return id==4?0:-1;
        }
        int S.IAMCameraControl.Get(int id,out int value,out int flags)
        {
            ++gets;value=exposure;flags=aeMode;return id==4?0:-1;
        }
        int S.IAMCameraControl.Set(int id,int value,int flags)
        {
            ++sets;
            if(id!=4)return -1;
            if(aeMode!=flags)low=0;
            aeMode=flags;
            exposure=flags==1?-6:value;
            return 0;
        }
        public int QuerySupported(ref Guid set,uint id,out uint support) { support=3;return id==19?0:-1; }
        public int Get(ref Guid set,uint id,ref D input,uint n,ref D data,uint size,out uint copied)
        {
            copied=40;data.value=low;data.flags=0;
            return input.id==19 && input.operation==1 && n==40 && size==40 ? 0:-1;
        }
        public int Set(ref Guid set,uint id,ref D input,uint n,ref D data,uint size)
        {
            ++sets;
            if(input.id!=19 || input.operation!=2 || id!=19 || n!=40 || size!=40 || input.flags!=2)return -1;
            if(old && aeMode==2)return unchecked((int)0x8007001F);
            low=data.value;
            if(aeMode==1)exposure=low==1?-4:-5;
            return 0;
        }
    }
    static void Throws<T>(Action action) where T:Exception
    {
        try { action(); } catch(T) { return; }
        throw new Exception("Expected "+typeof(T).Name);
    }
    static void Simulate()
    {
        Check(Delta(0,65535)==1 && Delta(2,65534)==4 && Delta(7,7)==0 && Delta(123,100)==23,"XU7 rollover");
        var f=new Fake();
        using(var s=S.Attach(f)) {
            Throws<ArgumentOutOfRangeException>(()=>LiveControls.Start(s,Receive,Fail,0));
            Throws<ArgumentNullException>(()=>LiveControls.Start(s,null,Fail));
            Throws<ArgumentNullException>(()=>LiveControls.Start(s,Receive,null));
            int depth=0;
            using(var watch=LiveControls.Start(s,delegate(LiveReadings now) {
                Check(++depth==1,"Nested timer");
                Receive(now);
                if(samples.Count==1)Wait(100);
                --depth;
            },Fail,40)) {
                var a=Next(2);
                Check(a.WhiteBalance.Value==8300 && !a.WhiteBalance.Automatic && a.Exposure.Value==-10 &&
                      !a.Exposure.Automatic && a.Gain.Value==33 && f.sets==0,"Read-only baseline");
                Check(s.SetColorEnabled(true) && f.sat==128,"Initial zero fallback");
                CheckColor(s);
                f.sat=181;
                Check(!s.SetColorEnabled(false) && s.SetColorEnabled(true) && f.sat==181,"External saturation update");
                CheckManualLight(s);
                f.old=true;
                int before=f.sets;
                Throws<IOException>(()=>s.SetLowLight(true));
                Check(f.sets==before+1 && f.aeMode==2 && f.low==0,"Legacy error retried or altered AE");
                f.old=false;
                s.SetAutomatic(Wb,true);
                PageControls.AfterStreamStarted(s);
                var b=Next(2);
                Check(b.WhiteBalance.Value==5600 && b.WhiteBalance.Automatic && b.Exposure.Value==-6 && b.Exposure.Automatic,
                    "Automatic mode");
                f.wb=6500;f.exposure=-7;f.gain=45;
                var c=Next(2);
                Check(c.WhiteBalance.Value==6500 && c.Exposure.Value==-7 && c.Gain.Value==45,"Values failed to update");
                s.SetLowLight(true);
                Check(Next(1).Exposure.Value==-4,"Slow AE");
                Exception wrong=null;
                var thread=new Thread(new ThreadStart(delegate {
                    try { watch.Dispose(); } catch(Exception e) { wrong=e; }
                }));
                thread.Start();thread.Join();
                Check(wrong is InvalidOperationException && watch.IsRunning,"Thread guard");
            }
            int old=samples.Count,reads=f.gets;
            Wait(110);
            Check(samples.Count==old && reads==f.gets,"Read after disposal");
            int failures=0;
            f.disconnect=true;
            using(var watch=LiveControls.Start(s,Receive,delegate(Exception ex) { if(ex is IOException)++failures; },40)) {
                Wait(260);
                Check(!watch.IsRunning && failures==1 && samples.Count==old,"Disconnect handling");
            }
            f.disconnect=false;
            LiveControls self=null;
            self=LiveControls.Start(s,delegate(LiveReadings x) { Receive(x);self.Dispose(); },Fail,40);
            Next(1);Wait(110);
            Check(!self.IsRunning && samples.Count==old+1,"Callback cancellation");
            using(var watch=LiveControls.Start(s,Receive,Fail,40)) {
                s.Dispose();
                Wait(110);
                Check(!watch.IsRunning && samples.Count==old+1,"Owner disposal");
                Throws<ObjectDisposedException>(()=>LiveControls.Start(s,Receive,Fail));
            }
        }
        Console.WriteLine("PASS simulated x{0}: STA callbacks, manual/auto WB/AE/gain, low light, saturation memory, driver failure, reentry and disposal.",IntPtr.Size*8);
    }
    [STAThread] static int Main()
    {
        try { Simulate();return 0; } catch(Exception ex) { Console.Error.WriteLine(ex);return 1; }
    }
#else
    const string Parent=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)] static extern uint CM_Locate_DevNodeW(out uint node,string id,uint flags);
    [DllImport("cfgmgr32.dll",ExactSpelling=true)] static extern uint CM_Get_Parent(out uint parent,uint node,uint flags);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)] static extern uint CM_Get_Device_IDW(uint node,StringBuilder id,uint size,uint flags);
    static readonly List<object> events=new List<object>();
    static readonly List<string> cleanup=new List<string>();
    static readonly Dictionary<ControlId,ControlReading> initial=new Dictionary<ControlId,ControlReading>();
    static string output;
    static bool low,attempted,verified,restored,pages,color;
    static object Obj(params object[] pairs) { return NativeJson.Object(pairs); }
    static object Reading(ControlReading x) { return Obj("value",x.Value,"auto",x.Automatic); }
    static void Record(string action,object data)
    {
        events.Add(Obj("ms",clock.ElapsedMilliseconds,"action",action,"data",data));
        Console.WriteLine("{0} {1}",action,NativeJson.Encode(data));
    }
    static NativeDevice Select(List<NativeDevice> devices)
    {
        var matches=devices.FindAll(d=>d.IsP4x);
        Check(matches.Count==1,"Expected exactly one P4 camera");
        var d0=matches[0];
        uint node,parent;
        var id=new StringBuilder(512);
        string[] path=d0.Path.Split('#');
        Check(d0.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)>=0 && path.Length>=4 &&
            String.Equals(path[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase) &&
            CM_Locate_DevNodeW(out node,@"USB\"+path[1]+@"\"+path[2],0)==0 && CM_Get_Parent(out parent,node,0)==0 &&
            CM_Get_Device_IDW(parent,id,(uint)id.Capacity,0)==0 && String.Equals(id.ToString(),Parent,StringComparison.OrdinalIgnoreCase),
            "Not the specified ED6325");
        Record("device",Obj("name",d0.Name,"parent",id.ToString(),"path",d0.Path));
        return d0;
    }
    static void Recover(string label,Action action)
    {
        try { action(); }catch(Exception e) { cleanup.Add(label+" "+e.Message); }
    }
    static void Restore(S sdk)
    {
        foreach(var id in new[]{Sat,Wb,Ae,Gain}) {
            if(id==Gain && initial[Ae].Automatic)continue;
            Recover("restore "+id,delegate {
                if(initial[id].Automatic)sdk.SetAutomatic(id,true);
                else sdk.SetManual(id,initial[id].Value);
            });
        }
        Recover("restore low",delegate { sdk.SetLowLight(low); });
        Thread.Sleep(1900);
        foreach(var id in initial.Keys)Recover("read "+id,delegate {
            var value=sdk.Get(id);
            var start=initial[id];
            Record("final",Obj("id",id.ToString(),"state",Reading(value)));
            Check(start.Automatic==value.Automatic && (start.Automatic || (id==Gain && initial[Ae].Automatic)
                  || value.Value==start.Value),"Final state mismatch.");
        });
        Recover("verify low",delegate { bool current=sdk.GetLowLight();Record("final_low",current);Check(current==low,"Low light mismatch"); });
        restored=cleanup.Count==0;
    }
    static NotificationCounts ReadCounts(Sc2336Xu xu,string phase,NotificationCounts before)
    {
        var counts=xu.GetNotificationCounts();
        var item=NativeJson.Object("phase",phase,"node",xu.NodeId,"wb",counts.WhiteBalance,"exposure",counts.Exposure);
        if(before!=null) {
            item.Add("wb_delta",Delta(counts.WhiteBalance,before.WhiteBalance));
            item.Add("exposure_delta",Delta(counts.Exposure,before.Exposure));
        }
        Record("xu7",item);
        return counts;
    }
    // 分页测试必须独占设备。其余参数不在默认位置时拒绝写入，以免覆盖自定义图像和取景设置。
    static void CheckPageSetup(S sdk,Dictionary<string,object> state)
    {
        foreach(ControlId id in Enum.GetValues(typeof(ControlId))) {
            if(initial.ContainsKey(id))continue;
            var value=sdk.Get(id);
            Check(value.Value==sdk.GetRange(id).DefaultValue && !value.Automatic,"Non-default control "+id);
            state.Add(id.ToString(),Reading(value));
            initial.Add(id,value);
        }
        Check(initial[Ae].Automatic,"AE not automatic on stream start");
    }
    static void CheckPage(S sdk,string action,bool automatic,int expectedSharp,int expectedRoll)
    {
        var wb=PageControls.ReadSlider(sdk,Wb);
        var ae=PageControls.ReadSlider(sdk,Ae);
        var gain=PageControls.ReadSlider(sdk,Gain);
        var sharp=PageControls.ReadSlider(sdk,ControlId.Sharpness);
        var roll=PageControls.ReadSlider(sdk,ControlId.Roll);
        Record(action,Obj("wb",wb.Value,"awb",wb.Automatic,"exposure",ae.Value,"ae",ae.Automatic,
               "gain",gain.Value,"agc",gain.Automatic,"sharpness",sharp.Value,"roll",roll.Value,
               "positions",new[]{wb.Position,ae.Position,gain.Position,sharp.Position,roll.Position}));
        Check(wb.Automatic==automatic && ae.Automatic==automatic && gain.Automatic==automatic,"Auto mode changed");
        if(automatic)Check(wb.Position==50 && ae.Position==50 && gain.Position==50,"Auto slider position");
        Check(sharp.Value==expectedSharp && roll.Value==expectedRoll,"Unexpected change across pages");
    }
    // 使用有辨识度的手动值，检查复位影响范围与手动增益 0。最终由 Restore 一并回读。
    static void ExercisePages(S sdk)
    {
        const ControlId sharp=ControlId.Sharpness,roll=ControlId.Roll;
        try {
            sdk.SetManual(sharp,128);
            sdk.SetManual(roll,-81);
            PageControls.ResetProcAmp(sdk);
            CheckPage(sdk,"auto_proc",true,initial[sharp].Value,-81);
            sdk.SetManual(sharp,128);
            PageControls.ResetCamera(sdk);
            CheckPage(sdk,"auto_camera",true,128,initial[roll].Value);
            sdk.SetManual(Gain,0);
            Check(!sdk.Get(Ae).Automatic && sdk.Get(Gain).Value==0,"Explicit zero gain");
            sdk.SetManual(Ae,-10);
            sdk.SetManual(Wb,8300);
            sdk.SetManual(Gain,19);
            PageControls.ResetCamera(sdk);
            CheckPage(sdk,"manual_camera",false,128,initial[roll].Value);
            Check(sdk.Get(Wb).Value==8300 && sdk.Get(Gain).Value==19 &&
                sdk.Get(Ae).Value==sdk.GetRange(Ae).DefaultValue,"Camera reset affected image page");
            PageControls.ResetProcAmp(sdk);
            CheckPage(sdk,"manual_proc",false,initial[sharp].Value,initial[roll].Value);
            Check(sdk.Get(Wb).Value==sdk.GetRange(Wb).DefaultValue && sdk.Get(Gain).Value==0 &&
                sdk.Get(Ae).Value==sdk.GetRange(Ae).DefaultValue,"Image reset affected camera page");
        } finally {
            foreach(var id in new[]{sharp,roll})Recover("restore "+id,delegate {
                if(sdk.Get(id).Value!=initial[id].Value)sdk.SetManual(id,initial[id].Value);
            });
        }
    }
    static void Test(S sdk,Sc2336Xu xu)
    {
        var state=NativeJson.Object();
        foreach(var id in new[]{Sat,Wb,Ae,Gain}) {
            var v=sdk.Get(id);
            initial.Add(id,v);state.Add(id.ToString(),Reading(v));
        }
        if(pages)CheckPageSetup(sdk,state);
        state.Add("low_light",low=sdk.GetLowLight());
        NativeJson.WriteNew(Path.Combine(output,"initial.json"),state);
        Record("initial",state);
        Check(sdk.GetRange(Sat).Allows(137) && sdk.GetRange(Sat).Allows(0) && sdk.GetRange(Wb).Allows(8300) &&
            sdk.GetRange(Ae).Allows(-10) && sdk.GetRange(Wb).SupportsAuto && sdk.GetRange(Ae).SupportsAuto,"Unexpected device limits");
        int count;
        try {
            using(var watch=LiveControls.Start(sdk,Receive,Fail,200)) {
                Next(2);
                attempted=true;
                if(low)sdk.SetLowLight(false);
                sdk.SetManual(Wb,8300);
                sdk.SetManual(Ae,-10);
                var manual=Next(3);
                Check(!manual.WhiteBalance.Automatic && manual.WhiteBalance.Value==8300 &&
                    !manual.Exposure.Automatic && manual.Exposure.Value==-10,"Manual timer mismatch");
                CheckManualLight(sdk);
                CheckColor(sdk);
                Record("saturation_memory",Obj("sequence",new[]{137,0,137},"verified",true));
                NotificationCounts before=null;
                try { before=ReadCounts(xu,"before_auto",null); }
                catch(NotSupportedException ex) { Record("xu7_unsupported",ex.Message); }
                sdk.SetAutomatic(Wb,true);
                PageControls.AfterStreamStarted(sdk);
                var auto=Next(11);
                if(before!=null)ReadCounts(xu,"after_auto",before);
                Check(auto.WhiteBalance.Automatic && auto.Exposure.Automatic,"Auto mode absent");
                bool wb=auto.WhiteBalance.Value!=8300,ae=auto.Exposure.Value!=-10;
                Record("live_values",Obj("white_changed",wb,"exposure_changed",ae,"gain",auto.Gain.Value));
                Check(wb && ae,"Auto readings need contrast with 8300 K and -10 for proof.");
                count=samples.Count;
            }
            Wait(500);
            Check(count==samples.Count,"Update after disposal");
            Record("stopped",Obj("sample_count",count));
            if(pages)ExercisePages(sdk);
            verified=true;
        } finally { if(attempted)Restore(sdk); }
    }
    // 保持同一视频图，只重建 SDK，排除原实例缓存。黑白起始时一并恢复相机记忆。
    static void ColorReconnect(object source)
    {
        using(var xu=Sc2336Xu.Attach(source)) {
            int original,remembered=xu.GetLastSaturation();
            using(var sdk=S.Attach(source))original=sdk.Get(Sat).Value;
            Record("initial_color",Obj("saturation",original,"memory",remembered));
            Check(original==0 || original==remembered,"Starting saturation mismatch");
            try {
                using(var sdk=S.Attach(source)){
                    attempted=true;
                    sdk.SetManual(Sat,137);
                    Check(!sdk.SetColorEnabled(false) && sdk.Get(Sat).Value==0,"Cannot disable color");
                }
                using(var sdk=S.Attach(source)){
                    int memory=xu.GetLastSaturation();
                    int before=sdk.Get(Sat).Value;
                    bool on=sdk.SetColorEnabled(true);
                    int after=sdk.Get(Sat).Value;
                    Record("new_sdk",Obj("memory",memory,"before",before,"after",after,"enabled",on));
                    Check(memory==137 && before==0 && on && after==137,"New SDK did not restore 137");
                }
                verified=true;
            } finally {
                if(attempted)Recover("restore saturation",delegate {
                    using(var sdk=S.Attach(source)){
                        sdk.SetManual(Sat,remembered);
                        if(original==0)sdk.SetColorEnabled(false);
                        Wait(1600);
                        int now=sdk.Get(Sat).Value,stored=xu.GetLastSaturation();
                        Record("final_color",Obj("saturation",now,"memory",stored));
                        Check(now==original && remembered==stored,"Restore color mismatch");
                        restored=true;
                    }
                });
            }
        }
    }
    static void Run()
    {
        foreach(var p in Process.GetProcesses())using(p)
            Check(!p.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase),"AMCAP running");
        var devices=NativeDevice.Enumerate();
        try {
            var device=Select(devices);
            var graph=new NativeCapture {FrameSampler=null};
            try {
                graph.Start(device,30,IntPtr.Zero,new Size(1920,1080));
                Wait(900);
                long before=graph.ReadReceiveCounters().Frames;
                if(color)ColorReconnect(graph.ControlSource);
                else using(var sdk=S.Attach(graph.ControlSource))
                using(var xu=Sc2336Xu.Attach(graph.ControlSource))Test(sdk,xu);
                var stats=graph.ReadReceiveCounters();
                Record("stream",Obj("frames",stats.Frames-before,"rejected",stats.Rejected,"last_age_s",stats.LastFrameAgeSeconds));
                Check(stats.Frames>before && stats.Rejected==0 && stats.LastFrameAgeSeconds<0.5 &&
                    String.IsNullOrEmpty(graph.PollError()),"Video unavailable or rejected MJPEG");
            } finally {
                Recover("graph",graph.Dispose);
                if(!String.IsNullOrEmpty(graph.CleanupError))cleanup.Add(graph.CleanupError);
            }
        } finally { foreach(var d in devices)Recover("moniker",d.Dispose); }
    }
    [STAThread] static int Main(string[] args)
    {
        if(args.Length!=3 || args[0]!="--output" || (args[2]!="--hardware" && args[2]!="--pages" && args[2]!="--color")) {
            Console.Error.WriteLine("LiveControlsTest.exe --output NEW_DIRECTORY (--hardware | --pages | --color)");return 2;
        }
        try {
            Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){e.Cancel=true;cancelled=true;};
            pages=args[2]=="--pages";
            color=args[2]=="--color";
            output=Path.GetFullPath(args[1]);
            Check(!File.Exists(output) && !Directory.Exists(output),"Use a new directory");
            Directory.CreateDirectory(output);
            string error=null;
            try { Run(); }catch(Exception e) { error=e.ToString(); }
            int code=cleanup.Count>0 ? 2 : !verified || cancelled || error!=null ? 1 : 0;
            NativeJson.WriteNew(Path.Combine(output,"report.json"),Obj("source","ED6325 hardware via SDK UI timer",
                "exit_code",code,"error",error,"restore_errors",cleanup,"restoration_verified",restored,
                "pages",pages,"color_reconnect",color,"set_attempted",attempted,"sample_count",samples.Count,"events",events,
                "scope","Host readings, saturation and optional XU7 USB notification counts. Deltas assume one USB configuration. No proof of native page refresh, frame appearance or NVS."));
            if(error!=null)Console.Error.WriteLine(error);
            foreach(string msg in cleanup)Console.Error.WriteLine(msg);
            Console.WriteLine("exit={0} restored={1}",code,restored);
            return code;
        } catch(Exception e) { Console.Error.WriteLine(e);return 2; }
    }
#endif
}
