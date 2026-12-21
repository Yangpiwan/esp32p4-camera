// Windows Media Foundation 的第二条验收路径。只按 MI_00 符号链接创建媒体源。
// 不创建 DirectShow 图表，不启动视频流或其他软件，不使用 WinUSB。默认不写设备。
// --exercise 临时将亮度朝中间调整一档，初值为零时设为一档，退出前恢复并回读。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;
using SC2336.Uvc;

static class MediaFoundationUvcTest
{
    const string Parent=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    static Guid sourceType=new Guid("C60AC5FE-252A-478F-A0EF-BC8FA5F7CAD3");
    static Guid videoSource=new Guid("8AC3587A-4AE7-42D8-99E0-0A6013EEF90F");
    static Guid symbolicLink=new Guid("58F0AAD8-22BF-4F8A-BB3D-D2C4978C6E2F");
    static readonly Guid procSet=new Guid("C6E13360-30AC-11D0-A18C-00A0C9118956");
    static readonly Guid cameraSet=new Guid("C6E13370-30AC-11D0-A18C-00A0C9118956");
    static string output;
    static bool exercise,changed,restored,verified;
    static volatile bool cancelled;
    static readonly List<object> events=new List<object>();
    static readonly List<string> errors=new List<string>(),cleanup=new List<string>();
    static readonly JavaScriptSerializer json=new JavaScriptSerializer();

    [DllImport("mfplat.dll")] static extern int MFStartup(uint version,uint flags);
    [DllImport("mfplat.dll")] static extern int MFShutdown();
    [DllImport("mfplat.dll")] static extern int MFCreateAttributes(out IMFAttributes request,uint size);
    [DllImport("mf.dll")] static extern int MFEnumDeviceSources(IMFAttributes request,out IntPtr array,out uint count);
    [DllImport("mf.dll")] static extern int MFCreateDeviceSource(IMFAttributes request,out IMFMediaSource source);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Locate_DevNodeW(out uint node,string instance,uint flags);
    [DllImport("cfgmgr32.dll",ExactSpelling=true)] static extern uint CM_Get_Parent(out uint parent,uint node,uint flags);
    [DllImport("cfgmgr32.dll",CharSet=CharSet.Unicode,ExactSpelling=true)]
    static extern uint CM_Get_Device_IDW(uint node,StringBuilder id,uint size,uint flags);

    // SDK mfobjects.h 的 IMFAttributes 顺序，保留至 SetString。
    [ComImport,Guid("2CD2D921-C447-44A7-A13C-4ADABFC247E3"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMFAttributes
    {
        [PreserveSig] int GetItem(ref Guid key,IntPtr data);
        [PreserveSig] int GetItemType(ref Guid key,out int type);
        [PreserveSig] int CompareItem(ref Guid key,IntPtr data,out int result);
        [PreserveSig] int Compare(IntPtr other,int match,out int result);
        [PreserveSig] int GetUINT32(ref Guid key,out uint value);
        [PreserveSig] int GetUINT64(ref Guid key,out ulong value);
        [PreserveSig] int GetDouble(ref Guid key,out double value);
        [PreserveSig] int GetGUID(ref Guid key,out Guid value);
        [PreserveSig] int GetStringLength(ref Guid key,out uint length);
        [PreserveSig] int GetString(ref Guid key,IntPtr text,uint length,out uint written);
        [PreserveSig] int GetAllocatedString(ref Guid key,out IntPtr text,out uint length);
        [PreserveSig] int GetBlobSize(ref Guid key,out uint length);
        [PreserveSig] int GetBlob(ref Guid key,IntPtr data,uint length,out uint written);
        [PreserveSig] int GetAllocatedBlob(ref Guid key,out IntPtr data,out uint length);
        [PreserveSig] int GetUnknown(ref Guid key,ref Guid iid,out IntPtr value);
        [PreserveSig] int SetItem(ref Guid key,IntPtr data);
        [PreserveSig] int DeleteItem(ref Guid key);
        [PreserveSig] int DeleteAllItems();
        [PreserveSig] int SetUINT32(ref Guid key,uint value);
        [PreserveSig] int SetUINT64(ref Guid key,ulong value);
        [PreserveSig] int SetDouble(ref Guid key,double value);
        [PreserveSig] int SetGUID(ref Guid key,ref Guid value);
        [PreserveSig] int SetString(ref Guid key,[MarshalAs(UnmanagedType.LPWStr)]string value);
    }

    // IMFMediaSource 继承了 IMFMediaEventGenerator 的四个方法。此处仅需要 Shutdown。
    [ComImport,Guid("279A808D-AEC7-40C8-9C6B-A6B492C78A66"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMFMediaSource
    {
        [PreserveSig] int GetEvent(uint flags,out IntPtr evt);
        [PreserveSig] int BeginGetEvent(IntPtr callback,IntPtr state);
        [PreserveSig] int EndGetEvent(IntPtr result,out IntPtr evt);
        [PreserveSig] int QueueEvent(int type,ref Guid extended,int status,IntPtr value);
        [PreserveSig] int GetCharacteristics(out uint flags);
        [PreserveSig] int CreatePresentationDescriptor(out IntPtr descriptor);
        [PreserveSig] int Start(IntPtr descriptor,ref Guid format,IntPtr start);
        [PreserveSig] int Stop();
        [PreserveSig] int Pause();
        [PreserveSig] int Shutdown();
    }

    [StructLayout(LayoutKind.Sequential,Size=40)]
    struct Property { public Guid set;public uint id,operation;public int value;public uint flags,caps; }
    [ComImport,Guid("28F54685-06FD-11D2-B27A-00A0C9223196"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsControl {
        [PreserveSig] int KsProperty(ref Property request,uint size,ref Property data,uint length,out uint returned);
    }
    [ComImport,Guid("31EFAC30-515C-11D0-A9AA-00AA0061BE93"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsPropertySet {
        [PreserveSig] int Set(ref Guid set,uint id,ref Property instance,uint size,ref Property data,uint length);
        [PreserveSig] int Get(ref Guid set,uint id,ref Property instance,uint size,ref Property data,uint length,out uint returned);
    }
    static IKsControl control;
    static IKsPropertySet propertySet;

    static void Check(int hr,string what)
    {
        if(hr!=0)throw new IOException(what+" HRESULT 0x"+hr.ToString("X8"));
    }
    static void Release(object obj) { if(obj!=null && Marshal.IsComObject(obj))Marshal.ReleaseComObject(obj); }
    static void Save(string name,object value)
    {
        using(var writer=new StreamWriter(new FileStream(Path.Combine(output,name),FileMode.CreateNew,FileAccess.Write),new UTF8Encoding(false)))
            writer.WriteLine(json.Serialize(value));
    }

    // 读取 MF 返回的激活对象属性，释放原始引用及 COM 分配的指针数组。只打开已核验的目标。
    static string Select(IMFAttributes query)
    {
        IntPtr array;uint count;
        Check(MFEnumDeviceSources(query,out array,out count),"MFEnumDeviceSources");
        var found=new List<string>();
        try{
            for(int i=0;i<count;i++){
                object item=Marshal.GetObjectForIUnknown(Marshal.ReadIntPtr(array,i*IntPtr.Size));
                IntPtr link=IntPtr.Zero;
                try{
                    uint length;
                    int hr=((IMFAttributes)item).GetAllocatedString(ref symbolicLink,out link,out length);
                    if(hr!=0 || link==IntPtr.Zero)continue;
                    var path=Marshal.PtrToStringUni(link,checked((int)length)).TrimEnd('\0');
                    if(path.IndexOf("usb#vid_303a&pid_8000",StringComparison.OrdinalIgnoreCase)>=0)found.Add(path);
                }finally{
                    if(link!=IntPtr.Zero)Marshal.FreeCoTaskMem(link);
                    Release(item);
                }
            }
        }finally{
            for(int i=0;i<count;i++)Marshal.Release(Marshal.ReadIntPtr(array,i*IntPtr.Size));
            if(array!=IntPtr.Zero)Marshal.FreeCoTaskMem(array);
        }
        if(found.Count!=1)throw new IOException("Expected one P4 MF video source, got "+found.Count);
        var parts=found[0].Split('#');
        if(parts.Length<4 || !String.Equals(parts[1],"vid_303a&pid_8000&mi_00",StringComparison.OrdinalIgnoreCase))
            throw new IOException("Expected ED6325 MI_00 UVC interface");
        string instance=@"USB\"+parts[1]+@"\"+parts[2];
        var id=new StringBuilder(512);uint node,parent;
        if(CM_Locate_DevNodeW(out node,instance,0)!=0 || CM_Get_Parent(out parent,node,0)!=0 ||
           CM_Get_Device_IDW(parent,id,(uint)id.Capacity,0)!=0 || !String.Equals(id.ToString(),Parent,StringComparison.OrdinalIgnoreCase))
            throw new IOException("Unexpected USB parent "+id);
        events.Add(new { action="identity",symbolic_link=found[0],usb_parent=id.ToString() });
        return found[0];
    }

    // 通过 IMFMediaSource 查询 KS 控件。两种 KS 接口只在第一次 GET 期间择一，写失败不切路重试。
    static Property Request(string label,Guid set,uint id,int? write)
    {
        var data=new Property {set=set,id=id,operation=write.HasValue?2u:1u,
            value=write??Int32.MinValue,flags=write.HasValue?2u:0u};
        var request=data;
        uint bytes=0;
        int hr;
        if(control!=null)hr=control.KsProperty(ref request,40,ref data,40,out bytes);
        else if(propertySet!=null)hr=write.HasValue?
            propertySet.Set(ref set,id,ref request,40,ref data,40):
            propertySet.Get(ref set,id,ref request,40,ref data,40,out bytes);
        else throw new NotSupportedException("Media Foundation source has no compatible KS control interface");
        events.Add(new { action=write.HasValue?"SET":"GET",name=label,id=id,api=control!=null?"IKsControl":"IKsPropertySet",
            hresult=hr.ToString("X8"),value=data.value,flags=data.flags,caps=data.caps,returned=bytes });
        Check(hr,label);
        if(!write.HasValue && (bytes<32 || data.value==Int32.MinValue))throw new IOException("Missing KS property response "+label);
        return data;
    }
    static Property Brightness(){return Request("brightness",procSet,0,null);}
    static void SetAndVerify(int target,uint expectedFlags)
    {
        Request("brightness",procSet,0,target);
        for(int i=0;i<5;i++){
            Thread.Sleep(120);
            var result=Brightness();
            if(result.value==target && result.flags==expectedFlags)return;
        }
        throw new IOException("Brightness readback mismatch, expected "+target+" flags "+expectedFlags);
    }

    static void CheckSource(IMFMediaSource source)
    {
        // 此处传入的是 MF 媒体源。若系统代理未透传拓扑接口，单列 XU 失败，不冒充温度有效。
        try{
            using(var xu=Sc2336Xu.Attach(source)){
                var temp=xu.GetTemperature();
                events.Add(new { action="xu_temperature",read=true,node=xu.NodeId,status=temp.Status.ToString(),valid=temp.IsValid,celsius=temp.Celsius });
            }
        }catch(Exception e){events.Add(new { action="xu_temperature",read=false,error=e.Message });}
        Property initial;
        control=source as IKsControl;
        try{ initial=Brightness(); }
        catch(Exception e){
            events.Add(new { action="ks_property_set_probe",reason=e.Message });
            control=null;
            propertySet=source as IKsPropertySet;
            initial=Brightness();
        }
        var labels=new[]{"brightness","contrast","hue","saturation","sharpness","gamma","color","white_balance","backlight","gain","exposure","unused","unused","frequency"};
        foreach(int id in new[]{1,2,3,4,5,7,8,9,10,13}){
            try{ Request(labels[id],id==10?cameraSet:procSet,id==10?4u:(uint)id,null); }
            catch(Exception e){events.Add(new { action="additional_control_unavailable",name=labels[id],error=e.Message });}
        }
        Save("before.json",events);
        if(!exercise){verified=true;return;}
        if(initial.value< -128 || initial.value>127 || (initial.flags!=0 && initial.flags!=2))
            throw new IOException("Unexpected SC2336 brightness value or mode, no write");
        if(cancelled)throw new OperationCanceledException();
        int next=initial.value+(initial.value>0?-1:1);
        try{
            changed=true;
            SetAndVerify(next,initial.flags);
            verified=true;
        }finally{
            try{
                SetAndVerify(initial.value,initial.flags);
                Thread.Sleep(1500);
                var end=Brightness();
                if(end.value!=initial.value || end.flags!=initial.flags)throw new IOException("Final brightness does not match");
                restored=true;
            }catch(Exception e){cleanup.Add("Brightness restore "+e.Message);}
        }
    }

    static void Run()
    {
        foreach(var p in Process.GetProcesses())using(p){
            if(p.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase))throw new IOException("AMCAP is running, no camera opened");
        }
        IMFAttributes request=null;
        IMFMediaSource source=null;
        Check(MFStartup(0x00020070,0),"MFStartup");
        try{
            Check(MFCreateAttributes(out request,2),"MFCreateAttributes");
            Check(request.SetGUID(ref sourceType,ref videoSource),"MF video device type");
            string link=Select(request);
            Check(request.SetString(ref symbolicLink,link),"MF symbolic link");
            Check(MFCreateDeviceSource(request,out source),"MFCreateDeviceSource");
            CheckSource(source);
        }finally{
            control=null;propertySet=null;
            if(source!=null)try{Check(source.Shutdown(),"IMFMediaSource.Shutdown");}catch(Exception e){cleanup.Add(e.Message);}
            try{Release(source);}catch(Exception e){cleanup.Add(e.Message);}
            try{Release(request);}catch(Exception e){cleanup.Add(e.Message);}
            try{Check(MFShutdown(),"MFShutdown");}catch(Exception e){cleanup.Add(e.Message);}
        }
    }

    [MTAThread] static int Main(string[] args)
    {
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        Console.CancelKeyPress+=delegate(object o,ConsoleCancelEventArgs e){cancelled=true;e.Cancel=true;};
        try{
            bool modeSet=false;
            for(int i=0;i<args.Length;i++){
                if(args[i]=="--output" && output==null && i+1<args.Length)output=Path.GetFullPath(args[++i]);
                else if(!modeSet && (args[i]=="--read" || args[i]=="--exercise")){modeSet=true;exercise=args[i]=="--exercise";}
                else throw new ArgumentException("Use --output NEW_DIRECTORY [--read | --exercise]");
            }
            if(output==null || File.Exists(output) || Directory.Exists(output))throw new IOException("Use --output NEW_DIRECTORY");
            Directory.CreateDirectory(output);
            try{Run();}catch(Exception e){errors.Add(e.ToString());}
            if(cancelled) errors.Add("Cancelled");
            int code=cleanup.Count>0 ? 2 : !verified || errors.Count>0 ? 1 : 0;
            var report=new { source="Windows Media Foundation / IMFMediaSource",exercise=exercise,exit_code=code,
                brightness_verified=verified,set_attempted=changed,restore_verified=restored,
                errors=errors,cleanup=cleanup,events=events,
                scope="Brightness control only is required. XU and further controls reported independently. No preview, NVS, or frame-rate validation." };
            Save("report.json",report);
            Console.WriteLine(json.Serialize(report));
            return code;
        }catch(Exception e){Console.Error.WriteLine(e);return 2;}
    }
}
