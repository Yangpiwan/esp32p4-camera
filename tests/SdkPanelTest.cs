// 只引用交付 DLL。由父进程代理 EP0 到 RISC-V 模拟器。禁止调用默认连接。
using System;
using System.Linq;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using SC2336.Sdk;
using IQ=SC2336.Sdk.Control;

class Sim : IControlPort {
    public int writes;
    public bool gone,corrupt,overrun,stale;
    public bool closed,legacy;
    byte[] Wire(byte code,int n,int low,int high,byte[] b){
        if(gone||closed)throw new IOException("unplugged");
        Console.WriteLine("{0} {1} {2} {3} {4}",code,n,low,high,b==null?"-":Convert.ToBase64String(b));
        Console.Out.Flush();var line=Console.ReadLine();
        if(line=="STALL"||line==null)throw new IOException("STALL "+code);
        var result=Convert.FromBase64String(line);
        if(corrupt&&code==0x62)result[24]^=1;
        if(overrun&&code==0x65)result[2]^=1;
        return result;
    }
    public byte[] Read(byte req,ushort lo,ushort hi,ushort length){
        return Wire(legacy&&req==0x51?(byte)90:stale&&req==0x61?(byte)95:req,length,lo,hi,null);
    }
    public void Write(byte req,byte[] bytes){writes++;Wire(req,bytes.Length,0,0,bytes);}
    public void Dispose(){closed=true;}
}
class SdkPanelTest {
    static void Assert(bool result,string name){if(!result)throw new Exception(name);}
    static void Refused<T>(Action op) where T:Exception{
        try{op();}catch(T){return;}throw new Exception("did not reject "+typeof(T));
    }
    static void Click(Window w,string name){((Button)(w.FindName(name)??((DockPanel)w.Content).Children.OfType<StackPanel>().First().FindName(name))).RaiseEvent(new RoutedEventArgs(Button.ClickEvent));}
    static string Txt(Window w,string name){return ((TextBlock)w.FindName(name)).Text;}
    static void Draw(Window w,string file){
        var root=(FrameworkElement)w.Content;root.Measure(new Size(548,640));root.Arrange(new Rect(0,0,548,640));root.UpdateLayout();
        var bmp=new RenderTargetBitmap(548,640,96,96,PixelFormats.Pbgra32);var bg=new DrawingVisual();using(var d=bg.RenderOpen())d.DrawRectangle(w.Background,null,new Rect(0,0,548,640));bmp.Render(bg);bmp.Render(root);
        var png=new PngBitmapEncoder();png.Frames.Add(BitmapFrame.Create(bmp));
        using(var f=File.Create(file))png.Save(f);
    }
    [STAThread] static int Main(string[] args){
        try{
            var port=new Sim();
            int hz=int.Parse(args[0]);
            var sample=File.ReadAllBytes(args[1]);
            using(var c=Camera.Open(port)){
                Assert(c.HasControls&&c.FrequencyHz==hz&&port.writes==0,"connect without write");
                Assert(c.Get(IQ.Gain).Locked&&!c.Get(IQ.WhiteBalance).Locked,"default");
                Refused<InvalidOperationException>(()=>c.SetMark(IQ.Gain,17));
                Refused<ArgumentOutOfRangeException>(()=>c.SetRaw(IQ.WhiteBalance,5790));
                Refused<ArgumentOutOfRangeException>(()=>c.SetMark(IQ.Contrast,101));
                Assert(port.writes==0,"invalid writes");
                c.SetAuto(IQ.WhiteBalance,true);
                Refused<InvalidOperationException>(()=>c.SetRgb(50,51,50));
                c.Lock5700();c.SetRgb(45,56,61);Assert(c.Rgb.SequenceEqual(new byte[]{45,56,61}),"RGB");c.SetRgb(50,50,50);
                c.SetAuto(IQ.Exposure,false);
                for(int i=0;i<9;i++){
                    var key=(IQ)i;
                    foreach(int mark in new[]{0,50,100}){
                        c.SetMark(key,mark);
                        var d=c.Get(key);
                        Assert(d.Mark==mark,"mark "+mark+" item "+key);
                    }
                }
                c.SetRaw(IQ.Exposure,101);Assert(c.ExposureMilliseconds==10.1,"100us");
                c.EnableColor(false);Assert(c.Get(IQ.Saturation).Raw==0,"monochrome");
                c.EnableColor(true);Assert(c.Get(IQ.Saturation).Raw==255,"undo monochrome");
                c.EnableShadow(true);Assert(c.Get(IQ.Gamma).Raw==120,"shadow");
                c.EnableShadow(false);Assert(c.Get(IQ.Gamma).Raw==500,"undo shadow");
                c.RestoreDefaults();
                Assert(c.Get(IQ.WhiteBalance).Raw==5700&&c.Get(IQ.Gain).Locked,"restore");
                var v=c.ReadPower(0);
                Assert(v.Millivolts==null&&v.Health.Celsius==42.7,"thermal only");
                port.stale=true;Assert(c.ReadPower(0).Health.Celsius==null,"stale");port.stale=false;
                port.corrupt=true;Refused<IOException>(()=>c.Refresh());port.corrupt=false;
                byte[] jpg=c.Snapshot();Assert(jpg.SequenceEqual(sample),"JPEG bytes");
                var g=GrayReading.Measure(jpg);Assert(g.Green>0&&g.Red>0&&g.Blue>0,"center");
                port.overrun=true;Refused<IOException>(()=>c.Snapshot());port.overrun=false;
                port.gone=true;Refused<IOException>(()=>c.Refresh());
                Console.Error.WriteLine("PASS DLL camera {0}Hz writes={1}, all marks/endpoints, AE/AWB, loss, RGB, CRC, JPEG {2} bytes, gray {3:F2}/{4:F2}/{5:F2}",hz,port.writes,jpg.Length,g.Red,g.Green,g.Blue);
            }
            Assert(port.closed,"release");
            port=new Sim{legacy=true};
            using(var c=Camera.Open(port)){
                Assert(!c.HasControls,"legacy limited");
                Refused<NotSupportedException>(()=>c.RestoreDefaults());
                Assert(port.writes==0,"legacy no writes");
            }
            var app=new Application{ShutdownMode=ShutdownMode.OnExplicitShutdown};
            Assert(!typeof(Camera).Assembly.GetTypes().Any(t=>t.Name=="NativeCapture"||t.Name=="NativeDevice"||t.Name=="IBaseFilter"),"no second UVC");
            var ui=new Sim();Camera opened=null;
            var w=CameraPanel.CreateWindow(delegate{return opened=Camera.Open(ui);});
            w.RaiseEvent(new RoutedEventArgs(Window.LoadedEvent));
            var tabs=(TabControl)w.FindName("tabs");
            Assert(tabs.Items.Count==3&&((StackPanel)w.FindName("rows")).Children.Count==9,"panel "+Txt(w,"dialogHint"));
            Assert(ui.writes==0&&Txt(w,"usbTemp").Contains("42.7"),"no writes or thermal");
            Draw(w,Path.Combine(args[2],"page1.png"));
            tabs.SelectedIndex=1;
            Assert(((StackPanel)w.FindName("channels")).Children.Count==3,"RGB");
            Draw(w,Path.Combine(args[2],"page2.png"));
            tabs.SelectedIndex=2;
            Assert(Txt(w,"usbTemp").Contains("42.7")&&Txt(w,"usbVoltage").Contains("—"),"F4");
            Draw(w,Path.Combine(args[2],"page3.png"));
            tabs.SelectedIndex=0;
            Click(w,"reset");
            Assert(ui.writes==1&&Txt(w,"dialogHint").Contains("5700"),"reset click");
            var bar=(Slider)((Grid)((StackPanel)w.FindName("rows")).Children[0]).Children[1];
            bar.Value=70;tabs.SelectedIndex=1;
            Assert(opened.Get(IQ.Brightness).Mark==70,"slider commit while changing page");
            opened.SetRaw(IQ.WhiteBalance,4100);opened.SetAuto(IQ.WhiteBalance,true);
            Click(w,"lockLight");
            Assert(!opened.Get(IQ.WhiteBalance).Locked&&opened.Get(IQ.WhiteBalance).Raw==5700,"manual 5700 after auto");
            ui.gone=true;Click(w,"retry");
            Assert(ui.closed&&!Txt(w,"usbTemp").Contains("42.7")&&!Txt(w,"autoLive").Contains("5700")&&((StackPanel)w.FindName("rows")).Children.Count==0&&!((TabItem)tabs.Items[0]).IsEnabled,"clear stale temp");
            w.Close();app.Shutdown();
            Console.Error.WriteLine("PASS delivered DLL WPF control panel: 3 pages, 9 rows, 3 trims, auto, no implicit write, loss clears telemetry. No video graph.");
            return 0;
        }catch(Exception e){Console.Error.WriteLine(e);return 1;}
    }
}
