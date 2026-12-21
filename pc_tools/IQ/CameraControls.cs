// 通过 Windows 自带的 DirectShow 接口核对 UVC 属性，并用同一张图表抽取原始 MJPEG。
// 不修改 AMCap、不安装驱动。默认只读，指定空输出目录和参数表才执行调节试验。
using System;
using System.Drawing;
using System.Windows.Forms;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Collections.Generic;
using System.Threading;

[ComImport, Guid("C6E13360-30AC-11D0-A18C-00A0C9118956"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface ProcAmp {
    [PreserveSig] int GetRange(int property,out int min,out int max,out int step,out int def,out int caps);
    [PreserveSig] int Set(int property,int value,int flags);
    [PreserveSig] int Get(int property,out int value,out int flags);
}
[ComImport, Guid("C6E13370-30AC-11D0-A18C-00A0C9118956"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface CameraControl {
    [PreserveSig] int GetRange(int property,out int min,out int max,out int step,out int def,out int caps);
    [PreserveSig] int Set(int property,int value,int flags);
    [PreserveSig] int Get(int property,out int value,out int flags);
}
static class CameraControls {
    static string[] names={"brightness","contrast","hue","saturation","sharpness","gamma","color","wb","backlight","gain","exposure"};
    static int[] ids={0,1,2,3,4,5,7,10,9};
    static ProcAmp proc;
    static CameraControl cam;
    static bool failed;
    static int waiting;
    static byte[] raw;
    // 回调只复制试验选定的一张完整压缩帧。后续磁盘操作在主线程完成。
    internal static void Sample(IntPtr p,int n) {
        if (n>=4 && n<=NativeReceiveStatistics.MaximumSampleBytes && p!=IntPtr.Zero &&
            Interlocked.CompareExchange(ref waiting,0,1)==1) {
            var b=new byte[n]; Marshal.Copy(p,b,0,n);
            Interlocked.Exchange(ref raw,b);
        }
    }
    static int Read(int id,out int value,out int flags) {
        return id==10 ? cam.Get(4,out value,out flags) : proc.Get(id,out value,out flags);
    }
    static void Check(object filter) {
        proc=filter as ProcAmp;
        cam=filter as CameraControl;
        foreach(int id in ids) {
            if(id==10 ? cam==null : proc==null) {Console.WriteLine(names[id]+" interface missing");failed=true;continue;}
            int lo,hi,step,def,caps,value,flags;
            int hr=id==10 ? cam.GetRange(4,out lo,out hi,out step,out def,out caps) :
                            proc.GetRange(id,out lo,out hi,out step,out def,out caps);
            int get=Read(id,out value,out flags);
            Console.WriteLine("RANGE {0} hr={1:X8} min={2} max={3} step={4} def={5} caps={6} get={7:X8} value={8} flags={9}",
                              names[id],hr,lo,hi,step,def,caps,get,value,flags);
            if(hr<0 || get<0 || hi<=lo || (caps&2)==0 || ((id==7 || id==10) && (caps&1)==0))failed=true;
        }
    }
    static void Wait(int ms) {
        var watch=Stopwatch.StartNew();
        do { Application.DoEvents(); Thread.Sleep(3); } while(watch.ElapsedMilliseconds<ms);
    }
    // flags=1 自动，2 手动。Windows 曝光值为以秒为单位的 log2 整数。
    static void Set(int id,int value,int flags) {
        int hr=id==10 ? cam.Set(4,value,flags) : proc.Set(id,value,flags);
        Wait(80);
        int got,mode;
        int get=Read(id,out got,out mode);
        Console.WriteLine("SET {0} {1}/{2} hr={3:X8} get={4:X8} actual={5}/{6}",names[id],value,flags,hr,get,got,mode);
        if(hr<0 || get<0 || (flags==2 && got!=value) || (mode&flags)==0) failed=true;
    }
    // 先离线验证实拍清单。只接受本机测试值和独立的文件前缀，不连接 USB。
    static void VerifyPlan(string table) {
        var labels=new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        int frames=0;
        foreach(string line in File.ReadAllLines(table)) {
            string[] p=line.Trim().Split(new[]{' ','\t'},StringSplitOptions.RemoveEmptyEntries);
            if(p.Length==0 || p[0].StartsWith("#")) continue;
            if(p[0]=="wait" && p.Length==2 && int.Parse(p[1])>=0 && int.Parse(p[1])<=60000) continue;
            if(p.Length!=3) throw new IOException("bad plan line "+line);
            int z=int.Parse(p[2]);
            if(p[0]=="snap") {
                if(!System.Text.RegularExpressions.Regex.IsMatch(p[1],"^[A-Za-z0-9_-]{1,48}$") ||
                    !labels.Add(p[1]) || z<1 || z>30) throw new IOException("bad sample "+line);
                frames+=z;
                continue;
            }
            int id=Array.IndexOf(names,p[0]),v=int.Parse(p[1]);
            bool valid=Array.IndexOf(ids,id)>=0 && (z==2 || (z==1 && (id==7 || id==10)));
            if(id==0) valid &= v>=-128 && v<=127;
            else if(id==2) valid &= v>=-18000 && v<=18000 && v%100==0;
            else if(id==5) valid &= v>=1 && v<=500;
            else if(id==9) valid &= v>=0 && v<=192;
            else if(id==7) valid &= v>=2600 && v<=10000 && v%100==0;
            else if(id==10) valid &= v>=-11 && v<=-5;
            else valid &= v>=0 && v<=255;
            if(!valid) throw new IOException("invalid control "+line);
        }
        if(frames==0) throw new IOException("empty plan");
        Console.WriteLine("PLAN groups={0} frames={1}",labels.Count,frames);
    }
    // 一次会话内多次改变单个变量。退出前尝试恢复操作前读到的参数。
    static void Run(NativeDevice device,string path,string table) {
        if(Directory.Exists(path) || File.Exists(path)) throw new IOException("Use a new folder");
        Directory.CreateDirectory(path);
        using(var window=new Form {Text="SC2336 DirectShow 控制与实拍验证",ClientSize=new Size(960,540)})
        using(var graph=new NativeCapture()) {
            window.Show();
            graph.Start(device,30,window.Handle,window.ClientSize);
            Wait(1100);
            Check(graph.ControlSource);
            if(failed) return;
            graph.ReadReceiveCounters();
            var old=new Dictionary<int,int[]>();
            foreach(int id in ids) {
                int value,mode;
                if(Read(id,out value,out mode)<0) throw new IOException("read before test");
                old[id]=new[]{value,mode};
            }
            try {
                foreach(string line in File.ReadAllLines(table)) {
                    var part=line.Trim().Split(new[]{' ','\t'},StringSplitOptions.RemoveEmptyEntries);
                    if(part.Length==0 || part[0].StartsWith("#"))continue;
                    if(part[0]=="wait") {Wait(int.Parse(part[1]));continue;}
                    if(part[0]=="snap") {
                        if(Path.GetFileName(part[1])!=part[1] || part[1].Contains(":"))throw new IOException("invalid label");
                        int count=int.Parse(part[2]);
                        for(int i=0;i<count;i++) {
                            Wait(95); Interlocked.Exchange(ref raw,null);
                            Interlocked.Exchange(ref waiting,1);
                            var timeout=Stopwatch.StartNew();
                            while(Interlocked.CompareExchange(ref raw,null,null)==null && timeout.ElapsedMilliseconds<1600)Wait(4);
                            if(raw==null)throw new IOException("no frame");
                            string file=Path.Combine(path,part[1]+"-"+i+".jpg");
                            using(var stream=new FileStream(file,FileMode.CreateNew,FileAccess.Write))stream.Write(raw,0,raw.Length);
                        }
                        int e,f,wb,w;
                        if(Read(10,out e,out f)<0 || Read(7,out wb,out w)<0)throw new IOException("sample read failed");
                        Console.WriteLine("SAMPLE {0} n={1} exposure={2}/{3} wb={4}/{5}",part[1],count,e,f,wb,w);
                    } else {
                        int id=Array.IndexOf(names,part[0]);
                        if(!old.ContainsKey(id))throw new IOException("unknown control");
                        Set(id,int.Parse(part[1]),int.Parse(part[2]));
                    }
                    string issue=graph.PollError();
                    if(!String.IsNullOrEmpty(issue))throw new IOException(issue);
                }
            } finally {
                // 在手动档还原增益，再将曝光模式交回原来的自动或手动状态。
                foreach(int id in ids) if(id!=9 && id!=10) Set(id,old[id][0],old[id][1]);
                if((old[10][1]&2)!=0) {
                    Set(10,old[10][0],2);
                    Set(9,old[9][0],2);
                } else Set(10,old[10][0],1);
                Wait(800);
                int drawn,dropped;var rx=graph.ReadReceiveCounters();
                bool available=graph.ReadRenderCounters(out drawn,out dropped);
                Console.WriteLine("RESULT {0}x{1} frames={2} reject={3} gap={4:F3}ms drawn={5} dropped={6} renderer={7}",
                    graph.ReceivedMode.Width,graph.ReceivedMode.Height,rx.Frames,rx.Rejected,1000*rx.MaxInterFrameGapSeconds,drawn,dropped,available);
                Console.WriteLine("RX fps={0:F2}, age={1:F3}s. Review JPEGs separately.",rx.Fps,rx.LastFrameAgeSeconds);
                if(rx.Frames<1 || rx.Rejected!=0 || !available || dropped!=0 || !rx.HasRate || rx.Fps<29 ||
                   rx.LastFrameAgeSeconds>0.5 || graph.ReceivedMode.Width!=1920 || graph.ReceivedMode.Height!=1080)failed=true;
            }
        }
    }
    [STAThread] static int Main(string[] args) {
        try {
            if(args.Length==2) {
                VerifyPlan(args[1]);
                if(args[0]=="--check-plan") return 0;
            } else if(args.Length!=0) throw new IOException("Use no arguments or OUTPUT_DIRECTORY Compare.txt");
            var devices=NativeDevice.Enumerate();
            try {
                var target=devices.FindAll(x=>x.IsP4x && x.Name.IndexOf("SC2336",StringComparison.OrdinalIgnoreCase)>=0);
                if(target.Count!=1 || devices.FindAll(x=>x.IsP4x).Count!=1)throw new IOException("Require one Function EV SC2336 only");
                var d=target[0];
                Console.WriteLine(d.Name+" "+d.Path);
                if(args.Length==2)Run(d,args[0],args[1]);
                else {
                    object filter;Guid id=typeof(IBaseFilter).GUID;
                    d.Moniker.BindToObject(null,null,ref id,out filter);
                    try {Check(filter);} finally {NativeCom.Release(filter);}
                }
            }finally {foreach(var d in devices)d.Dispose();}
            return failed?1:0;
        }catch(Exception e){Console.Error.WriteLine(e);return 2;}
    }
}
