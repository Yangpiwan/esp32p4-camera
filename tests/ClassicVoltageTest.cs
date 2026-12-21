// 离线读取经典版实际 XAML，向 WinUSB 协议层注入带 CRC 的合成数据，不枚举任何设备。
// 测试时钟可跨越多个滚动窗口，不由 Windows 调度次数决定电压样本数。
using System;
using System.IO;
using System.Text;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Markup;
using System.Globalization;

sealed class SimulatedPower : ILink, IPreviewTransport {
    public long ElapsedMilliseconds;
    public uint Value=5000,Age,Temperature;
    public bool Online,Corrupt;
    public uint Stamp{get{return unchecked((uint)(0xfffff000u+ElapsedMilliseconds));}}
    public byte[] Query(uint op,uint at){
        if(op!=17||at!=0)throw new InvalidOperationException("Only read live supply.");
        var p=new byte[96];
        Action<int,uint> put=(k,v)=>Buffer.BlockCopy(BitConverter.GetBytes(v),0,p,k*4,4);
        put(0,0x31554353);put(1,17);put(2,0x32565750);put(6,0x31525750);
        put(7,Online?7u:1u);put(8,1);put(22,3076|Temperature);
        if(Online){put(14,Stamp);put(15,Value);put(16,65535);put(21,Age);}
        uint crc=0xffffffff;
        for(int i=0;i<92;i++){
            crc^=p[i];
            for(int k=0;k<8;k++)crc=(crc>>1)^((crc&1)!=0?0xedb88320u:0u);
        }
        put(23,~crc);
        if(Corrupt)p[24]^=1;
        return p;
    }
    public bool SetColor(byte[] b){throw new InvalidOperationException();}
    public byte[] Exchange(byte[] v){throw new InvalidOperationException();}
    public void Reconnect(){}
    public void Dispose(){}
}

internal partial class Desk {
    Window win,props;
    bool closing=false,updatingPage=false;
    string running="SIMULATED";
    Client profile;
    readonly SimulatedPower time=new SimulatedPower();
    T Find<T>(string s)where T:class{return (T)(props.FindName(s)??win.FindName(s));}
    TextBlock T(string s){return Find<TextBlock>(s);}
    Button B(string s){return Find<Button>(s);}
    static Brush Ink(string code){return (Brush)new BrushConverter().ConvertFromString(code);}
    void Notice(string msg,bool error=false){Console.WriteLine(msg);}
    void DisplaySave(uint f){}
    static void Require(bool ok,string msg){if(!ok)throw new InvalidDataException(msg);}
    void Click(string id){
        Require(B(id).IsEnabled,"Disabled "+id);
        B(id).RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
    }
    void Point(uint mv,int dt=250){
        time.Value=mv;time.ElapsedMilliseconds+=dt;ReadSupply(1024);
    }
    void Shot(string dest,string name){
        T("dialogHint").Text="离线模拟    ·    模拟电压与片温，未接相机";
        var root=(FrameworkElement)props.Content;
        var size=new Size(550,550);
        root.Measure(size);root.Arrange(new Rect(size));root.UpdateLayout();
        Require(Find<ScrollViewer>("usbSheet").ScrollableHeight<1,"Voltage form needs scrolling at default size.");
        var image=new RenderTargetBitmap(550,550,96,96,PixelFormats.Pbgra32);
        var backdrop=new DrawingVisual();
        using(var dc=backdrop.RenderOpen())dc.DrawRectangle(props.Background,null,new Rect(size));
        image.Render(backdrop);image.Render(root);
        var enc=new PngBitmapEncoder();enc.Frames.Add(BitmapFrame.Create(image));
        using(var f=File.Create(Path.Combine(dest,"sim-classic-"+name+".png")))enc.Save(f);
    }
    void Exercise(string dest){
        using(var f=File.OpenRead("pc_tools/Studio/Studio.xaml"))win=(Window)XamlReader.Load(f);
        using(var f=File.OpenRead("pc_tools/Studio/Properties.xaml"))props=(Window)XamlReader.Load(f);
        Find<TabControl>("tabs").SelectedIndex=2;
        B("sheetHistory").IsEnabled=false;
        B("sheetHistory").Visibility=Visibility.Visible;
        B("reset").Visibility=Visibility.Collapsed;
        profile=new Client(time);profile.Changed=delegate{};SetupVoltage();
        ReadSupply(1024);VoltagePage(true);
        Require(!B("usbStart").IsEnabled&&!B("usbExport").IsEnabled&&T("usbVoltage").Text=="— V","detached at start");
        // 即使没有 USB 分压板，片内测温也要独立显示。错误和旧协议不能保留旧值。
        Require(win.FindName("dieTemp")!=null && props.FindName("usbTemp")!=null,"missing temperature display");
        Require(T("dieTemp").Text.Contains("不支持"),"legacy firmware");
        time.Temperature=0xA11AB000;Point(5000);
        Require(T("dieTemp").Text.Contains("42.7")&&T("usbTemp").Text.Contains("42.7")&&
            T("usbVoltage").Text=="— V"&&!B("usbStart").IsEnabled,"on-chip without external ADC");
        Shot(dest,"idle");
        foreach(var pair in new[]{
            Tuple.Create(0xA1000000u,"无效"),Tuple.Create(0xA1FFF000u,"无效"),
            Tuple.Create(0xA10C8000u,"20.0"),Tuple.Create(0xA13E8000u,"100.0"),
            Tuple.Create(0xA13E9000u,"无效"),Tuple.Create(0xA2000000u,"失败"),
            Tuple.Create(0xA3000000u,"过期"),Tuple.Create(0xA4000000u,"启动"),
            Tuple.Create(0xA5000000u,"量程"),Tuple.Create(0xA6000000u,"无效"),
            Tuple.Create(0xA31AB000u,"无效"),Tuple.Create(0u,"不支持")}){
            time.Temperature=pair.Item1;Point(5000);
            Require(T("dieTemp").Text.Contains(pair.Item2)&&T("usbTemp").Text.Contains(pair.Item2),"temperature "+pair.Item2);
        }
        time.Temperature=0xA11AB000;Point(5000);time.Corrupt=true;Point(5000);
        Require(!T("dieTemp").Text.Contains("42.7")&&T("usbTemp").Text.Contains("中断"),"CRC must clear temperature");
        time.Corrupt=false;Point(5000);
        Require(T("dieTemp").Text.Contains("42.7"),"recovery");
        time.ElapsedMilliseconds+=2501;ExpireTemperature();
        Require(T("dieTemp").Text.Contains("过期")&&!T("usbTemp").Text.Contains("42.7"),"local timeout");
        Point(5000);
        ClearSupply();Require(!T("dieTemp").Text.Contains("42.7"),"disconnect");
        Console.WriteLine("PASS synthesized on-chip temperature with detached ADC, CRC fault/recovery, disconnect, range, stale, invalid and legacy");
        
        time.Online=true;VoltagePage(true);
        Point(4550);
        Require(voltageTick.IsEnabled&&B("usbExport").IsEnabled&&rollingVoltage.Count==1,"live start");
        Point(4550,0);
        Require(rollingVoltage.Count==1,"duplicate");
        for(int i=1;i<=240;i++)Point(i==180?5300u:5000u);
        Require(rollingVoltage.Span==750&&rollingVoltage.Count==241&&rollingVoltage.Events==2,"full window incl wrap");
        Point(5020);
        Require(rollingVoltage.Count==241&&rollingVoltage.Span==300&&rollingVoltage.Events==1,"expire oldest");
        for(int i=1;i<=240;i++)Point((uint)(5000+18*Math.Sin(i*.16)+6*Math.Cos(i*.37)));
        var r=rollingVoltage;
        Require(r.Samples.First().Ms==0&&r.Elapsed==60000&&r.Count==241&&!r.Complete&&r.Gaps==0&&r.Events==0,"shift timestamps");
        Require(r.Span<=50&&r.Span>35&&r.Csv().Contains("未做稳定性判定"),"current values only");
        Shot(dest,"live");
        File.WriteAllText(Path.Combine(dest,"sim-live.csv"),r.Csv(),new UTF8Encoding(true));
        Point(5010,500);
        Require(rollingVoltage.Gaps==1,"broken curve");
        Find<ComboBox>("usbPoint").SelectedIndex=1;
        Require(rollingVoltage==null&&!B("usbExport").IsEnabled,"clear on point change");
        Point(5000);
        Require(rollingVoltage.Count==1&&rollingVoltage.Csv().Contains("相机端"),"new point");
        Console.WriteLine("PASS live window, rollover, unique timestamps, peaks expired, gap, point label, CSV");
        Click("usbStart");
        Require(CheckingVoltage&&!B("usbExport").IsEnabled&&!Find<ComboBox>("usbPoint").IsEnabled,"fixed start");
        VoltagePage(false);Require(voltageTick.IsEnabled,"keep collecting off tab");
        for(int i=1;i<=240;i++)Point(i==189||i==194?4650u:5000u);
        Require(!voltageTick.IsEnabled&&voltage.Complete&&voltage.Outside==2&&voltage.Events==2&&!voltage.Stable,"two dips");
        VoltagePage(true);
        Require(B("usbResume").IsEnabled&&B("usbExport").IsEnabled&&T("usbMin").Text=="4.650 V","frozen controls");
        string frozen=voltage.Csv();
        Point(4800);
        Require(voltage.Csv()==frozen&&T("usbMin").Text=="4.650 V"&&T("usbVoltage").Text=="4.800 V","result independent of live");
        Shot(dest,"dip");Click("usbResume");
        Require(voltage==null&&T("usbMin").Text=="4.800 V","back to live");
        Point(5000);Click("usbStart");
        for(int i=1;i<=240;i++)Point(i==120?5100u:5000u);
        Require(voltage.Stable&&voltage.Count==241,"100mV inclusive");
        Click("usbStart");
        for(int i=1;i<=240;i++)if(i!=123)Point(5000,i==124?500:250);
        Require(!voltage.Complete&&voltage.Count==240&&voltage.Gaps==1,"missing");
        Click("usbStart");Click("usbStart");
        Require(!voltage.Complete&&voltage.Outcome.Contains("手动结束"),"manual stop");
        Console.WriteLine("PASS 60s off-tab, threshold, two dips, freeze and resume, missed point, manual abort");
        Click("usbStart");time.Age=501;Point(5000);
        Require(!CheckingVoltage&&T("supply").Text=="数据过期"&&T("usbVoltage").Text=="— V"&&!voltage.Stable,"age");
        time.Age=0;Point(5000);Click("usbStart");time.Corrupt=true;Point(5000);
        Require(!voltage.Complete&&T("supply").Text=="读取中断"&&B("usbExport").IsEnabled&&!B("usbStart").IsEnabled,"CRC fail partial");
        time.Corrupt=false;Point(5000);Click("usbResume");time.Online=false;Point(5000);
        Require(T("usbVoltage").Text=="— V"&&T("usbMin").Text=="—"&&!B("usbExport").IsEnabled&&rollingVoltage==null,"detach clears");
        VoltagePage(false);
        Require(!voltageTick.IsEnabled,"stop timer");
        Console.WriteLine("PASS stale, bad CRC, partial export, detached, timer cleanup");
    }
    [STAThread]static int Main(string[] args){
        try{
            var app=new Application();
            System.Threading.Thread.CurrentThread.CurrentCulture=CultureInfo.GetCultureInfo("zh-CN");
            new Desk().Exercise(args[0]);return 0;
        }catch(Exception e){Console.Error.WriteLine(e);return 1;}
    }
}
