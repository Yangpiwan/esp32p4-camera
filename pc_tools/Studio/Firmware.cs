// 升级和视频同属 J15。检查镜像后在工作线程发送，只有新固件、视频和控制都通过才显示完成。
// HEAD 和 SHA 只用于识别及完整性检查，实验室版本没有签名认证。
using System;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Threading;
using System.Security.Cryptography;
using Microsoft.Win32;
using System.Diagnostics;
internal partial class Desk {
    string active,selected;
    byte[] image;
    bool checking;
    static string Sha(byte[] b){using(var hash=SHA256.Create())return BitConverter.ToString(hash.ComputeHash(b)).Replace("-","");}
    static string Slot(byte[] status){
        switch((Client.FlagsOf(status)>>8)&3){case 1:return "出厂区";case 2:return "应用区 A";case 3:return "应用区 B";default:return "设备已连接";}
    }
    // 宿主可以预选已知版本，检测设备后仍由用户决定是否继续。
    void Page(bool update,string preferredVersion=null){
        if(busy||checking)return;
        if(update==updatingPage){if(!update&&lens==null)StartLive();return;}
        if(update && voltage!=null && voltage.Running){Notice("请先结束供电测试，再切换固件。",true);return;}
        if(update && FramePump.recorder!=null){Notice("请先停止录像再切换固件。",true);return;}
        string was=running;
        if(update)HideSheet();
        Flush();updatingPage=update;
        Find<Grid>("Live").Visibility=update?Visibility.Collapsed:Visibility.Visible;
        Find<Border>("Upgrade").Visibility=update?Visibility.Visible:Visibility.Collapsed;
        Find<Menu>("mainMenu").IsEnabled=!update;
        B("openFilter").IsEnabled=B("openSupply").IsEnabled=!update;
        if(update){
            StopLive();Report(0,"准备检查设备");
            PrepareCatalog(preferredVersion??was);
            Detect();
        }else StartLive();
    }
    void Report(int progress,string phase){
        T("phase").Text=phase;T("percent").Text=progress+"%";Find<ProgressBar>("progress").Value=progress;
    }
    void Buttons(){
        bool open=!busy&&!checking;
        foreach(string name in new[]{"showLive","browse","refresh"})B(name).IsEnabled=open;
        Find<ComboBox>("selectHz").IsEnabled=open&&!Fixed50Hz&&!(image!=null&&Find<ComboBox>("catalog").SelectedIndex==0);
        Find<ComboBox>("catalog").IsEnabled=open;
        B("start").IsEnabled=open&&image!=null&&active!=null&&selected!=active;
    }
    void Dispatch(Action a){if(!closing)win.Dispatcher.BeginInvoke(a);}
    void Detect(){
        if(checking||busy)return;
        active=null;checking=true;Buttons();
        Link("正在检查",false);
        T("current").Text="正在读取版本…";T("device").Text="请保持 J15 连接";
        ThreadPool.QueueUserWorkItem(delegate{
            try{
                using(var wire=new WindowsLink(true)){
                    var st=new Client(wire).Status();string ver=Client.VersionOf(st);
                    if(!ver.StartsWith("sc2336-j15-"))throw new IOException("设备版本不匹配");
                    bool ready=Client.StateOf(st)==0;
                    Dispatch(delegate{
                        active=ready?ver:null;
                        T("current").Text="当前版本   "+ver;
                        T("device").Text="USB 2.0 High-Speed    /    "+Slot(st)+"    /    ED6325";
                        Link("●   USB 高速",true);
                        T("detail").Text=!ready?"设备处于试运行或正在更新。请等它完成或回退，再重新检测。":NativeOpen()?"请退出 AMCap 预览窗口，再开始升级。保留当前面板和数据线。":"写入备用区后将自动重启，检查图像和控制后确认版本。";
                        Notice(ready?"设备已识别，请仅使用来源可信的本机型应用固件。":"请等待设备重启。",!ready);
                    });
                }
            }catch(Exception ex){Dispatch(delegate{
                T("current").Text="未连接升级接口";T("device").Text="请确认 J15 高速数据线和配套固件";
                T("detail").Text="请检查 USB 连接并点击「重新检测」。原厂布局需要先由研发部署升级功能。";Link("未连接",false);Notice(ex.Message,true);
            });}
            finally{Dispatch(delegate{checking=false;Buttons();});}
        });
    }
    void PickFile(){
        if(busy||checking)return;
        var dlg=new OpenFileDialog{Title="选择 SC2336 单口应用固件",Filter="SC2336 应用固件 (*.bin)|*.bin",CheckFileExists=true};
        if(dlg.ShowDialog(win)!=true)return;
        Find<ComboBox>("catalog").SelectedIndex=0;
        SelectImage(dlg.FileName,null);
    }
    void SelectImage(string path,string expected){
        image=null;selected=null;
        try{
            var file=new FileInfo(path);
            if(file.Length>0x1e0000||file.Length<320)throw new IOException("文件长度不符合 P4 应用分区要求");
            byte[] data=File.ReadAllBytes(file.FullName);selected=Client.ImageName(data);
            if((expected!=null && selected!=expected) || (KnownScene(selected) && Sha(data)!=SceneDigest(selected)))
                throw new IOException("该场景的版本或校验值与配套清单不一致。");
            // 手选文件由镜像版本决定频率，不沿用上一次目录选择的 60 Hz 提示。
            if(expected==null){
                preparing=true;
                try{Find<ComboBox>("selectHz").SelectedIndex=KnownScene(selected)?(Uses60Hz(selected)?1:0):-1;}
                finally{preparing=false;}
                T("freqHelp").Text="手动选择文件 · "+HzLabel(selected)+"。要切换频率请重新选择场景。";
            }
            image=data;T("package").Text=SceneLabel(selected)+"    ·    "+selected+"    ·    "+file.Length.ToString("N0")+" B";
            string digest=Sha(data);T("hash").Text="SHA-256    "+digest.Substring(0,16)+" … "+digest.Substring(52)+"    完整性通过";T("hash").ToolTip=digest;
            Report(0,active==selected?"相机已运行该版本，请选择其他版本":"文件检查通过");
            Notice("完整性检查无法证明来源。请核对版本和 SHA-256。");
        }catch(Exception e){
            T("package").Text="请核对配套文件，或用「选择文件」手动打开 .bin";T("hash").Text="只接受本工程 P4 APP，不能使用整片备份或其他型号文件。";T("hash").ToolTip=null;
            Report(0,"已阻止写入");Notice(e.Message,true);
        }
        Buttons();
    }
    void Update(){
        if(busy||checking||image==null||active==null||active==selected)return;
        if(NativeOpen()){T("detail").Text="请先关闭 AMCap 预览窗口，保留本面板，然后点击「开始升级」。";Notice("AMCap 正在运行，未开始写入。",true);return;}
        string msg=(selected.Contains("f60-")?"60 Hz 工程版已经离线验证，仍需上板检查防闪烁效果。\n":"")+"设备 SC2336-ED6325\n"+SceneLabel(active)+"   →   "+SceneLabel(selected)+"\n"+active+"   →   "+selected+"\n\n完成后自动重启。请确认文件可信并保持供电。是否继续？";
        if(MessageBox.Show(win,msg,"确认升级",MessageBoxButton.YesNo,MessageBoxImage.Question,MessageBoxResult.No)!=MessageBoxResult.Yes)return;
        // 等待确认期间用户可能重新打开原版 AMCap。
        if(NativeOpen()){Notice("AMCap 已重新打开，未开始写入。请先关闭预览。",true);return;}
        busy=true;Buttons();Report(1,"检查当前版本");
        T("detail").Text="设备自动重启时会短暂离线。重新出图并确认参数之前，请不要拔线。";
        Notice("升级进行中，请勿断电或关闭程序。");string old=active;byte[] data=image;
        Thread t=new Thread(delegate(){
            var sw=Stopwatch.StartNew();
            try{
                Thread.Sleep(900);
                using(var wire=new WindowsLink()){
                    var c=new Client(wire);
                    byte[] st=c.Status();
                    if(Client.VersionOf(st)!=old || Client.StateOf(st)!=0)throw new IOException("设备状态已变化，请重新检测");
                    int last=-1;
                    c.Changed=delegate(int n,string s){if(n==last)return;last=n;Log(n+"% "+s);Dispatch(delegate{Report(n,s);});};
                    c.Update(data,delegate{return Lens.Inspect(Log);});
                    var after=c.Status();
                    if(Client.VersionOf(after)!=selected||Client.StateOf(after)!=0)throw new IOException("请核对重启后的版本");
                    Log("COMMIT "+selected+" "+Slot(after)+" in "+sw.ElapsedMilliseconds+"ms");
                    Dispatch(delegate{
                        active=selected;T("current").Text="当前版本   "+active;T("device").Text="USB 2.0 High-Speed    /    "+Slot(after)+"    /    ED6325";
                        Report(100,"升级完成");T("detail").Text="新版本已确认。已收到 1920 × 1080 图像并读取九项参数，点击「返回预览」继续使用。";
                        Notice("固件升级完成，设备已重新连接。");Link("●   已验证",true);
                    });
                }
            }catch(Exception ex){
                Log(ex.ToString());
                string recovered=null;
                for(int i=0;i<8;i++){
                    Thread.Sleep(1000);
                    try{using(var link=new WindowsLink(true)){
                        var s=new Client(link).Status();
                        if(Client.StateOf(s)==0){recovered=Client.VersionOf(s);break;}
                    }}catch(Exception){}
                }
                Dispatch(delegate{
                    active=recovered;Link(recovered==null?"请重新检测":"已重新连接",recovered!=null);
                    T("current").Text=recovered==null?"等待核实当前版本":"当前版本   "+recovered;
                    T("device").Text="SC2336-ED6325    /    J15";T("phase").Text=recovered==old?"升级未完成，当前仍为原版本":"未能完整确认升级结果";
                    T("detail").Text=recovered==null?"保持供电，至少等待 120 秒后重新检测。请勿连续重复写入。":"请先核实当前版本和预览，再决定是否重试。";
                    Notice(ex.Message,true);
                });
            }finally{Dispatch(delegate{busy=false;Buttons();});}
        });t.SetApartmentState(ApartmentState.STA);t.Start();
    }
}
