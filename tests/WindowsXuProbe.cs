// Windows UVC 扩展单元只读验收。仅绑定 ED6325 的 UVC 源筛选器，不建视频流，不使用 WinUSB。
// 固件实体号 4 与 Windows 拓扑节点编号不是同一标识。使用 XU GUID 和实际枚举的节点查询。
// 命令行 --output 全新目录。只有六个选择器均完整返回才算通信通过，测量值的有效性另外记录。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;

static class WindowsXuProbe
{
    const string Parent=@"USB\VID_303A&PID_8000\SC2336-ED6325";
    static readonly Guid extension=new Guid("29a47c80-e6f3-4eb1-9a82-15c598fe3541");
    static readonly Guid deviceSpecific=new Guid("941C7AC0-C559-11D0-8A2B-00A0C9255AC1");
    static readonly string[] names={"","chip_temperature","supply_voltage","rgb","defaults","persistence_flags","current"};
    static readonly int[] sizes={0,4,4,3,1,4,4};
    static readonly List<object> nodes=new List<object>(),attempts=new List<object>();
    static readonly Dictionary<string,object> report=NativeJson.Object("source","Windows DirectShow UVC XU GET",
        "xu_guid",extension.ToString(),"firmware_entity",4,"node_inventory",nodes,"attempts",attempts,
        "started_utc",DateTime.UtcNow.ToString("o"),"pass",false);
    static string output;

    // Windows SDK vidcap.h 的方法顺序。只使用节点枚举与创建接口。
    [ComImport,Guid("720D4AC0-7533-11D0-A5D6-28DB04C10000"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsTopologyInfo
    {
        [PreserveSig] int get_NumCategories(out uint n);
        [PreserveSig] int get_Category(uint i,out Guid id);
        [PreserveSig] int get_NumConnections(out uint n);
        [PreserveSig] int get_ConnectionInfo(uint i,IntPtr connection);
        [PreserveSig] int get_NodeName(uint i,IntPtr text,uint length,out uint actual);
        [PreserveSig] int get_NumNodes(out uint n);
        [PreserveSig] int get_NodeType(uint i,out Guid type);
        [PreserveSig] int CreateNodeInstance(uint node,ref Guid iid,[MarshalAs(UnmanagedType.IUnknown)]out object instance);
    }

    [StructLayout(LayoutKind.Sequential)]
    struct NodeProperty
    {
        public Guid set;
        public uint selector,flags,node,reserved;
    }

    [ComImport,Guid("28F54685-06FD-11D2-B27A-00A0C9223196"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IKsControl
    {
        [PreserveSig] int KsProperty(ref NodeProperty prop,uint size,
            [Out,MarshalAs(UnmanagedType.LPArray,SizeParamIndex=3)] byte[] data,uint length,out uint received);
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

    // 小端报文逐项检查。不将未接检测板、无电流通道或过期值转换为零测量。
    static bool Decode(int selector,byte[] data,Dictionary<string,object> row)
    {
        if(selector==3){
            row["rgb"]=new int[]{data[0],data[1],data[2]};
            return data.All(v=>v<=100);
        }
        if(selector==4){row["defaults_get"]=data[0];return data[0]==0;}
        if(selector==5){row["flags"]=BitConverter.ToUInt32(data,0);return true;}
        ushort status=BitConverter.ToUInt16(data,2);
        row["status"]=status;
        if(selector==1){
            int t=BitConverter.ToInt16(data,0);
            bool valid=status==1 && t>=0 && t<=1000;
            row["valid"]=valid;
            row["tenths_c"]=valid?(object)t:null;
            row["celsius"]=valid?(object)(t/10.0):null;
            return status!=1 || valid;
        }
        int raw=BitConverter.ToUInt16(data,0);
        bool current=selector==6;
        bool available=status==2 || (!current && (status==7||status==8));
        bool usable=available && (current?raw<=3000:raw>=3500 && raw<=5700);
        row["valid"]=usable;
        row[current?"mA":"mV"]=usable?(object)raw:null;
        return !available || usable;
    }

    // 只发 KSPROPERTY_TYPE_TOPOLOGY | KSPROPERTY_TYPE_GET。六项在同一节点、同一接口上独立读取。
    static bool Query(IKsControl control,uint node,string route)
    {
        bool complete=true;
        var readings=new List<object>();
        var batch=NativeJson.Object("node",node,"route",route,"readings",readings);
        attempts.Add(batch);
        for(int i=1;i<=6;i++){
            var request=new NodeProperty{set=extension,selector=(uint)i,flags=0x10000001,node=node};
            var bytes=new byte[sizes[i]];
            uint n;
            int hr=control.KsProperty(ref request,(uint)Marshal.SizeOf(typeof(NodeProperty)),bytes,(uint)bytes.Length,out n);
            var row=NativeJson.Object("selector",i,"name",names[i],"hr",hr.ToString("X8"),
                "requested",bytes.Length,"returned",n,"raw_hex",BitConverter.ToString(bytes));
            bool ok=hr==0 && n==bytes.Length && Decode(i,bytes,row);
            row["pass"]=ok;
            readings.Add(row);
            complete &= ok;
            Console.WriteLine("node={0} {1} {2}",node,route,NativeJson.Encode(row));
        }
        batch["pass"]=complete;
        if(complete){report["selected_node"]=node;report["route"]=route;report["readings"]=readings;}
        return complete;
    }

    // 先向筛选器查询，再按需要尝试节点提供的 IKsControl。节点代理不随进程长期保留。
    static bool Inspect(object filter)
    {
        var topology=filter as IKsTopologyInfo;
        var direct=filter as IKsControl;
        if(topology==null)throw new IOException("IKsTopologyInfo unavailable");
        uint count;
        NativeCom.Check(topology.get_NumNodes(out count),"get_NumNodes");
        if(count>256)throw new InvalidDataException("Invalid topology size");
        var candidates=new List<uint>();
        for(uint i=0;i<count;i++){
            Guid type;
            int hr=topology.get_NodeType(i,out type);
            bool match=hr==0 && (type==deviceSpecific || type==extension);
            nodes.Add(NativeJson.Object("id",i,"type",type.ToString(),"hr",hr.ToString("X8"),"candidate",match));
            Console.WriteLine("node={0} type={1} hr={2:X8}",i,type,hr);
            if(match)candidates.Add(i);
        }
        if(candidates.Count==0)throw new IOException("No UVC extension node enumerated");
        foreach(uint i in candidates){
            if(direct!=null && Query(direct,i,"filter"))return true;
            object instance=null;
            try {
                Guid iid=typeof(IKsControl).GUID;
                int hr=topology.CreateNodeInstance(i,ref iid,out instance);
                attempts.Add(NativeJson.Object("node",i,"route","CreateNodeInstance","hr",hr.ToString("X8")));
                var proxy=instance as IKsControl;
                if(hr==0 && proxy!=null && Query(proxy,i,"node"))return true;
            } finally { if(instance!=null)NativeCom.Release(instance); }
        }
        return false;
    }

    static bool Run()
    {
        var devices=NativeDevice.Enumerate();
        object filter=null;
        try {
            var device=Select(devices);
            Guid iid=typeof(IBaseFilter).GUID;
            device.Moniker.BindToObject(null,null,ref iid,out filter);
            return Inspect(filter);
        } finally {
            try { NativeCom.Release(filter); }
            finally { foreach(var device in devices)device.Dispose(); }
        }
    }

    [STAThread] static int Main(string[] args)
    {
        Thread.CurrentThread.CurrentCulture=CultureInfo.InvariantCulture;
        try {
            if(args.Length!=2 || args[0]!="--output")throw new ArgumentException("Use --output NEW_DIRECTORY");
            output=Path.GetFullPath(args[1]);
            if(Directory.Exists(output)||File.Exists(output))throw new IOException("Use a new output directory");
            Directory.CreateDirectory(output);
            bool pass=false;
            try{pass=Run();}
            catch(Exception ex){report["error"]=ex.ToString();Console.Error.WriteLine(ex);}
            report["pass"]=pass;
            report["finished_utc"]=DateTime.UtcNow.ToString("o");
            NativeJson.WriteNew(Path.Combine(output,"report.json"),report);
            Console.WriteLine("{0} UVC XU GET, report {1}",pass?"PASS":"FAIL",output);
            return pass?0:1;
        } catch(Exception e){Console.Error.WriteLine(e);return 2;}
    }
}
