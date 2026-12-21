// 直接驱动指定 EXE 的 JPEG 解码线程和冻结菜单。窗口不显示，禁止打开 USB。
// 当处理被旁路、两轴任一相位仍明显、中心误改或同帧切换污染原图时失败。
using System;
using System.IO;
using System.Reflection;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using System.Diagnostics;
using System.Threading;
using System.Linq;
class GridReplay {
    static object desk;
    static Window win;
    static Type t;
    static MethodInfo capture;
    static FieldInfo F(string name){return t.GetField(name,BindingFlags.Instance|BindingFlags.NonPublic);}
    static void Run(string name){t.GetMethod(name,BindingFlags.Instance|BindingFlags.NonPublic).Invoke(desk,null);}
    static void Need(bool ok,string message){if(!ok)throw new Exception(message);}
    static BitmapSource View(){return (BitmapSource)((Image)win.FindName("frame")).Source;}
    static byte[] Pixels(BitmapSource im){
        var x=new FormatConvertedBitmap(im,PixelFormats.Bgr24,null,0);
        byte[] p=new byte[1920*1080*3];x.CopyPixels(p,5760,0);return p;
    }
    static double[] Phase(byte[] b,int x0,int y0,int h){
        double[] v=new double[4];
        for(int y=y0;y<y0+h;y++)for(int x=x0;x<x0+96;x++){
            int i=(1920*y+x)*3;
            v[2*(y%2)+(x%2)]+=(b[i]*.114+b[i+1]*.587+b[i+2]*.299)/(24*h);
        }
        return v;
    }
    static double Span(double[] v){return v.Max()-v.Min();}
    static void Deliver(byte[] b){
        var pin=System.Runtime.InteropServices.GCHandle.Alloc(b,System.Runtime.InteropServices.GCHandleType.Pinned);
        try{capture.Invoke(null,new object[]{pin.AddrOfPinnedObject(),b.Length});}
        finally{pin.Free();}
    }
    static void WaitFor(byte[] b){
        object previous=F("lastJpeg").GetValue(desk);
        Deliver(b);
        var dispatcher=Dispatcher.CurrentDispatcher;
        var frame=new DispatcherFrame();
        var timeout=new DispatcherTimer{Interval=TimeSpan.FromSeconds(2)};
        timeout.Tick+=delegate{frame.Continue=false;};
        DispatcherHookEventHandler done=delegate{
            if(!Object.ReferenceEquals(previous,F("lastJpeg").GetValue(desk)))frame.Continue=false;
        };
        dispatcher.Hooks.OperationCompleted+=done;timeout.Start();
        try{Dispatcher.PushFrame(frame);}finally{timeout.Stop();dispatcher.Hooks.OperationCompleted-=done;}
        Need(!Object.ReferenceEquals(previous,F("lastJpeg").GetValue(desk)),"dispatch timeout");
    }
    static void Toggle(){
        var menu=(MenuItem)win.FindName("gridFilter");
        Need(menu!=null,"no comparison switch");
        menu.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
    }
    static void Save(BitmapSource im,string path){
        var enc=new PngBitmapEncoder();enc.Frames.Add(BitmapFrame.Create(im));
        using(var file=File.Create(path))enc.Save(file);
    }
    // 用同一帧解码值和 EXE 实际提交的像素绘制离线对照，整数倍显示，不增加锐化。
    static void Panel(BitmapSource source,BitmapSource output,double before,double after,string folder,int n){
        var visual=new DrawingVisual();
        RenderOptions.SetBitmapScalingMode(visual,BitmapScalingMode.NearestNeighbor);
        using(var dc=visual.RenderOpen()){
            dc.DrawRectangle(Brushes.White,null,new Rect(0,0,848,514));
            for(int side=0;side<2;side++){
                int x=26+412*side;
                var crop=new CroppedBitmap(side==0?source:output,new Int32Rect(0,0,96,96));
                dc.DrawImage(crop,new Rect(x,66,384,384));
                var title=new FormattedText(side==0?"相机 JPEG":"网纹抑制预览",System.Globalization.CultureInfo.CurrentUICulture,FlowDirection.LeftToRight,new Typeface("Microsoft YaHei UI"),20,side==0?Brushes.MidnightBlue:Brushes.Teal,1.0);
                dc.DrawText(title,new Point(x,19));
                var note=new FormattedText("四相亮度差  "+(side==0?before:after).ToString("F2")+"  /  255",System.Globalization.CultureInfo.CurrentUICulture,FlowDirection.LeftToRight,new Typeface("Microsoft YaHei UI"),16,Brushes.DarkSlateGray,1.0);
                dc.DrawText(note,new Point(x,465));
            }
        }
        var target=new RenderTargetBitmap(848,514,96,96,PixelFormats.Pbgra32);
        target.Render(visual);Save(target,Path.Combine(folder,"compare-"+n+".png"));
    }
    static void Check(string path,int n,string folder){
        byte[] b=File.ReadAllBytes(path);
        BitmapSource source=BitmapFrame.Create(new MemoryStream(b),BitmapCreateOptions.IgnoreColorProfile,BitmapCacheOption.OnLoad);
        var original=Pixels(source);
        WaitFor(b);
        var screen=Pixels(View());
        int x=n==3?192:n==4?1824:0,y=n==3?1008:n==4?576:0,h=n<=2?96:72;
        var before=Phase(original,x,y,h);var after=Phase(screen,x,y,h);
        Console.WriteLine("Frame {0} ROI ({1},{2}) 96x{3} range {4:F2} -> {5:F2}, mean shift {6:F3}",n,x,y,h,Span(before),Span(after),after.Average()-before.Average());
        if(n<=2){
            double diff0=0,diff1=0;
            for(int yy=0;yy<96;yy++)for(int xx=0;xx<95;xx++){
                int k=(1920*yy+xx)*3+1;
                diff0+=Math.Abs(original[k+3]-original[k]);diff1+=Math.Abs(screen[k+3]-screen[k]);
            }
            Console.WriteLine("Horizontal pixel change ratio {0:F3}",diff1/diff0);
            Need(diff1<diff0*.5,"local ripple remains");
            // 平滑实拍角区的孤立亮暗点。避免把网状纹路换成稀疏噪点。
            int impulses=0;
            for(int yy=1;yy<95;yy++)for(int xx=1;xx<95;xx++){
                int k=(1920*yy+xx)*3+1;
                if(Math.Abs(4*screen[k]-screen[k-3]-screen[k+3]-screen[k-5760]-screen[k+5760])>120)impulses++;
            }
            Console.WriteLine("Corner outliers {0}/8836",impulses);
            Need(impulses*100<8836,"over 1 percent isolated noise");
        }
        Need(Span(before)>15,"weak fixture");
        Need(Span(after)<5 && Span(after)<Span(before)*.25,"grid remains");
        Need(Math.Abs(before.Average()-after.Average())<1,"brightness drift");
        if(n<=2){
            for(int row=486;row<594;row++) for(int i=(row*1920+864)*3;i<(row*1920+1056)*3;i++)
                Need(original[i]==screen[i],"center changed");
            Save(View(),Path.Combine(folder,n+"-view.png"));
            Panel(source,View(),Span(before),Span(after),folder,n);
        }
        F("frozen").SetValue(desk,true);
        Toggle();Need(Pixels(View()).SequenceEqual(original),"original compare");
        Toggle();Need(Pixels(View()).SequenceEqual(screen),"freeze not repeatable");
        Need(b.SequenceEqual(File.ReadAllBytes(path))&&b.SequenceEqual((byte[])F("lastJpeg").GetValue(desk)),"JPEG altered");
        F("frozen").SetValue(desk,false);
    }
    // 按 30 Hz 注入真实文件，在 UI 线程统计提交帧。没有启动物理设备或显示器。
    static void Paced(byte[][] data){
        var dispatcher=Dispatcher.CurrentDispatcher;
        var frame=new DispatcherFrame();
        int prior=(int)F("submitted").GetValue(desk);
        double elapsed=0;
        var send=new Thread(new ThreadStart(delegate{
            var sw=Stopwatch.StartNew();
            for(int j=0;j<300;j++){
                double deadline=j*1000.0/30;
                while(sw.Elapsed.TotalMilliseconds<deadline) Thread.Sleep(1);
                Deliver(data[j%data.Length]);
            }
            elapsed=sw.Elapsed.TotalMilliseconds;
            Thread.Sleep(250);
            dispatcher.BeginInvoke(new Action(delegate{frame.Continue=false;}));
        }));
        send.Start();Dispatcher.PushFrame(frame);send.Join();
        int frames=(int)F("submitted").GetValue(desk)-prior;
        string mode=((MenuItem)win.FindName("gridFilter")).IsChecked?"filtered preview":"original";
        Console.WriteLine("{0}, 30 Hz file replay, 300 injected in {1:F1} ms, {2} UI commits, no USB or physical display",mode,elapsed,frames);
        Need(frames>=294 && elapsed<10200,"paced replay below 98%");
    }
    [STAThread] static int Main(string[] args){
        try{
            new Application();
            var asm=Assembly.LoadFrom(args[0]);t=asm.GetType("Desk",true);
            desk=Activator.CreateInstance(t,true);win=(Window)F("win").GetValue(desk);
            Need(!win.IsLoaded,"unexpected hardware startup");
            capture=asm.GetType("FramePump").GetMethod("Capture");
            Run("Pump");
            // 首帧应能与相机 JPEG 直接解码结果逐像素匹配。冻结再切换，验证输入不可被显示处理覆盖。
            byte[] initial=File.ReadAllBytes(args[2]);WaitFor(initial);
            var decoded=BitmapFrame.Create(new MemoryStream(initial),BitmapCreateOptions.IgnoreColorProfile,BitmapCacheOption.OnLoad);
            var unaltered=Pixels(decoded);
            Need(!((MenuItem)win.FindName("gridFilter")).IsChecked&&Pixels(View()).SequenceEqual(unaltered),"default filter must be off");
            F("frozen").SetValue(desk,true);
            Toggle();
            Need(win.Title.Contains("仅预览")&&!Pixels(View()).SequenceEqual(unaltered),"preview-only filter inactive");
            Toggle();
            Need(Pixels(View()).SequenceEqual(unaltered)&&initial.SequenceEqual((byte[])F("lastJpeg").GetValue(desk)),"raw frame not restored");
            F("frozen").SetValue(desk,false);
            Console.WriteLine("PASS default unfiltered JPEG pixels, frozen G toggle and source preservation");
            Toggle();
            for(int n=1;n<=4;n++)Check(args[n+1],n,args[1]);
            var data=new[]{File.ReadAllBytes(args[2]),File.ReadAllBytes(args[3])};
            // 先关闭处理后收一帧，再冻结切回，验证逆序开关及原图缓存。
            Toggle();WaitFor(data[0]);
            F("frozen").SetValue(desk,true);
            var unfiltered=Pixels(View());Toggle();
            Need(Span(Phase(unfiltered,0,0,96))>50 && Span(Phase(Pixels(View()),0,0,96))<5,"cold toggle");
            F("frozen").SetValue(desk,false);
            var sw=Stopwatch.StartNew();
            double[] sample=new double[120];
            for(int j=0;j<120;j++){
                double start=sw.Elapsed.TotalMilliseconds;
                WaitFor(data[j%2]);
                sample[j]=sw.Elapsed.TotalMilliseconds-start;
            }
            Array.Sort(sample);
            Console.WriteLine("Min {0:F2}, median {1:F2}, p95 {2:F2}, max {3:F2} ms",sample[0],sample[59],sample[113],sample[119]);
            double ms=sw.Elapsed.TotalMilliseconds/120;
            Console.WriteLine("120 sequential 1080p frames, decode + process + Dispatcher, mean {0:F2} ms (no screen or USB)",ms);
            Need(ms<33.33,"30 FPS budget exceeded");
            Paced(data);
            Toggle();Paced(data);
            Need(Pixels(View()).SequenceEqual(Pixels(BitmapFrame.Create(new MemoryStream((byte[])F("lastJpeg").GetValue(desk)),
                 BitmapCreateOptions.IgnoreColorProfile,BitmapCacheOption.OnLoad))),"last raw frame changed during replay");
            Console.WriteLine("PASS frozen A/B, original JPEG, central gray card, spatial parity, throughput");
            return 0;
        }catch(Exception e){Console.WriteLine("FAIL "+e);return 1;}
        finally{if(desk!=null)Run("StopLive");}
    }
}
