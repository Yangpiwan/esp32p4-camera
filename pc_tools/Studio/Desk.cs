// 经典独立窗口。菜单管理预览、属性、拍照和录像，界面不调用其他程序。
// 接收与显示分离。仅用户主动保存时写原始 JPEG 或 AVI，升级前释放视频图表。
using System;
using System.IO;
using System.Text;
using System.Globalization;
using System.Reflection;
using System.Linq;
using System.Diagnostics;
using System.Threading;
using System.Security.Cryptography;
using System.Windows;
using System.Windows.Media;
using System.Windows.Controls;
using System.Windows.Media.Imaging;
using System.Windows.Markup;
using System.Windows.Threading;
using System.Windows.Automation;
using Microsoft.Win32;
using System.Collections.Generic;
using System.Windows.Shapes;
using Path=System.IO.Path;
using Brush=System.Windows.Media.Brush;
[assembly:AssemblyTitle("SC2336 经典采集窗口")]
[assembly:AssemblyProduct("SC2336 Classic")]
[assembly:AssemblyVersion("2.4.3.0")]
internal partial class Desk {
    Window win;
    Lens lens;
    Window props;
    bool painting,busy,updatingPage,closing;
    static readonly string here=Path.GetDirectoryName(Assembly.GetExecutingAssembly().Location);
    static readonly string home=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"SC2336Classic");
    static readonly object sync=new object();
    readonly List<Slider> bars=new List<Slider>();
    readonly List<TextBox> nums=new List<TextBox>();
    readonly List<CheckBox> autos=new List<CheckBox>();
    readonly DispatcherTimer pulse=new DispatcherTimer(),send=new DispatcherTimer();
    readonly Stopwatch time=Stopwatch.StartNew();
    int pending=-1,wanted,epoch,submitted;
    long lastMeasure,firstLive,lastDecode,lastDraw,beginCount;
    int sentTotal;
    byte[] lastJpeg;
    // 默认直接显示相机 JPEG，新 ISP 版本的原图效果应先在此模式下检查。
    volatile bool filterGrid;
    BitmapSource lastSource,lastView;
    // 冻结时也能切换同一张图。屏幕外的原始 JPEG 始终保留。
    void SwitchGrid(){
        if(!filterGrid&&lastSource!=null&&lastView==null)
            lastView=new GridPreview().Render(lastSource);
        filterGrid=!filterGrid;
        MenuOf("gridFilter").IsChecked=filterGrid;
        Find<Image>("frame").Source=filterGrid?lastView:lastSource;
        Link(lens==null?"未连接":"相机已连接",lens!=null);
    }
    Thread decode;
    volatile bool pumping;
    int queued;
    T Find<T>(string name) where T:class{return (T)(win.FindName(name)??props.FindName(name));}
    Button B(string name){return Find<Button>(name);}
    TextBlock T(string name){return Find<TextBlock>(name);}
    static Brush Ink(string hex){var b=(SolidColorBrush)new BrushConverter().ConvertFromString(hex);b.Freeze();return b;}
    static void Log(string s){
#if CLASSIC_OFFLINE
        return;
#else
        try{lock(sync){Directory.CreateDirectory(home);File.AppendAllText(Path.Combine(home,"studio-"+DateTime.Now.ToString("yyyyMMdd")+".log"),
          DateTime.Now.ToString("HH:mm:ss.fff")+"  "+s+Environment.NewLine,Encoding.UTF8);}}catch(IOException){}catch(UnauthorizedAccessException){}
#endif
    }
    bool noticeError;
    void Notice(string s,bool error=false){
        noticeError=error;
        T("dialogHint").Text=s;T("dialogHint").ToolTip=s;
        T("dialogHint").Foreground=Ink(error?"#AA3726":"#385664");
        T("message").Text=s;T("message").ToolTip=s;
        T("message").Foreground=Ink(error?"#AA3726":"#446173");
        // 离线核对 EXE 时只构造窗口和目录，不往现场运行日志追加模拟提示。
        if(win.IsLoaded)Log(s);
    }
    void Link(string text,bool active){
        win.Title="AMCAP   ·   SC2336 经典版 2.4.3   ·   "+(filterGrid?"电脑抑制网纹（仅预览）":"相机原图（JPEG）")+"   —   "+text.TrimStart('●',' ');
    }
    static bool NativeOpen(){
        int me=Process.GetCurrentProcess().Id;
        foreach(var proc in Process.GetProcesses())using(proc){
            if(proc.Id!=me && proc.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase))return true;
        }
        return false;
    }
    [STAThread] static int Main(){
        try{
            bool fresh;
            using(var gate=new Mutex(true,@"Local\SC2336_ED6325_Desk",out fresh)){
                if(!fresh){MessageBox.Show("有一个 SC2336 工作窗口已打开。切换版本前请先关闭它。","SC2336 经典版");return 1;}
                var app=new Application{ShutdownMode=ShutdownMode.OnMainWindowClose};
                var d=new Desk();
                return app.Run(d.win);
            }
        }catch(Exception ex){Log(ex.ToString());MessageBox.Show(ex.GetBaseException().Message,"经典版启动失败");return 2;}
    }
    static Window Layout(string file){
        using(var s=Assembly.GetExecutingAssembly().GetManifestResourceStream(file))return (Window)XamlReader.Load(s);
    }
    Desk(){
        win=Layout("Studio.xaml");props=Layout("Properties.xaml");
        var work=SystemParameters.WorkArea;
        foreach(var w in new[]{win,props}){
            w.Width=Math.Min(work.Width-16,w.Width);w.Height=Math.Min(work.Height-12,w.Height);
        }
        SetupVoltage();SetupColor();SetupShortcuts();SetupCatalog();SetupMenus();SetupView();
        win.Loaded+=delegate{
            props.Owner=win;
#if !CLASSIC_UI_SDK
            // 可选的 SDK 窗口等宿主显式请求 Preview，避免打开示例时占用原版 AMCap 的视频。
            StartLive();
#endif
            pulse.Interval=TimeSpan.FromMilliseconds(400);pulse.Tick+=delegate{Tick();};pulse.Start();
        };
        win.Closing+=delegate(object s,System.ComponentModel.CancelEventArgs e){
            if(busy){e.Cancel=true;Notice("请待升级验证结束后再关闭窗口。",true);return;}
            Flush();closing=true;pulse.Stop();StopLive();
        };
        send.Interval=TimeSpan.FromMilliseconds(48);send.Tick+=delegate{Flush();};
        B("reset").Click+=delegate{RestoreScene();};
        B("powerHistory").Click+=delegate{ShowHistory(B("powerHistory"));};
        B("sheetHistory").SetBinding(UIElement.IsEnabledProperty,new System.Windows.Data.Binding("IsEnabled"){Source=B("powerHistory")});
        B("showLive").Click+=delegate{Page(false);};
        B("browse").Click+=delegate{PickFile();};
        B("refresh").Click+=delegate{Detect();};
        B("start").Click+=delegate{Update();};
        Idle();
    }
    void Idle(){
        Find<Image>("frame").Source=null;lastSource=lastView=null;
        T("empty").Text="Options → Preview   ·   连接相机";T("fps").Text="实收  —  FPS";
        B("reset").IsEnabled=false;
        T("autoLive").Text="连接相机并开始预览后，显示设备支持的九项参数。";
        Find<StackPanel>("rows").Children.Clear();bars.Clear();nums.Clear();autos.Clear();
        Find<StackPanel>("rows").IsEnabled=Find<WrapPanel>("shortcuts").IsEnabled=false;
        CloseProfile();Link("未连接",false);SyncMenu();
    }
    void StartLive(){
        if(lens!=null||busy||updatingPage)return;
        try{
            if(NativeOpen())throw new IOException("其他 AMCap 窗口已打开，请先退出再点击 Preview。");
            lens=new Lens();lens.Start();
            MakeDials();OpenProfile();PaintDials();
            Find<StackPanel>("rows").IsEnabled=Find<WrapPanel>("shortcuts").IsEnabled=true;
            Link("相机已连接",true);
            submitted=sentTotal=0;beginCount=0;lastMeasure=firstLive=lastDecode=lastDraw=time.ElapsedMilliseconds;
            grayBlockedJpeg=null;
            T("empty").Text="等待第一帧…";
            SyncMenu();Pump();
            if(profile!=null)Notice("F2  图像参数       F3  照相机控制       F4  电压和温度");
        }catch(Exception e){
            StopLive();T("empty").Text=e.Message;Notice(e.Message,true);
        }
    }
    void StopLive(){
        editing=null;CancelEdit();epoch++;pumping=false;FramePump.Wake.Set();frozen=false;StopMovie();
        if(decode!=null){decode.Join(1000);decode=null;}
        if(lens!=null){lens.Dispose();lens=null;}
        grayBlockedJpeg=lastJpeg=null;FramePump.Next();Idle();
    }
    // 解码线程最多排队一个显示任务。限制按会话检查，旧设备的末帧不能在重连接后显示。
    void Pump(){
        int mine=epoch;pumping=true;
        decode=new Thread(delegate(){
            var grid=new GridPreview();
            while(pumping&&mine==epoch){
                if(Interlocked.CompareExchange(ref queued,0,0)!=0){FramePump.Wake.WaitOne(100);continue;}
                var b=FramePump.Next();if(b==null){FramePump.Wake.WaitOne(100);continue;}
                try{
                    var im=new BitmapImage();
                    using(var s=new MemoryStream(b)){
                        im.BeginInit();im.StreamSource=s;im.CacheOption=BitmapCacheOption.OnLoad;
                        im.CreateOptions=BitmapCreateOptions.IgnoreColorProfile;im.EndInit();im.Freeze();
                    }
                    if(im.PixelWidth!=1920||im.PixelHeight!=1080)continue;
                    bool enabled=filterGrid;
                    BitmapSource cleaned=enabled?grid.Render(im):null;
                    Interlocked.Exchange(ref queued,1);
                    win.Dispatcher.BeginInvoke(DispatcherPriority.Render,new Action(delegate{
                        try{
                            if(mine==epoch&&pumping){
                                lastDecode=time.ElapsedMilliseconds;
                                if(frozen||enabled!=filterGrid)return;
                                lastDraw=lastDecode;grayBlockedJpeg=null;
                                lastSource=im;lastView=cleaned;
                                Find<Image>("frame").Source=enabled?cleaned:im;lastJpeg=b;submitted++;
                                if(!MenuOf("snap").IsEnabled){T("empty").Text="";SyncMenu();}
                            }
                        }finally{Interlocked.Exchange(ref queued,0);FramePump.Wake.Set();}
                    }));
                }catch(Exception e){Log("JPEG "+e.Message);Thread.Sleep(8);}
            }
        });decode.IsBackground=true;decode.SetApartmentState(ApartmentState.MTA);decode.Start();
    }
    void Tick(){
        if(lens==null||busy||closing)return;
        try{
            {
                string issue=lens.graph.PollError();
                if(!String.IsNullOrEmpty(issue))throw new IOException(issue);
                var rx=lens.graph.ReadReceiveCounters();
                if(time.ElapsedMilliseconds-firstLive>3200&&(rx.LastFrameAgeSeconds>2.2||time.ElapsedMilliseconds-lastDecode>2350))
                    throw new IOException("未收到可显示的新图像。请检查 J15 并重新预览。");
                if(time.ElapsedMilliseconds-lastDecode>650&&lastJpeg!=null){
                    frozen=false;Find<Image>("frame").Source=null;lastSource=lastView=null;lastJpeg=null;T("empty").Text="等待新画面";SyncMenu();
                }
                if(time.ElapsedMilliseconds-lastMeasure>=1950){
                    double elapsed=(time.ElapsedMilliseconds-lastMeasure)*.001;
                    // 同一计时起止点分别统计相机接收和 UI 提交。允许计数不同，不强制显示同值。
                    double measured=(rx.Frames-beginCount)/elapsed;
                    T("fps").Text=String.Format("实收 {0:0.0} FPS   ·   预览 {1:0.0} FPS",measured,submitted/elapsed);
                    sentTotal+=submitted;beginCount=rx.Frames;
                    Log(String.Format("RX {0} bad {1} maxGap {2:F1} ms sent {3} elapsedMs {4}  ",rx.Frames,rx.Rejected,rx.MaxInterFrameGapSeconds*1000,sentTotal,time.ElapsedMilliseconds-firstLive)+T("fps").Text);
                    submitted=0;lastMeasure=time.ElapsedMilliseconds;
                }
            }
            MonitorMovie();ExpireTemperature();PollProfile();
            if(pending<0&&!bars.Any(x=>x.IsMouseCaptureWithin)){
                for(int i=6;i<9;i++)lens.Read(lens.Items[i]);
                PaintDials();
            }
        }catch(Exception e){StopLive();T("empty").Text=e.Message;Notice(e.Message,true);}
    }
    void SaveFrame(){
        byte[] b=lastJpeg;if(b==null||(!frozen&&(time.ElapsedMilliseconds-lastDraw>500||Object.ReferenceEquals(b,grayBlockedJpeg)))){Notice("请等待新的实时画面。",true);return;}
        var d=new SaveFileDialog{FileName="SC2336_"+DateTime.Now.ToString("yyyyMMdd_HHmmss_fff")+".jpg",Filter="JPEG 原图|*.jpg",OverwritePrompt=true};
        if(d.ShowDialog(win)!=true)return;
        try{File.WriteAllBytes(d.FileName,b);Notice("原始 JPEG 已保存到 "+d.FileName);}
        catch(Exception e){Notice(e.Message,true);}
    }
}
