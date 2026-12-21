// 电压标签和调参共用同一个 WinUSB 接口。打开标签即显示最近一分钟的有效样本。
// 独立检测可以离开标签继续。检测结果保留到返回实时或重测，断开时清空实时数值。
using System;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;
using Microsoft.Win32;

internal partial class Desk {
    VoltageRun voltage,rollingVoltage;
    bool voltageFresh,voltageVisible;
    bool CheckingVoltage{get{return voltage!=null && voltage.Running;}}
    readonly DispatcherTimer voltageTick=new DispatcherTimer(DispatcherPriority.Background){
        Interval=TimeSpan.FromMilliseconds(120)};

    string VoltagePoint(){
        var choice=(ComboBoxItem)Find<ComboBox>("usbPoint").SelectedItem;
        return choice==null?"未指定测点":choice.Content.ToString();
    }

    // 只有标签被选中或检测还在进行时才加快轮询。其他时候沿用状态栏的慢速查询。
    void UpdateVoltageTimer(){
        if((CheckingVoltage||voltageVisible)&&voltageFresh&&profile!=null&&!closing&&!updatingPage){
            if(!voltageTick.IsEnabled)voltageTick.Start();
        }else voltageTick.Stop();
    }

    void SetupVoltage(){
        B("usbExport").Click+=delegate{SaveVoltage();};
        B("usbResume").Click+=delegate{
            if(CheckingVoltage)return;
            voltage=null;DrawVoltage();
        };
        B("usbStart").Click+=delegate{
            if(CheckingVoltage){
                voltage.Abort("手动结束");DrawVoltage();return;
            }
            if(profile==null||!voltageFresh||historyTimer.IsEnabled)return;
            voltage=new VoltageRun(VoltagePoint(),running,time.ElapsedMilliseconds);
            DrawVoltage();ReadSupply(1024);
        };
        voltageTick.Tick+=delegate{
            if(profile==null||closing||updatingPage){VoltageLost("连接中断");return;}
            ReadSupply(1024);
        };
        Find<ComboBox>("usbPoint").SelectionChanged+=delegate{
            // 变更测点标签必须重开窗口，旧样本不能被标记为新位置。
            rollingVoltage=null;
            DrawVoltage();
        };
        DrawVoltage();
    }

    // 属性窗管理标签可见性。这里不改变预览状态，不自动写入任何相机参数。
    void VoltagePage(bool on){
        voltageVisible=on&&!updatingPage;
        if(!voltageVisible){
            rollingVoltage=null;
            UpdateVoltageTimer();
            return;
        }
        if(profile==null)VoltageLost("请连接相机并开始预览");
        else if(Find<StackPanel>("powerBar").Visibility!=Visibility.Visible)VoltageLost("当前固件未提供电源检测");
        else ReadSupply(1024);
    }

    void VoltageLost(string reason){
        voltageFresh=false;rollingVoltage=null;
        if(CheckingVoltage)voltage.Abort(reason);
        T("usbVoltage").Text="— V";T("usbLive").Text=reason;
        DrawVoltage();
    }

    // ADC 缺测、数据过期时不保留实时曲线。已结束的独立检测仍可导出其已收部分。
    void UpdateVoltage(uint[] f,bool valid,string status,long hostTime){
        if(!valid||f[15]>500){
            VoltageLost(f[1]==1?"未接检测板，请核对接线":valid?"数据过期":status);
            return;
        }
        voltageFresh=true;
        T("usbVoltage").Text=String.Format("{0:0.000} V",f[9]*.001);
        T("usbLive").Text="P4 ADC   ·   "+f[15]+" ms 前"+(f[1]==8?"   ·   电流通道异常":"");
        if(voltageVisible){
            if(rollingVoltage!=null)rollingVoltage.Take(f[8],f[9],f[15],hostTime);
            if(rollingVoltage==null||!rollingVoltage.Running){
                rollingVoltage=new VoltageRun(VoltagePoint(),running,hostTime,true);
                rollingVoltage.Take(f[8],f[9],f[15],hostTime);
            }
        }
        if(CheckingVoltage)voltage.Take(f[8],f[9],f[15],hostTime);
        if(voltageVisible||voltageTick.IsEnabled||CheckingVoltage)DrawVoltage();
        else B("usbStart").IsEnabled=!historyTimer.IsEnabled;
    }

    // 结束后固定检测曲线，让导出的 CSV 对应眼前结果。返回实时后可继续看最新样本。
    void DrawVoltage(){
        var r=voltage??rollingVoltage;
        bool active=CheckingVoltage,any=r!=null&&r.Count>0,live=voltage==null;
        UpdateVoltageTimer();
        B("usbStart").Content=active?"结束检测":live?"开始 60 秒测试":"重新测试";
        B("usbStart").IsEnabled=active||(voltageFresh&&!historyTimer.IsEnabled);
        B("usbResume").IsEnabled=!live&&!active;
        B("usbExport").Content=live?"导出曲线 CSV":"导出测试 CSV";
        B("usbExport").IsEnabled=any&&!active;
        Find<ComboBox>("usbPoint").IsEnabled=live;
        B("powerHistory").IsEnabled=!active&&available>0&&!historyTimer.IsEnabled;
        T("usbResult").Text=live?(any?"实时曲线 · 最近 60 秒":"等待有效电压"):active?r.Outcome:"结果 · "+r.Outcome;
        bool warn=r!=null&&((!live&&!active&&!r.Stable)||r.Events>0||r.Gaps>0||r.Span>VoltageRun.MaxSpread);
        T("usbResult").Foreground=Ink(warn?"#A0472C":"#087264");
        T("usbSeconds").Text=live?(any?"已采 "+r.Elapsed/1000+" s":""):(any?Math.Min(60,r.Elapsed/1000):0)+" / 60 s";
        var progress=Find<ProgressBar>("usbProgress");
        progress.Visibility=live?Visibility.Collapsed:Visibility.Visible;
        progress.Value=any?Math.Min(VoltageRun.Duration,r.Elapsed):0;
        T("usbMin").Text=any?String.Format("{0:0.000} V",r.Minimum*.001):"—";
        T("usbMax").Text=any?String.Format("{0:0.000} V",r.Maximum*.001):"—";
        T("usbSpan").Text=any?r.Span+" mV":"—";
        T("usbStats").Text=any?String.Format("{0} 个样本   ·   越界 {1} 次   ·   间断 {2} 次",r.Count,r.Events,r.Gaps):"0 个样本";
        DrawVoltageTrace(any?r:null,warn);
    }

    // 横轴固定一分钟。实时最新点在右端，独立检测从左端开始。超时区间不连线。
    void DrawVoltageTrace(VoltageRun r,bool warn){
        double lo=r==null?4700:50*Math.Floor((r.Minimum-30.0)/50);
        double hi=r==null?5300:50*Math.Ceiling((r.Maximum+30.0)/50);
        T("usbTop").Text=(hi*.001).ToString("0.00");T("usbBottom").Text=(lo*.001).ToString("0.00");
        Func<double,double> y=v=>Math.Max(0,Math.Min(80,80*(hi-v)/(hi-lo)));
        var band=Find<System.Windows.Shapes.Rectangle>("usbBand");
        Canvas.SetTop(band,y(VoltageRun.High));band.Height=y(VoltageRun.Low)-y(VoltageRun.High);
        var trace=Find<System.Windows.Shapes.Path>("usbTrace");
        trace.Stroke=Ink(warn?"#B6532D":"#00877F");
        var path=new StreamGeometry();
        if(r!=null)using(var c=path.Open()){
            uint last=0;
            double offset=r.Rolling?VoltageRun.Duration-r.Elapsed:0;
            foreach(var row in r.Samples){
                double x=Math.Min(260.0,260.0*(offset+row.Ms)/VoltageRun.Duration);
                var point=new Point(x,y(row.Millivolts));
                if(row.Ms==0||row.Ms-last>VoltageRun.GapMs)c.BeginFigure(new Point(x-.7,point.Y),false,false);
                c.LineTo(point,true,true);
                last=row.Ms;
            }
        }
        path.Freeze();trace.Data=path;
    }

    // 文件对话框打开期间 UI 仍会采样，因此先在点击时冻结这份 CSV。
    void SaveVoltage(){
        var r=voltage??rollingVoltage;
        if(r==null||CheckingVoltage||r.Count==0)return;
        string data=r.Csv();
        var d=new SaveFileDialog{FileName=(r.Rolling?"SC2336_Live_":"SC2336_USB_")+DateTime.Now.ToString("yyyyMMdd_HHmmss")+".csv",Filter="CSV 文件|*.csv",OverwritePrompt=true};
        if(d.ShowDialog(Window.GetWindow(B("usbExport"))??win)!=true)return;
        try{File.WriteAllText(d.FileName,data,new UTF8Encoding(true));Notice("USB 电压记录已导出。");}
        catch(Exception e){Notice("未保存电压记录。"+e.Message,true);}
    }
}
