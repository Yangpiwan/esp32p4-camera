// 经典菜单沿用 AMCap 的六组入口。窗口仅绑定本项目的 UVC 摄像头。
// 属性为非模态窗口，不重开视频图表。录像由独立写盘线程持有原图。
using System;
using System.Windows;
using System.IO;
using System.Windows.Controls;
using System.Windows.Input;
using System.Threading;
using Microsoft.Win32;

internal partial class Desk {
    bool frozen;
    string moviePath;
    MenuItem MenuOf(string name){return Find<MenuItem>(name);}
    void OnMenu(string name,Action run){MenuOf(name).Click+=delegate{run();};}
    void Intro(string head,string text){MessageBox.Show(win,text,head,MessageBoxButton.OK,MessageBoxImage.Information);}
    void HideSheet(){
        Flush();VoltagePage(false);props.Hide();
    }
    void ShowSheet(int page){
        if(updatingPage||busy||closing)return;
        Find<TabControl>("tabs").SelectedIndex=page;
        if(!props.IsVisible){props.Show();VoltagePage(page==2);}
        if(lens==null)T("dialogHint").Text="未连接相机，请先启动 Preview。";
        props.Activate();
    }
    void SetupMenus(){
        props.Closing+=delegate(object s,System.ComponentModel.CancelEventArgs e){if(!closing){e.Cancel=true;HideSheet();}};
        var tabs=Find<TabControl>("tabs");
        tabs.SelectionChanged+=delegate(object sender,SelectionChangedEventArgs e){
            if(e.OriginalSource!=tabs)return;
            B("reset").Visibility=tabs.SelectedIndex==0?Visibility.Visible:Visibility.Collapsed;
            // 不把上一个标签页残留的复位成功提示带到取景页；设备错误仍然可见。
            var hint=T("dialogHint");var status=T("message");
            bool explain=tabs.SelectedIndex==1&&lens!=null&&hasProfile&&!noticeError;
            hint.Text=explain?"画面复位仅重置取景，RGB 归中仅重置三色增益。":status.Text;
            hint.ToolTip=explain?null:status.ToolTip;
            hint.Foreground=explain?Ink("#385664"):status.Foreground;
            B("sheetHistory").Visibility=tabs.SelectedIndex==2?Visibility.Visible:Visibility.Collapsed;
            if(!props.IsVisible)return;
            Flush();VoltagePage(tabs.SelectedIndex==2);
        };
        props.PreviewKeyDown+=delegate(object s,KeyEventArgs e){
            if(e.Key==Key.Escape&&editing==null){e.Handled=true;HideSheet();}
        };
        B("done").Click+=delegate{HideSheet();};
        B("sheetHistory").Click+=delegate{ShowHistory(B("sheetHistory"));};
        B("openFilter").Click+=delegate{ShowSheet(0);};
        B("openSupply").Click+=delegate{ShowSheet(2);};
        B("changeHz").Click+=delegate{Page(true);};
        OnMenu("filter",()=>ShowSheet(0));OnMenu("view",()=>ShowSheet(1));
        OnMenu("supplyTab",()=>ShowSheet(2));OnMenu("showUpgrade",()=>Page(true));
        OnMenu("camera",delegate{if(lens==null)StartLive();else ShowSheet(0);});
        OnMenu("identity",delegate{Intro("设备信息",T("scene").Text+"\n"+(running??"未连接配套固件")+"\n"+T("saved").Text+"\n"+T("frequency").Text);});
        OnMenu("pin",delegate{Intro("Video Capture Pin","P4 Function EV · SC2336\n\nMJPEG　1920 × 1080　30 FPS\n当前固件仅提供这一种视频格式。\n"+T("fps").Text);});
        OnMenu("onOff",delegate{
            if(lens==null)StartLive();
            else{Flush();StopLive();Notice("预览已停止，相机已释放。");}
        });
        OnMenu("exit",win.Close);
        OnMenu("gridFilter",SwitchGrid);
        OnMenu("record",StartMovie);OnMenu("fileMovie",StartMovie);
        OnMenu("stopRecord",StopMovie);
        OnMenu("snap",SaveFrame);OnMenu("filePhoto",SaveFrame);
        OnMenu("freeze",delegate{if(lastJpeg!=null){frozen=!frozen;
            if(!frozen)grayBlockedJpeg=lastJpeg;
            SyncMenu();}});
        OnMenu("help",delegate{Intro("操作说明",
            "F2    九项调节、颜色、逆光提亮和防闪烁\nF3    RGB、灰卡、数字取景\nF4    电压曲线、CSV 和 P4 片内温度（需配套固件）\nF7 / F8    开始 / 停止录像\n空格    冻结或恢复预览\nG    在主窗口切换电脑网纹抑制（仅预览），默认显示相机原图\nCtrl + S    保存当前帧的相机 JPEG\n\n"+
            "50 为场景基准，悬停查看原始档位。自动曝光同时控制增益。\n参数即时生效，请等机内保存完成再断电。\n"+
            "所有倍率均可拖动和旋转，双击预览复位。拍照和录像保留原图。\n检查灰卡只读原图中央的颜色，悬停按钮可看取样框。\n当前镜头没有电动对焦、光圈或云台控制。\nUSB 供电检测需接检测板，严禁 5 V 直接接 ADC。");});
        OnMenu("about",delegate{Intro("SC2336 经典版","SC2336 Classic  v2.4.3\nP4 Function EV · 220D\n独立 DirectShow 采集程序，采用经典 AMCap 菜单布局。\n设备验证版。");});
        win.PreviewKeyDown+=delegate(object o,KeyEventArgs e){
            if(updatingPage||busy||e.IsRepeat)return;
            string key=null;
            if(e.Key==Key.S&&Keyboard.Modifiers==ModifierKeys.Control)key="snap";
            if(Keyboard.Modifiers==ModifierKeys.None)
                switch(e.Key){
                    case Key.G:key="gridFilter";break;
                    case Key.F2:key="filter";break;case Key.F3:key="view";break;
                    case Key.F4:key="supplyTab";break;case Key.P:key="onOff";break;
                    case Key.F7:key="record";break;case Key.F8:key="stopRecord";break;
                    case Key.Space:if(!(Keyboard.FocusedElement is Button))key="freeze";break;
                }
            if(key==null||!MenuOf(key).IsEnabled)return;
            e.Handled=true;MenuOf(key).RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
        };
    }
    void SyncMenu(){
        ShowGrayRegion();
        bool live=lens!=null,ready=live&&lastJpeg!=null,movie=FramePump.recorder!=null;
        Find<Grid>("Live").Cursor=ready?Cursors.SizeAll:Cursors.Arrow;
        MenuOf("onOff").IsChecked=MenuOf("camera").IsChecked=live;
        MenuOf("onOff").IsEnabled=MenuOf("showUpgrade").IsEnabled=!movie;
        B("changeHz").IsEnabled=KnownScene(running)&&!movie;
        MenuOf("snap").IsEnabled=MenuOf("filePhoto").IsEnabled=MenuOf("freeze").IsEnabled=ready;
        MenuOf("freeze").IsChecked=frozen;
        MenuOf("record").IsEnabled=MenuOf("fileMovie").IsEnabled=ready&&!movie&&!frozen;
        MenuOf("stopRecord").IsEnabled=movie;
        T("indicator").Visibility=movie||frozen?Visibility.Visible:Visibility.Collapsed;
        T("indicator").Text=(movie?"●  正在录制原始视频  ":"")+(frozen?"预览已冻结":"");
        Find<StackPanel>("viewBars").IsEnabled=live;
    }
    void StartMovie(){
        if(lastJpeg==null||frozen||FramePump.recorder!=null)return;
        var d=new SaveFileDialog{FileName="SC2336_"+DateTime.Now.ToString("yyyyMMdd_HHmmss")+".avi",Filter="MJPEG 视频|*.avi",OverwritePrompt=true};
        if(d.ShowDialog(win)!=true||lens==null||lastJpeg==null)return;
        try{
            var writer=new MjpegRecorder(d.FileName);
            moviePath=d.FileName;Volatile.Write(ref FramePump.recorder,writer);
            SyncMenu();Notice("正在录制 1080p MJPEG，无音频。F8 停止，单文件上限 2 GB。");
        }catch(Exception e){Notice("录像未启动，请使用新文件名。"+e.Message,true);}
    }
    void MonitorMovie(){
        var writer=FramePump.recorder;
        if(writer==null)return;
        if(writer.Error!=null){StopMovie();return;}
        T("indicator").Text="●  录像 "+writer.Frames+" 帧"+(frozen?"    预览已冻结":"");
    }
    void StopMovie(){
        var writer=Interlocked.Exchange(ref FramePump.recorder,null);
        if(writer==null)return;
        writer.Dispose();SyncMenu();
        bool bad=writer.Error!=null||writer.Dropped!=0||writer.Frames==0;
        string msg=(writer.Error??"录像已结束")+"   "+writer.Frames+" 帧，队列丢弃 "+writer.Dropped+" 帧   "+moviePath;
        Notice(msg,bad);
        if(bad)MessageBox.Show(win,msg,"请核对录像文件",MessageBoxButton.OK,MessageBoxImage.Warning);
    }
}
