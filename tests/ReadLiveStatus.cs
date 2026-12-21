// 诊断 ED6325 本次 USB 会话的状态端点成功完成数。只发 GET，不建流、不修改配置。
// 从独立筛选器只读 SDK 自动值、开关和通知计数，不依赖原版属性页。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using SC2336.Uvc;

static class ReadLiveStatus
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


    // 独立 STA，不启动视频流，不发送任何属性写入。
    [STAThread] static int Main()
    {
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        var devices=NativeDevice.Enumerate();
        object filter=null;
        try {
            var device=Select(devices);
            Guid iid=typeof(IBaseFilter).GUID;
            device.Moniker.BindToObject(null,null,ref iid,out filter);
            using(var xu=Sc2336Xu.Attach(filter))
            using(var sdk=StandardControls.Attach(filter)) {
                var data=new Dictionary<string,object>();
                var before=xu.GetNotificationCounts();
                var temp=xu.GetTemperature();
                var rgb=xu.GetRgb();
                data["time"]=DateTime.UtcNow.ToString("o");
                data["parent"]=Parent;
                data["profile"]=(int)xu.GetPersistence();
                data["temp"]=temp.Celsius;
                data["rgb"]=new[]{rgb.Red,rgb.Green,rgb.Blue};
                data["frequency"]=sdk.GetPowerLine().ToString();
                data["low_light"]=sdk.GetLowLight();
                data["color"]=sdk.GetColorEnabled();
                foreach(ControlId id in Enum.GetValues(typeof(ControlId))) {
                    var value=sdk.Get(id);
                    data[id.ToString()]=NativeJson.Object("value",value.Value,"auto",value.Automatic);
                }
                var rows=new List<object>();
                Exception error=null;
                using(var monitor=LiveControls.Start(sdk,s=>rows.Add(NativeJson.Object(
                        "utc",s.SampledUtc.ToString("o"),"wb",s.WhiteBalance.Value,"wb_auto",s.WhiteBalance.Automatic,
                        "exposure",s.Exposure.Value,"ae",s.Exposure.Automatic,"gain",s.Gain.Value)),ex=>{error=ex;})){
                    var clock=System.Diagnostics.Stopwatch.StartNew();
                    while(error==null && rows.Count<12 && clock.ElapsedMilliseconds<6000){
                        System.Windows.Forms.Application.DoEvents();
                        Thread.Sleep(4);
                    }
                }
                if(error!=null)throw error;
                if(rows.Count<12)throw new IOException("SDK timer timeout");
                var after=xu.GetNotificationCounts();
                data["readings"]=rows;
                data["wb_counts"]=new[]{before.WhiteBalance,after.WhiteBalance};
                data["ae_counts"]=new[]{before.Exposure,after.Exposure};
                Console.WriteLine(NativeJson.Encode(data));
            }
            return 0;
        } catch(Exception ex) { Console.Error.WriteLine(ex);return 1; }
        finally { try{NativeCom.Release(filter);}finally{foreach(var dev in devices)dev.Dispose();} }
    }
}
