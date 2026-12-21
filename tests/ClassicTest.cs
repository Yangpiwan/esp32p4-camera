// 模拟 DirectShow 回读。独立构造两个窗口，绝不触发 Loaded、USB 枚举、相机写入或影片捕获。
using System;
using System.Linq;
using System.IO;
using System.Reflection;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Controls;

// 由实际固件 ELF 在模拟温度输入下产生的 96 字节应答，不改写校验值。
sealed class DiePacket:ILink,IPreviewTransport {
    public byte[] packet;
    public byte[] Query(uint op,uint at){if(op!=17||at!=0)throw new Exception("unexpected request");return packet;}
    public byte[] Exchange(byte[] a){throw new Exception("unexpected bulk");}
    public void Reconnect(){throw new Exception("unexpected reconnect");}
    public bool SetColor(byte[] rgb){throw new Exception("unexpected write");}
    public void Dispose(){}
}

sealed class FakeCamera:ProcAmp,CameraControl{
    public int[] values={0,128,0,128,52,100,0,5700,0,128,-5};
    public int[] modes={2,2,2,2,2,2,2,2,2,2,1};
    public int sets;
    public int Set(int i,int value,int flags){values[i]=value;modes[i]=flags;sets++;return 0;}
    public int Get(int i,out int v,out int flags){v=values[i];flags=modes[i];return 0;}
    public int GetRange(int i,out int min,out int max,out int step,out int def,out int caps){throw new NotImplementedException();}
    int CameraControl.Set(int i,int v,int f){if(i!=4)throw new Exception();return Set(10,v,f);}
    int CameraControl.Get(int i,out int v,out int f){if(i!=4)throw new Exception();return Get(10,out v,out f);}
}
internal partial class Desk {
    static void Verify(bool ok,string issue){if(!ok)throw new Exception(issue);}
    static void Shot(Window w,string file,int width,int height){
        var root=(FrameworkElement)w.Content;
        root.Measure(new Size(width,height));root.Arrange(new Rect(0,0,width,height));root.UpdateLayout();
        var target=new RenderTargetBitmap(width,height,96,96,PixelFormats.Pbgra32);
        var bg=new DrawingVisual();
        using(var c=bg.RenderOpen())c.DrawRectangle(w.Background,null,new Rect(0,0,width,height));
        target.Render(bg);target.Render(root);
        var enc=new PngBitmapEncoder();enc.Frames.Add(BitmapFrame.Create(target));
        using(var f=File.Create(file))enc.Save(f);
    }
    // 从原始 JPEG 检查设备的灰卡工作流，测试不向设备提交任何参数。
    void GrayFixture(int red,int green,int blue,bool stripes=false){
        using(var b=new System.Drawing.Bitmap(1920,1080))
        using(var g=System.Drawing.Graphics.FromImage(b))
        using(var p=new System.Drawing.SolidBrush(System.Drawing.Color.FromArgb(red,green,blue)))
        using(var s=new MemoryStream()){
            g.Clear(System.Drawing.Color.Blue);
            g.FillRectangle(p,832,464,256,152);
            if(stripes)g.FillRectangle(System.Drawing.Brushes.Black,832,464,128,152);
            b.Save(s,System.Drawing.Imaging.ImageFormat.Jpeg);
            lastJpeg=s.ToArray();
        }
        lastDraw=time.ElapsedMilliseconds;submitted++;
        CheckGray();
    }
    void VerifyViewAndGray(string output,TabControl tab){
        var frame=Find<Image>("frame");
        var host=Find<Grid>("Live");
        Verify(B("reset").Visibility==Visibility.Collapsed&&B("fit").Visibility==Visibility.Visible,"F3 reset scope");
        Verify(host.ActualWidth>0&&host.ActualHeight>0,"valid viewport");
        foreach(int mark in new[]{0,25,49,50,51,95,100}){
            viewBars[0].Value=mark;viewBars[1].Value=72;viewBars[2].Value=22;
            foreach(int rot in new[]{50,62,75,90,0,100}){
                viewBars[3].Value=rot;
                var transforms=((TransformGroup)frame.RenderTransform).Children;
                Verify(viewBars.All(x=>x.IsEnabled)&&rangeX>0&&rangeY>0,"enabled "+mark+" "+rot);
                Verify(viewBars[1].Value==72&&viewBars[2].Value==22,"pan retained");
                Verify(((TranslateTransform)transforms[2]).X>0&&((TranslateTransform)transforms[2]).Y<0,"pan sign");
                Verify(Math.Abs(((RotateTransform)transforms[1]).Angle-(rot-50)*3.6)<.01,"rotation");
                Verify(Math.Abs(((ScaleTransform)transforms[0]).ScaleX-(mark<=50?.5+mark*.01:1+(mark-50)*.06))<.001,"scale");
            }
        }
        // 在不同宽高比下验证每一档缩放和旋转。极限平移后，最近的窗口点仍要落在图内。
        int combinations=0;
        foreach(double width in new[]{520.0,1000.0,2300.0}){
            const double height=720;
            for(int level=0;level<=100;level++){
                double z=level<=50?.5+level*.01:1+(level-50)*.06;
                double h=Math.Min(width*9/16,height)*z,w=h*16/9;
                for(int pos=0;pos<=100;pos++){
                    double rad=(pos-50)*Math.PI/50;
                    double c=Math.Abs(Math.Cos(rad)),s=Math.Abs(Math.Sin(rad));
                    var range=PanRange(width,height,w,h,c,s);
                    double x=Math.Max(0,range.X-width/2),y=Math.Max(0,range.Y-height/2);
                    Verify(range.X>0&&range.Y>0&&x*c+y*s<w*.5&&x*s+y*c<h*.5,"preview remains visible");
                    combinations++;
                }
            }
        }
        viewBars[0].Value=25;viewBars[3].Value=62;
        dragX=dragY=50;
        PanBy(new Vector(rangeX*.44,-rangeY*.56));
        Verify(viewBars[1].Value==72&&viewBars[2].Value==22,"drag axes when zoomed out");
        GrayFixture(128,128,128);
        Verify(T("sampleText").Text.Contains("R 128")&&T("sampleText").Text.Contains("B 128"),"original gray ROI");
        // 用有意不同的显示图验证取样来自相机 JPEG，不会读取画面滤镜的结果。
        string grayBefore=T("sampleText").Text;
        byte[] untouched=(byte[])lastJpeg.Clone();
        lastSource=BitmapFrame.Create(new MemoryStream(lastJpeg),BitmapCreateOptions.IgnoreColorProfile,BitmapCacheOption.OnLoad);
        lastView=BitmapSource.Create(1920,1080,96,96,PixelFormats.Bgr24,null,new byte[1920*1080*3],5760);
        MenuOf("gridFilter").RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
        CheckGray();
        Verify(filterGrid&&MenuOf("gridFilter").IsChecked&&win.Title.Contains("仅预览")&&
            Object.ReferenceEquals(frame.Source,lastView)&&grayBefore==T("sampleText").Text&&untouched.SequenceEqual(lastJpeg),
            "gray card must use original JPEG while filter enabled");
        MenuOf("gridFilter").RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
        Verify(!filterGrid&&Object.ReferenceEquals(frame.Source,lastSource),"restore original camera image");
        Console.WriteLine("PASS gray card independent of display data and G toggle");
        T("dialogHint").Text="离线模拟   ·   取景和灰卡检查";
        Shot(props,Path.Combine(output,"view-small.png"),550,550);
        // 用与读取相同的 JPEG 校验屏幕取样框的位置。无相机、无窗口、无交互点击。
        using(var ms=new MemoryStream(lastJpeg)){
            var im=new BitmapImage();im.BeginInit();im.StreamSource=ms;im.CacheOption=BitmapCacheOption.OnLoad;im.EndInit();
            frame.Source=im;
        }
        T("empty").Text="";T("message").Text="模拟图像   ·   缩小、平移与旋转后的灰卡取样框";
        // 调整大小会按真实悬停状态隐藏框。先完成布局，再模拟悬停并测量两个尺寸。
        foreach(int width in new[]{660,1050}){
            int height=width==660?400:609;
            var root=(FrameworkElement)win.Content;
            root.Measure(new Size(width,height));root.Arrange(new Rect(0,0,width,height));root.UpdateLayout();
            var region=Find<Border>("grayRegion");region.Visibility=Visibility.Visible;
            Shot(win,Path.Combine(output,width==660?"gray-small.png":"gray-region.png"),width,height);
            var from=frame.TranslatePoint(new Point(frame.ActualWidth*.45,frame.ActualHeight*.45),host);
            var to=region.TranslatePoint(new Point(0,0),host);
            Verify(region.IsVisible||region.Visibility==Visibility.Visible,"frame hidden during layout");
            Verify((from-to).Length<2,"gray bounds follow original image "+width+" "+(from-to).Length);
        }
        viewBars[0].Value=100;viewBars[1].Value=100;viewBars[2].Value=100;
        GrayFixture(128,128,128);
        Verify(!grayInView&&T("sampleText").Text.Contains("画面复位"),"offscreen ROI");
        Console.WriteLine("PASS synthetic drag and rotated ROI alignment, offscreen check, "+combinations+" pan limits across three aspect ratios");
        B("fit").RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
        Verify(viewBars.All(x=>x.Value==50)&&frame.RenderTransform.Value.IsIdentity,"fit resets only view");
        GrayFixture(144,122,112);Verify(T("sampleText").Text.Contains("红"),"red tint");
        GrayFixture(255,255,255);Verify(T("sampleText").Text.Contains("曝光"),"white clipping");
        GrayFixture(20,20,20);Verify(T("sampleText").Text.Contains("暗"),"too dark");
        GrayFixture(160,160,160,true);Verify(T("sampleText").Text.Contains("不均"),"stripes");
        frozen=true;CheckGray();Verify(T("sampleText").Text.Contains("冻结"),"stale frozen preview");
        MenuOf("freeze").RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));CheckGray();
        Verify(!frozen&&T("sampleText").Text.Contains("等待"),"after unfreeze must wait for new frame");
        int oldCount=submitted;
        submitted=0;CheckGray();
        Verify(T("sampleText").Text.Contains("等待"),"FPS reset must not release previous JPEG");
        submitted=oldCount-1;GrayFixture(128,128,128);
        Verify(T("sampleText").Text.Contains("R 128"),"same FPS count but fresh JPEG");
        Edited();submitted=0;CheckGray();
        Verify(T("sampleText").Text.Contains("等待"),"FPS reset after edit");
        lastJpeg=(byte[])lastJpeg.Clone();
        submitted++;lastDraw=time.ElapsedMilliseconds-550;CheckGray();Verify(T("sampleText").Text.Contains("等待"),"stale");
        lens.Items[2].Raw=0;GrayFixture(128,128,128);Verify(T("sampleText").Text.Contains("颜色"),"monochrome blocked");lens.Items[2].Raw=128;
        tab.SelectedIndex=0;Verify(B("reset").Visibility==Visibility.Visible,"F2 restore");
        tab.SelectedIndex=2;Verify(B("reset").Visibility==Visibility.Collapsed&&B("sheetHistory").Visibility==Visibility.Visible,"F4 history");
        Console.WriteLine("PASS offline F3: 42 zoom/angle combinations, pan in both axes, scope of all three tabs, reset to identity. Synthetic JPEG center ROI, cast, clipping, dark, uneven, freeze, stale and mono");
    }
    void Offline(string output){
        var tab=Find<TabControl>("tabs");
        Verify(tab.Items.Count==3&&Find<Menu>("mainMenu").Items.Count==6,"tabs or menu");
        Verify(!filterGrid&&!MenuOf("gridFilter").IsChecked&&win.Title.Contains("相机原图"),"original preview on startup");
        Verify(win.FindName("native")==null&&B("usbStart").IsEnabled==false,"no companion or stale value");
        hasProfile=true;
        var wire=new DiePacket();
        profile=new Client(wire);
        foreach(string name in new[]{"starting","error","stale","outside","live"}){
            wire.packet=File.ReadAllBytes(Path.Combine(output,"elf","temp_"+name+".bin"));
            ReadSupply(1024);
            string value=T("dieTemp").Text;
            string desired=name=="starting"?"启动中":name=="error"?"读取失败":name=="stale"?"过期":name=="outside"?"超量程":42.7.ToString("F1")+" °C";
            Verify(value.Contains(desired)&&value==T("usbTemp").Text&&T("supply").Text.Contains("未接检测板"),name+" "+value+" "+T("supply").Text);
            Verify((profile.SupplyFlags&4095)==0xf67,"legacy fields");
            Console.WriteLine("PASS ELF to desktop "+name+" "+value);
        }
        T("message").Text="离线模拟 · 片温来自模拟信号，未打开相机";
        T("scene").Text=SceneLabel("sc2336-j15-v1.7.3-dental");T("fps").Text="实收 30.0 FPS · 预览 30.0 FPS";
        T("empty").Text="离线模拟 · 未打开相机";
        Shot(win,Path.Combine(output,"main.png"),1050,609);
        Shot(win,Path.Combine(output,"compact.png"),660,400);
        wire.packet[90]^=1;ReadSupply(1024);
        Verify(T("dieTemp").Text.Contains("中断"),"temperature CRC");
        CloseProfile();
        lens=new Lens();
        var fake=new FakeCamera();
        foreach(string fld in new[]{"proc","camera"})typeof(Lens).GetField(fld,BindingFlags.NonPublic|BindingFlags.Instance).SetValue(lens,fake);
        int[] lower={-128,0,0,0,-18000,1,2600,-11,0};
        int[] upper={127,255,255,255,18000,500,10000,-5,192};
        int[] steps={1,1,1,1,100,1,100,1,1};
        int[] def={0,128,128,52,0,100,5700,-6,0};
        int checkedSteps=0;
        for(int i=0;i<9;i++){
            var d=lens.Items[i];d.Min=lower[i];d.Max=upper[i];d.Step=steps[i];d.Default=def[i];d.Caps=i==6||i==7?3:2;lens.Read(d);
            double last=-1;
            for(int v=d.Min;v<=d.Max;v+=d.Step){
                Verify(d.Position(v)>last&&d.FromMark(d.Position(v))==v,d.Label+" "+v);
                last=d.Position(v);checkedSteps++;
            }
            for(int j=0;j<=100;j++)Verify(d.FromMark(j)>=d.Min&&d.FromMark(j)<=d.Max&&(d.FromMark(j)-d.Min)%d.Step==0,d.Label);
        }
        running=Build50+"dental";
        MakeDials();PaintDials();
        Verify(fake.sets==0,"opening must not overwrite settings");
        Verify(bars.All(v=>v.Value==50)&&nums.All(n=>n.Text=="50"),"neutral");
        Verify(!bars[7].IsEnabled&&!bars[8].IsEnabled&&T("autoLive").Text.Contains("128"),"auto");
        Find<StackPanel>("rows").IsEnabled=Find<WrapPanel>("shortcuts").IsEnabled=true;
        T("frequency").Text="电力线频率    "+HzLabel(running);B("changeHz").IsEnabled=true;B("reset").IsEnabled=true;
        T("dialogHint").Text="离线模拟   ·   口内默认值";
        Shot(props,Path.Combine(output,"controls.png"),550,550);
        var point=bars[0].TranslatePoint(new Point(bars[0].ActualWidth/2,0),props.Content as UIElement);
        Verify(point.X>100,"layout");
        foreach(var b in bars)Verify(Math.Abs(b.TranslatePoint(new Point(b.ActualWidth/2,0),props.Content as UIElement).X-point.X)<1,"alignment");
        SetMark(3,100);Verify(fake.values[4]==255,"sharpness max");
        SetMark(3,50);Verify(fake.values[4]==52,"sharpness neutral");
        SetMark(5,50);Verify(fake.values[5]==100,"gamma neutral");
        SetMark(6,50);Verify(fake.values[7]==5700,"WB neutral");
        var color=Find<CheckBox>("useColor");var shadow=Find<CheckBox>("shadow");
        color.IsChecked=false;color.RaiseEvent(new RoutedEventArgs(CheckBox.ClickEvent));Verify(fake.values[3]==0,"mono");
        color.IsChecked=true;color.RaiseEvent(new RoutedEventArgs(CheckBox.ClickEvent));Verify(fake.values[3]==128,"restore saturation");
        shadow.IsChecked=true;shadow.RaiseEvent(new RoutedEventArgs(CheckBox.ClickEvent));Verify(fake.values[5]==120,"backlight");
        shadow.IsChecked=false;shadow.RaiseEvent(new RoutedEventArgs(CheckBox.ClickEvent));Verify(fake.values[5]==100,"restore gamma");
        autos[7].IsChecked=false;autos[7].RaiseEvent(new RoutedEventArgs(CheckBox.ClickEvent));
        Verify(bars[7].IsEnabled&&bars[8].IsEnabled&&lens.Items[8].Raw==128,"manual");
        SetMark(8,0);Verify(fake.values[9]==0,"gain low");
        SetMark(8,100);Verify(fake.values[9]==192,"gain high");
        RestoreScene();Verify(bars.All(b=>b.Value==50),"restore defaults");
        fake.values[4]=78;lens.Read(lens.Items[3]);PaintDials();
        Verify(bars[3].Value!=50&&nums[3].Text!="50","remember");
        int count=fake.sets;
        hasProfile=true;Find<StackPanel>("channels").IsEnabled=Find<WrapPanel>("rgbTools").IsEnabled=true;
        PaintChannels();
        T("sampleText").Text=GrayHelp;
        T("dialogHint").Text="离线模拟   ·   取景和校色";
        Find<StackPanel>("viewBars").IsEnabled=true;
        tab.SelectedIndex=1;
        Shot(props,Path.Combine(output,"view.png"),550,550);
        viewBars[0].Value=95;viewBars[1].Value=73;viewBars[3].Value=75;
        Verify(((TransformGroup)Find<Image>("frame").RenderTransform).Children.Count==3&&rangeX>0,"preview");
        ResetView();VerifyViewAndGray(output,tab);Verify(fake.sets==count,"view must not write camera");
        tab.SelectedIndex=2;
        T("dialogHint").Text="离线模拟   ·   无检测板";
        VoltagePage(true);Shot(props,Path.Combine(output,"empty.png"),550,550);
        VoltagePage(false);
        Console.WriteLine("PASS offline UI: 6 menus, 3 tabs, 9 centered, "+checkedSteps+" control levels, retained nondefault, mono, gamma, AE, gain, RGB, preview transform, no hardware");
        Find<Grid>("Live").Visibility=Visibility.Collapsed;Find<Border>("Upgrade").Visibility=Visibility.Visible;
        foreach(int hz in new[]{0,1})foreach(int i in new[]{0,1,2,3}){
            string ver=(hz==0?Build50:Build60)+SceneIds[i];PrepareCatalog(ver);
            Verify(image!=null&&selected==ver&&Sha(image)==SceneDigest(ver),"firmware "+ver+" "+T("message").Text);
            Console.WriteLine("PASS offline image: "+selected+" "+Sha(image));
        }
        const string testId="sc2336-j15-v1.7.2-dental";
        PrepareCatalog(testId);
        Verify(image!=null && selected==testId && Sha(image)==SceneDigest(testId),"new thermal image");
        Verify(HzLabel(testId).StartsWith("50")&&!Find<ComboBox>("selectHz").IsEnabled,"thermal 50 Hz");
        PrepareCatalog(Build60+"dental");
        Verify(Find<ComboBox>("selectHz").IsEnabled && selected==Build60+"dental","return to old 60 Hz");
        Find<ComboBox>("catalog").SelectedIndex=0;
        SelectImage(Path.GetFullPath(Path.Combine(output,"..","01_Firmware","05_220D_Temperature_v1.7.2.bin")),null);
        Verify(selected==testId && !Find<ComboBox>("selectHz").IsEnabled && Find<ComboBox>("selectHz").SelectedIndex==0 &&
            T("freqHelp").Text.Contains("50 Hz"),"manual 50 Hz after 60 Hz");
        Console.WriteLine("PASS thermal image "+Sha(image)+" and legacy 60 Hz selection");
        const string isp="sc2336-j15-v1.7.3-dental";
        SelectImage(Path.Combine(FirmwareDirectory(),ThermalFile),isp);
        Verify(image==null&&!B("start").IsEnabled,"wrong firmware version must be rejected");
        Console.WriteLine("PASS cannot substitute thermal image for ISP image");
        PrepareCatalog(Build60+"detail");
        Find<ComboBox>("catalog").SelectedIndex=6;
        Verify(image!=null&&selected==isp&&SceneLabel(isp).Contains("ISP")&&Sha(image)==SceneDigest(isp),"ISP catalog after 60 Hz");
        Verify(!Find<ComboBox>("selectHz").IsEnabled&&Find<ComboBox>("selectHz").SelectedIndex==0,"ISP fixed to 50 Hz");
        PrepareCatalog(isp);
        Verify(selected==isp&&image!=null&&HzLabel(isp).StartsWith("50"),"active camera version recovery");
        Verify(!filterGrid&&!MenuOf("gridFilter").IsChecked,"catalog must not enable the preview filter");
        Console.WriteLine("PASS ISP image "+Sha(image)+" and original preview");
        // SDK 两个频率共享场景项，先检查从旧版固定频率跳转后能否改频率。
        var hzChoice=Find<ComboBox>("selectHz");
        var scenes=Find<ComboBox>("catalog");
        scenes.SelectedIndex=7;
        Verify(image!=null&&selected==Sdk50Id&&hzChoice.IsEnabled&&hzChoice.SelectedIndex==0,"SDK 50 Hz after ISP");
        hzChoice.SelectedIndex=1;
        Verify(image!=null&&selected==Sdk60Id&&Sha(image)==Sdk60Hash,"SDK 60 Hz switch");
        foreach(string id in new[]{Sdk50Id,Sdk60Id}){
            bool sixty=id==Sdk60Id;
            PrepareCatalog(id);
            Verify(scenes.SelectedIndex==7&&selected==id&&image!=null&&Sha(image)==SceneDigest(id),"SDK firmware "+id);
            Verify(hzChoice.IsEnabled&&hzChoice.SelectedIndex==(sixty?1:0)&&HzLabel(id).StartsWith(sixty?"60":"50"),"SDK frequency "+id);
            scenes.SelectedIndex=0;
            SelectImage(Path.Combine(FirmwareDirectory(),sixty?Sdk60File:Sdk50File),null);
            Verify(image!=null&&selected==id&&!hzChoice.IsEnabled&&hzChoice.SelectedIndex==(sixty?1:0),"manual SDK image "+id);
            Console.WriteLine("PASS SDK catalog and manual selection "+id+" "+Sha(image));
        }
        SelectImage(Path.Combine(FirmwareDirectory(),Sdk50File),Sdk60Id);
        Verify(image==null&&!B("start").IsEnabled,"SDK frequency mismatch is rejected");
        PrepareCatalog(isp);
        Verify(image!=null&&selected==isp&&!hzChoice.IsEnabled&&hzChoice.SelectedIndex==0,"fixed ISP 50 Hz after SDK 60 Hz");
        T("message").Text="离线界面检查 · 未打开相机";
        Idle();T("current").Text="离线模拟 · 选择固件";T("device").Text="未执行升级";
        Shot(win,Path.Combine(output,"upgrade.png"),1050,609);
    }
    [STAThread] public static int Check(string folder){
        try{var app=new Application();new Desk().Offline(folder);return 0;}catch(Exception e){Console.WriteLine(e);return 1;}
    }
}
class ClassicTest {
    [STAThread] public static int Main(string[] args){return Desk.Check(args[0]);}
}
