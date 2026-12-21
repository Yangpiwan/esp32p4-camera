// SC2336 的 Windows 标准 UVC 扩展。宿主借出自己的 DirectShow 源筛选器，SDK 只读写 XU。
// 调用者保留筛选器及视频图表的所有权，须在同一 COM 线程串行使用并先释放 SDK。
using System;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;

[assembly:AssemblyTitle("SC2336 UVC Extension Unit")]
[assembly:AssemblyVersion("1.0.0.0")]
[assembly:AssemblyFileVersion("1.5.0.0")]
[assembly:ComVisible(false)]

namespace SC2336.Uvc
{
    public enum TemperatureStatus : ushort { Unsupported, Valid, Error, Stale, Starting, OutOfRange }
    public enum PowerStatus : ushort { Starting, Disconnected, Valid, AdcError, OutOfRange, Stale, Missing, VoltageOnly, CurrentFault }
    [Flags]
    public enum ProfileFlags : uint { None=0, Present=4, Dirty=8, Error=16, Loaded=32, Stored=64 }

    public sealed class ChipTemperature
    {
        public readonly TemperatureStatus Status;
        public readonly double? Celsius;
        public bool IsValid { get { return Celsius.HasValue; } }
        internal ChipTemperature(byte[] bytes)
        {
            Status=(TemperatureStatus)BitConverter.ToUInt16(bytes,2);
            short t=BitConverter.ToInt16(bytes,0);
            if(Status==TemperatureStatus.Valid && t>=0 && t<=1000) Celsius=t/10.0;
        }
    }

    // 电压和电流是两次独立的 USB 读取。状态 7 和 8 仍可提供有效电压。
    public sealed class ElectricalReading
    {
        public readonly PowerStatus Status;
        public readonly int? Millivolts;
        public readonly int? Milliamps;
        public bool IsValid { get { return Millivolts.HasValue || Milliamps.HasValue; } }
        internal ElectricalReading(byte[] bytes,bool voltage)
        {
            Status=(PowerStatus)BitConverter.ToUInt16(bytes,2);
            ushort raw=BitConverter.ToUInt16(bytes,0);
            if(voltage && (Status==PowerStatus.Valid || Status==PowerStatus.VoltageOnly || Status==PowerStatus.CurrentFault)
                && raw>=3500 && raw<=5700) Millivolts=raw;
            if(!voltage && Status==PowerStatus.Valid && raw<=3000) Milliamps=raw;
        }
    }

    public sealed class RgbLevels
    {
        public readonly int Red,Green,Blue;
        internal RgbLevels(byte[] bytes)
        {
            Red=bytes[0];Green=bytes[1];Blue=bytes[2];
            if(Red>100 || Green>100 || Blue>100) throw new InvalidDataException("XU 返回的 RGB 超出 0～100。");
        }
    }

    // XU7 的两个小端值分别计数已完成 USB 传输的通知。重新配置 USB 时清零，各自满 65536 回绕。
    // 读计数不清零。传输完成无法证明 Windows 属性页已处理消息。
    public sealed class NotificationCounts
    {
        public readonly ushort WhiteBalance;
        public readonly ushort Exposure;
        internal NotificationCounts(byte[] bytes)
        {
            WhiteBalance=(ushort)(bytes[0] | bytes[1]<<8);
            Exposure=(ushort)(bytes[2] | bytes[3]<<8);
        }
    }

    public sealed class Sc2336Xu : IDisposable
    {
        public static readonly Guid ExtensionId=new Guid("29A47C80-E6F3-4EB1-9A82-15C598FE3541");
        static readonly Guid deviceSpecific=new Guid("941C7AC0-C559-11D0-8A2B-00A0C9255AC1");
        const uint KsGet=1,KsSet=2,KsTopology=0x10000000;
        const uint Temperature=1,Voltage=2,Rgb=3,Defaults=4,Profile=5,Current=6,Notifications=7,LastSaturation=8;
        readonly int thread=Thread.CurrentThread.ManagedThreadId;
        IKsControl control;
        public uint NodeId { get; private set; }

        // Windows SDK vidcap.h 和 ksproxy.h 的 COM 方法按原 vtable 顺序声明。
        [ComImport,Guid("720D4AC0-7533-11D0-A5D6-28DB04C10000"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        internal interface IKsTopologyInfo
        {
            [PreserveSig] int get_NumCategories(out uint n);
            [PreserveSig] int get_Category(uint i,out Guid id);
            [PreserveSig] int get_NumConnections(out uint n);
            [PreserveSig] int get_ConnectionInfo(uint i,IntPtr connection);
            [PreserveSig] int get_NodeName(uint i,IntPtr text,uint length,out uint actual);
            [PreserveSig] int get_NumNodes(out uint n);
            [PreserveSig] int get_NodeType(uint i,out Guid type);
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct NodeProperty { internal Guid set; internal uint selector,flags,node,reserved; }

        [ComImport,Guid("28F54685-06FD-11D2-B27A-00A0C9223196"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        internal interface IKsControl
        {
            [PreserveSig] int KsProperty(ref NodeProperty prop,uint size,
                [In,Out,MarshalAs(UnmanagedType.LPArray,SizeParamIndex=3)] byte[] data,uint length,out uint received);
        }

        Sc2336Xu(IKsControl access,uint node) { control=access;NodeId=node; }

        // 以实际 KS 节点和 GUID 查询。USB 实体 4 并非固定的 KS 节点号。识别过程只发送 GET。
        public static Sc2336Xu Attach(object videoSourceFilter)
        {
            if(videoSourceFilter==null) throw new ArgumentNullException("videoSourceFilter");
            var topology=videoSourceFilter as IKsTopologyInfo;
            var access=videoSourceFilter as IKsControl;
            if(topology==null || access==null) throw new NotSupportedException("请传入支持 IKsTopologyInfo 和 IKsControl 的视频源筛选器。");
            uint count;
            int hr=topology.get_NumNodes(out count);
            if(hr!=0 || count>256) throw new IOException("KS 拓扑查询失败，HRESULT 0x"+hr.ToString("X8"));
            Sc2336Xu found=null;
            Exception last=null;
            for(uint i=0;i<count;i++) {
                Guid type;
                if(topology.get_NodeType(i,out type)!=0 || (type!=deviceSpecific && type!=ExtensionId)) continue;
                var candidate=new Sc2336Xu(access,i);
                try { candidate.GetResetCode();candidate.GetPersistence(); }
                catch(IOException ex){last=ex;continue;}
                if(found!=null)throw new InvalidOperationException("存在多个匹配的 SC2336 扩展节点。");
                found=candidate;
            }
            if(found==null)throw new NotSupportedException("未找到可读取的 SC2336 扩展单元，请核对固件与筛选器。",last);
            return found;
        }

        // SET 成功只表示传输完成。任何失败均不自动重发，避免复位或写入执行两次。
        byte[] Transfer(uint selector,bool write,byte[] bytes)
        {
            if(control==null)throw new ObjectDisposedException("Sc2336Xu");
            if(Thread.CurrentThread.ManagedThreadId!=thread)throw new InvalidOperationException("请在 Attach 所在线程使用筛选器。");
            var p=new NodeProperty { set=ExtensionId,selector=selector,flags=KsTopology|(write?KsSet:KsGet),node=NodeId };
            uint actual;
            int hr=control.KsProperty(ref p,(uint)Marshal.SizeOf(typeof(NodeProperty)),bytes,(uint)bytes.Length,out actual);
            if((selector==Notifications || selector==LastSaturation) && (hr==1 || hr==unchecked((int)0x80070490) || hr==unchecked((int)0x80070491)
                || hr==unchecked((int)0x80070492) || hr==unchecked((int)0x80004001)))
                throw new NotSupportedException("当前驱动或固件未提供 XU"+selector+"，HRESULT 0x"+hr.ToString("X8"));
            if(hr!=0 || (!write && actual!=bytes.Length))
                throw new IOException(String.Format("SC2336 XU {0} #{1}，HRESULT 0x{2:X8}，返回 {3} 字节。",write?"SET":"GET",selector,hr,actual));
            return bytes;
        }

        public ChipTemperature GetTemperature() { return new ChipTemperature(Transfer(Temperature,false,new byte[4])); }
        public ElectricalReading GetVoltage() { return new ElectricalReading(Transfer(Voltage,false,new byte[4]),true); }
        public ElectricalReading GetCurrent() { return new ElectricalReading(Transfer(Current,false,new byte[4]),false); }
        public RgbLevels GetRgb() { return new RgbLevels(Transfer(Rgb,false,new byte[3])); }

        // v1.8.2 的可选只读诊断。早期固件不依赖此项完成 Attach，失败不能解读为计数 0。
        public NotificationCounts GetNotificationCounts()
        {
            return new NotificationCounts(Transfer(Notifications,false,new byte[4]));
        }

        // 只读 XU8 保留上一次非零饱和度。黑白模式时也能从新连接取回。
        public byte GetLastSaturation()
        {
            byte value=Transfer(LastSaturation,false,new byte[1])[0];
            if(value==0)throw new InvalidDataException("XU8 返回的彩色饱和度不能为 0。");
            return value;
        }

        // 标准颜色接口只在需要恢复彩色时探测可选扩展。旧驱动或扩展不可用时交给本地记忆。
        internal static int TryLastSaturation(object source)
        {
            try { using(var xu=Attach(source))return xu.GetLastSaturation(); }
            catch(NotSupportedException) {} catch(InvalidOperationException) {}
            catch(IOException) {} catch(InvalidDataException) {} catch(COMException) {}
            return 0;
        }

        // 第 4 项读回应固定为 0，不能作为复位成功证据。
        public byte GetResetCode()
        {
            byte code=Transfer(Defaults,false,new byte[1])[0];
            if(code!=0)throw new InvalidDataException("SC2336 复位读取值应为 0。");
            return code;
        }
        public ProfileFlags GetPersistence()
        {
            return (ProfileFlags)BitConverter.ToUInt32(Transfer(Profile,false,new byte[4]),0);
        }

        // 0～100，50 居中。先由宿主锁定手动白平衡。成功返回三通道实际读值，未承诺断电保存。
        public RgbLevels SetRgb(int red,int green,int blue)
        {
            if((uint)red>100)throw new ArgumentOutOfRangeException("red");
            if((uint)green>100)throw new ArgumentOutOfRangeException("green");
            if((uint)blue>100)throw new ArgumentOutOfRangeException("blue");
            Transfer(Rgb,true,new byte[]{(byte)red,(byte)green,(byte)blue});
            var read=GetRgb();
            if(read.Red!=red || read.Green!=green || read.Blue!=blue)
                throw new IOException("RGB 已发送，回读与请求不同，请重新读取当前状态。");
            return read;
        }

        // 仅在明确要求时调用。相机逐项复位，调用后须重读标准属性、RGB 和保存状态。
        public void RequestDefaults() { Transfer(Defaults,true,new byte[]{1}); }

        // 仅解除托管引用。不对宿主共享的 RCW 做 ReleaseComObject，不停止视频图表。
        public void Dispose() { control=null; }
    }
}
