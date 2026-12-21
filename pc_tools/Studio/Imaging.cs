// DirectShow 负责视频接收与相机属性。界面显示为百分刻度，驱动写入与回读始终保留原始档位。
// 一套图表同时服务于预览、调参、快照和录像。
using System;
using System.IO;
using System.Drawing;
using System.Threading;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Collections.Generic;

static class FramePump {
    // 帧在回调内复制一次。限长单帧交接，显示慢时首选新帧，绝不排队拖慢 USB。
    static byte[] latest;
    // 新帧与显示提交共用唤醒信号。只保留最新帧，不等待 UI。
    internal static readonly AutoResetEvent Wake=new AutoResetEvent(false);
    internal static MjpegRecorder recorder;
    public static byte[] Next(){return Interlocked.Exchange(ref latest,null);}
    public static void Capture(IntPtr p,int n){
        if(n<4||n>NativeReceiveStatistics.MaximumSampleBytes||p==IntPtr.Zero||Marshal.ReadByte(p)!=255||
           Marshal.ReadByte(p,1)!=216||Marshal.ReadByte(p,n-2)!=255||Marshal.ReadByte(p,n-1)!=217)return;
        var b=new byte[n];Marshal.Copy(p,b,0,n);
        var sink=Volatile.Read(ref recorder);if(sink!=null)sink.Push(b);
        Interlocked.Exchange(ref latest,b);Wake.Set();
    }
}
sealed class Lens : IDisposable {
    internal NativeCapture graph;
    object control;
    ProcAmp proc;
    CameraControl camera;
    public readonly Dial[] Items={new Dial(0,"亮度"),new Dial(1,"对比度"),new Dial(3,"饱和度"),new Dial(4,"锐度"),
        new Dial(2,"色调"),new Dial(5,"伽马"),new Dial(7,"白平衡"),new Dial(10,"曝光"),new Dial(9,"增益")};
    public bool Locked(int i){return (i==6 && Items[6].Auto)||(i>=7 && Items[7].Auto);}
    public void Start(){
        FramePump.Next();
        var list=NativeDevice.Enumerate();
        try{
            var matches=list.FindAll(d=>d.IsP4x && d.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)>=0);
            if(matches.Count!=1 || list.FindAll(d=>d.IsP4x).Count!=1)throw new IOException("请只连接一台 SC2336 相机，检查 J15 数据线。");
            var device=matches[0];
            graph=new NativeCapture();graph.Start(device,30,IntPtr.Zero,new Size(1920,1080));
            control=graph.ControlSource;
            proc=control as ProcAmp;camera=control as CameraControl;
            if(proc==null||camera==null)throw new IOException("设备尚未提供调参功能，请核对固件。");
            foreach(Dial d in Items){
                int hr=d.Id==10?camera.GetRange(4,out d.Min,out d.Max,out d.Step,out d.Default,out d.Caps)
                              :proc.GetRange(d.Id,out d.Min,out d.Max,out d.Step,out d.Default,out d.Caps);
                if(hr<0||d.Step<1||d.Max<=d.Min||(d.Max-d.Min)%d.Step!=0||((d.Id==7||d.Id==10)&&(d.Caps&1)==0))
                    throw new IOException(d.Label+" 无可用范围");
                Read(d);
            }
        }catch{Dispose();throw;}finally{foreach(var d in list)d.Dispose();}
    }
    public void Read(Dial d){
        int v,f;
        int hr=d.Id==10?camera.Get(4,out v,out f):proc.Get(d.Id,out v,out f);
        if(hr<0 || v<d.Min || v>d.Max)throw new IOException(d.Label+" 读取失败 "+hr.ToString("X8"));
        d.Raw=v;d.Flags=f;
    }
    public void Set(int i,int value,bool auto){
        Dial d=Items[i];
        if(value<d.Min||value>d.Max||(value-d.Min)%d.Step!=0||(auto&&(d.Caps&1)==0))throw new IOException("档位无效");
        int f=auto?1:2;
        int hr=d.Id==10?camera.Set(4,value,f):proc.Set(d.Id,value,f);
        if(hr<0)throw new IOException(d.Label+" 写入失败 "+hr.ToString("X8"));
        Read(d);
        if((!auto && d.Raw!=value)||(d.Flags&f)==0)throw new IOException(d.Label+" 读回值不一致");
        if(i==7)Read(Items[8]);
    }
    public void Restore(bool oral=false){
        for(int i=0;i<6;i++)Set(i,Items[i].Default,false);
        Set(6,oral?5700:Items[6].Default,!oral);Set(7,Items[7].Default,true);
    }
    public void Dispose(){
        proc=null;camera=null;
        if(graph!=null){graph.Dispose();graph=null;}else if(control!=null)NativeCom.Release(control);
        control=null;FramePump.Next();
    }
    // 升级自检必须看到真实 USB JPEG、解码成功、帧持续到达、控制可读。
    public static bool Inspect(Action<string> log) {
        for(int attempt=0;attempt<5;attempt++){
            try{
                using(var l=new Lens()){
                    l.Start();
                    int full=0;var sw=Stopwatch.StartNew();
                    while(sw.ElapsedMilliseconds<4200){
                        Thread.Sleep(80);
                        var bytes=FramePump.Next();
                        if(bytes==null)continue;
                        if(full<4){
                            using(var s=new MemoryStream(bytes))
                            using(var im=Image.FromStream(s,false,true)){
                                if(im.Width!=1920||im.Height!=1080)return false;
                                full++;
                            }
                        }
                        var rx=l.graph.ReadReceiveCounters();
                        if(rx.Frames>=40&&full>=4&&rx.Rejected==0&&rx.LastFrameAgeSeconds<0.3){
                            l.Read(l.Items[3]);
                            log("USB 1920x1080 MJPEG frames="+rx.Frames+" decoded="+full+" controls=9 sharpness="+l.Items[3].Raw);
                            return true;
                        }
                    }
                }
            }catch(Exception e){log("UVC "+e.Message);}
            Thread.Sleep(650);
        }
        return false;
    }
}
