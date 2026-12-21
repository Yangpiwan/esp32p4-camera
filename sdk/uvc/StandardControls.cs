// 借用宿主的 DirectShow 相机源。图像、数字取景、自动模式、低照度和工频均走 Windows 标准接口。
// 只在 Attach 所在线程访问 COM。宿主持有源和图表，SDK 不开流、不安装驱动、不释放共享 RCW。
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

namespace SC2336.Uvc
{
    // 这些值是 SDK 的稳定索引。新增取景项排在原 10 项之后。
    public enum ControlId {
        Brightness=0, Contrast=1, Hue=2, Saturation=3, Sharpness=4, Gamma=5,
        WhiteBalance=7, BacklightCompensation=8, Gain=9, Exposure=10,
        Pan=11, Tilt=12, Roll=13, Zoom=14
    }
    public enum PowerLineFrequency { Off=0, Hz50=1, Hz60=2 }

    public sealed class ControlRange
    {
        public readonly int Minimum, Maximum, Step, DefaultValue;
        public readonly bool SupportsAuto;
        internal ControlRange(int min,int max,int step,int initial,int caps)
        {
            Minimum=min; Maximum=max; Step=step; DefaultValue=initial;
            SupportsAuto=(caps&1)!=0;
            if(min>=max || step<=0 || (caps&2)==0 || !Allows(max) || !Allows(initial))
                throw new InvalidDataException("驱动返回的手动范围、步长或默认值无效。");
        }
        public bool Allows(int value)
        {
            return value>=Minimum && value<=Maximum && ((long)value-Minimum)%Step==0;
        }
    }

    public sealed class ControlReading
    {
        public readonly int Value;
        public readonly bool Automatic;
        internal ControlReading(int value,bool automatic) { Value=value; Automatic=automatic; }
    }

    public sealed class StandardControls : IDisposable
    {
        const int Auto=1, Manual=2, ExposureId=4;
        const uint PowerLineId=13, PriorityId=19, KsBytes=40;
        static readonly Guid ProcAmpSet=new Guid("C6E13360-30AC-11D0-A18C-00A0C9118956");
        static readonly Guid CameraSet=new Guid("C6E13370-30AC-11D0-A18C-00A0C9118956");
        readonly int thread=Thread.CurrentThread.ManagedThreadId;
        IAMVideoProcAmp proc;
        IAMCameraControl camera;
        KsChannel frequency,priority;
        int lastColorLevel;
        internal event Action Closing;

        [ComImport,Guid("C6E13360-30AC-11D0-A18C-00A0C9118956"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        internal interface IAMVideoProcAmp {
            [PreserveSig] int GetRange(int id,out int min,out int max,out int step,out int initial,out int caps);
            [PreserveSig] int Set(int id,int value,int flags);
            [PreserveSig] int Get(int id,out int value,out int flags);
        }
        [ComImport,Guid("C6E13370-30AC-11D0-A18C-00A0C9118956"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        internal interface IAMCameraControl {
            [PreserveSig] int GetRange(int id,out int min,out int max,out int step,out int initial,out int caps);
            [PreserveSig] int Set(int id,int value,int flags);
            [PreserveSig] int Get(int id,out int value,out int flags);
        }
        // ksmedia.h 的 KSPROPERTY_VIDEOPROCAMP_S，32/64 位均按 8 字节对齐到 40 字节。
        [StructLayout(LayoutKind.Sequential,Size=40)]
        internal struct FrequencyData {
            internal Guid set;
            internal uint id,operation;
            internal int value;
            internal uint flags,capabilities;
        }
        [ComImport,Guid("31EFAC30-515C-11D0-A9AA-00AA0061BE93"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        internal interface IKsPropertySet {
            [PreserveSig] int Set(ref Guid set,uint id,ref FrequencyData instance,uint instanceSize,ref FrequencyData data,uint length);
            [PreserveSig] int Get(ref Guid set,uint id,ref FrequencyData instance,uint instanceSize,ref FrequencyData data,uint length,out uint copied);
            [PreserveSig] int QuerySupported(ref Guid set,uint id,out uint supported);
        }
        [ComImport,Guid("28F54685-06FD-11D2-B27A-00A0C9223196"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        internal interface IKsControl {
            [PreserveSig] int KsProperty(ref FrequencyData prop,uint length,ref FrequencyData data,uint size,out uint copied);
        }

        StandardControls(object filter)
        {
            proc=filter as IAMVideoProcAmp;
            camera=filter as IAMCameraControl;
            if(proc==null || camera==null) throw new NotSupportedException("源筛选器缺少 IAMVideoProcAmp 或 IAMCameraControl。");
            frequency=new KsChannel(filter,ProcAmpSet,PowerLineId);
            priority=new KsChannel(filter,CameraSet,PriorityId);
        }
        public static StandardControls Attach(object videoSourceFilter)
        {
            if(videoSourceFilter==null)throw new ArgumentNullException("videoSourceFilter");
            return new StandardControls(videoSourceFilter);
        }
        internal void CheckThread()
        {
            if(Thread.CurrentThread.ManagedThreadId!=thread)throw new InvalidOperationException("请在 Attach 所在线程使用筛选器。");
            if(proc==null)throw new ObjectDisposedException("StandardControls");
        }
        static void CheckResult(int hr,string operation)
        {
            if(hr!=0)throw new IOException(operation+" 失败，HRESULT 0x"+hr.ToString("X8"));
        }
        // 负数表示由 ProcAmp 处理。Pan/Tilt/Roll/Zoom 对应 IAMCameraControl 的 0～3。
        static int CameraId(ControlId id)
        {
            if(id==ControlId.Exposure)return ExposureId;
            return (int)id-(int)ControlId.Pan;
        }
        static bool Unsupported(int hr)
        {
            return hr==1 || hr==unchecked((int)0x80070490) || hr==unchecked((int)0x80070492) ||
                   hr==unchecked((int)0x80070491) || hr==unchecked((int)0x80004001);
        }
        // 旧固件和板上取景资源不足时允许隐藏缺少的控件。传输异常仍抛出。
        public bool TryGetRange(ControlId id,out ControlRange range)
        {
            CheckThread();
            if(!Enum.IsDefined(typeof(ControlId),id))throw new ArgumentOutOfRangeException("id");
            int min,max,step,initial,caps;
            int index=CameraId(id);
            int hr=index>=0
                ? camera.GetRange(index,out min,out max,out step,out initial,out caps)
                : proc.GetRange((int)id,out min,out max,out step,out initial,out caps);
            if(Unsupported(hr)){range=null;return false;}
            CheckResult(hr,"GetRange "+id);
            // -4 只允许自动曝光读回。相机切手动后会退出低照度，手动上限仍为 -5。
            if(id==ControlId.Exposure && max==-4)max=-5;
            range=new ControlRange(min,max,step,initial,caps);
            return true;
        }
        public ControlRange GetRange(ControlId id)
        {
            ControlRange range;
            if(!TryGetRange(id,out range))throw new NotSupportedException("当前设备未提供 "+id);
            return range;
        }
        internal ControlReading Read(ControlId id,ControlRange range)
        {
            int value,flags;
            int index=CameraId(id);
            int hr=index>=0 ? camera.Get(index,out value,out flags) : proc.Get((int)id,out value,out flags);
            CheckResult(hr,"Get "+id);
            bool slow=id==ControlId.Exposure && flags==Auto && value==-4 && GetLowLight();
            if((!range.Allows(value) && !slow) || (flags!=Manual && !(range.SupportsAuto && flags==Auto)))
                throw new InvalidDataException("驱动回读值或模式无效 "+id+" "+value+"/"+flags);
            if(id==ControlId.Saturation && value>0)lastColorLevel=value;
            return new ControlReading(value,flags==Auto);
        }
        public ControlReading Get(ControlId id) { return Read(id,GetRange(id)); }

        // SDK 只发送一次 SET。驱动可能延迟更新，短暂等待并回读，自动模式只比较模式。
        ControlReading Write(ControlId id,int value,bool automatic,ControlRange range)
        {
            if(!range.Allows(value))throw new ArgumentOutOfRangeException("value","不符合 "+id+" 的驱动范围或步长。");
            // v1.7.7 在设备端锁住快门并设置增益。旧固件拒绝时按真实 HRESULT 返回。
            int flags=automatic ? Auto : Manual;
            int index=CameraId(id);
            int hr=index>=0 ? camera.Set(index,value,flags) : proc.Set((int)id,value,flags);
            CheckResult(hr,"Set "+id);
            for(int i=0;i<5;i++) {
                Thread.Sleep(100);
                var actual=Read(id,range);
                if(actual.Automatic==automatic && (automatic || actual.Value==value))return actual;
            }
            throw new IOException(id+" 已发送，回读与请求不一致。请重新读取设备状态。");
        }
        // 新固件在 AE 下会保护系统默认增益。显式要求手动零增益时，先锁曝光再下发。
        public ControlReading SetManual(ControlId id,int value)
        {
            var range=GetRange(id);
            if(id==ControlId.Gain && value==0 && range.Allows(value) && Get(ControlId.Exposure).Automatic)
                SetAutomatic(ControlId.Exposure,false);
            return Write(id,value,false,range);
        }

        // 宿主的颜色开关使用标准饱和度。恢复时优先查设备记忆，旧设备在本次 Attach 内记忆。
        public bool GetColorEnabled() { return Get(ControlId.Saturation).Value>0; }
        public bool SetColorEnabled(bool enabled)
        {
            var range=GetRange(ControlId.Saturation);
            if(range.Minimum!=0 || range.Maximum<=0)
                throw new NotSupportedException("饱和度不具备从 0 开始的有效范围。");
            var current=Read(ControlId.Saturation,range);
            if((current.Value>0)==enabled)return enabled;
            int remembered=enabled ? Sc2336Xu.TryLastSaturation(proc) : 0;
            int level=remembered>0 && range.Allows(remembered) ? remembered :
                lastColorLevel>0 && range.Allows(lastColorLevel) ? lastColorLevel :
                range.DefaultValue>0 ? range.DefaultValue : range.Step;
            return Write(ControlId.Saturation,enabled?level:0,false,range).Value>0;
        }

        // 关闭自动时，锁定到当前 Windows 驱动档位。曝光单位为 log2(秒)。
        public ControlReading SetAutomatic(ControlId id,bool enabled)
        {
            var range=GetRange(id);
            if((id!=ControlId.WhiteBalance && id!=ControlId.Exposure) || !range.SupportsAuto)
                throw new NotSupportedException(id+" 没有独立的自动模式。");
            var current=Read(id,range);
            if(current.Automatic==enabled)return current;
            int manual=id==ControlId.Exposure && current.Value==-4 ? -5 : current.Value;
            return Write(id,manual,enabled,range);
        }

        // 两个 KS 属性分别选择传输接口，互不影响。仅首次读取允许更换接口，绝不重发 SET。
        sealed class KsChannel
        {
            readonly Guid propertySet;
            readonly uint id;
            readonly string name;
            readonly IKsControl ks;
            IKsPropertySet props;
            bool ready,scalar;
            uint support,lastFlags;
            internal KsChannel(object filter,Guid propertySet,uint id)
            {
                this.propertySet=propertySet;
                this.id=id;
                name=id==PriorityId ? "低照度" : "工频";
                props=filter as IKsPropertySet;
                ks=filter as IKsControl;
            }
            int Request(bool write,int value)
            {
                var set=propertySet;
                uint flags=write ? (lastFlags==0 ? (uint)Manual : lastFlags) : 0;
                var data=new FrequencyData {set=set,id=id,operation=write?2u:1u,value=value,flags=flags};
                var input=data;
                uint copied=0, length=scalar?4u:KsBytes;
                // 原生驱动通常返回完整结构。只返回 ULONG 的优先级驱动按原格式写回。
                if(scalar && write)data.set=new Guid(value,0,0,new byte[8]);
                int hr;
                if(props!=null)
                    hr=write ? props.Set(ref set,id,ref input,KsBytes,ref data,length)
                             : props.Get(ref set,id,ref input,KsBytes,ref data,length,out copied);
                else hr=ks.KsProperty(ref input,KsBytes,ref data,length,out copied);
                if(!ready && !write && Unsupported(hr))throw new NotSupportedException("当前设备未提供 "+name);
                CheckResult(hr,(write?"Set ":"Get ")+name);
                if(write)return value;
                if(id==PriorityId && copied==4) {
                    data.value=BitConverter.ToInt32(data.set.ToByteArray(),0);
                    data.flags=0;
                    scalar=true;
                } else if(copied<32 || copied>length)throw new InvalidDataException(name+" 的回读长度无效。");
                if(data.value<0 || data.value>(id==PriorityId?1:2) ||
                   (data.flags!=0 && data.flags!=Manual && !(id==PriorityId && data.flags==Auto)))
                    throw new InvalidDataException(name+" 的回读模式或数值无效。");
                lastFlags=data.flags;
                ready=true;
                return data.value;
            }
            internal int Read()
            {
                if(ready)return Request(false,-1);
                if(props!=null) {
                    Guid set=propertySet;
                    if(props.QuerySupported(ref set,id,out support)==0 && (support&1)!=0) {
                        try { return Request(false,-1); }
                        catch(IOException) { if(ks==null)throw; }
                        catch(NotSupportedException) { if(ks==null)throw; }
                    }
                    props=null;
                }
                if(ks==null)throw new NotSupportedException("当前筛选器无法读取 "+name);
                return Request(false,-1);
            }
            internal int Set(int value)
            {
                int current=Read();
                if(current==value)return current;
                if(props!=null && (support&2)==0)throw new NotSupportedException(name+" 属性只读。");
                Request(true,value);
                for(int i=0;i<5;i++) {
                    Thread.Sleep(120);
                    int actual=Read();
                    if(actual==value)return actual;
                }
                throw new IOException(name+" 已发送，回读与请求不一致。请重新读取设备状态。");
            }
        }
        public PowerLineFrequency GetPowerLine()
        {
            CheckThread();
            return (PowerLineFrequency)frequency.Read();
        }
        public PowerLineFrequency SetPowerLine(PowerLineFrequency frequency)
        {
            CheckThread();
            if(!Enum.IsDefined(typeof(PowerLineFrequency),frequency))throw new ArgumentOutOfRangeException("frequency");
            return (PowerLineFrequency)this.frequency.Set((int)frequency);
        }
        public bool GetLowLight()
        {
            CheckThread();
            return priority.Read()==1;
        }
        // v1.8.2 手动低照度调整暗部曲线，自动时允许延长快门。旧固件拒绝时原样报告错误，不代切 AE。
        public bool SetLowLight(bool enabled)
        {
            CheckThread();
            return priority.Set(enabled ? 1 : 0)==1;
        }
        public void Dispose()
        {
            if(proc==null)return;
            CheckThread();
            var stop=Closing;
            Closing=null;
            proc=null; camera=null; frequency=null; priority=null;
            if(stop!=null)stop();
        }
    }
}
