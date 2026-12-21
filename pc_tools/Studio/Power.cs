// 只读 J15 电源快照。每次获取历史都按序号检查，过期、丢包或断开时不沿用旧读数。
// 相机没有实时时钟。记录按上电批次和本次上电的毫秒数导出，电脑时间只用于文件名。
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using Microsoft.Win32;

internal partial class Desk {
    uint newest,available;
    readonly DispatcherTimer historyTimer=new DispatcherTimer{Interval=TimeSpan.FromMilliseconds(24)};
    EventHandler historyReader;
    readonly List<uint[]> records=new List<uint[]>();

    long lastDieReading=-1;
    // 温度只取经过 CRC 校验的实时应答。断开或读错立即清除数值。
    void ShowTemperature(string value,bool live=false){
        lastDieReading=live?time.ElapsedMilliseconds:-1;
        T("dieTemp").Text=T("usbTemp").Text="P4 片内  "+value;
        var color=live?Ink("#006761"):Ink("#526E82");
        T("dieTemp").Foreground=T("usbTemp").Foreground=color;
    }
    void ExpireTemperature(){
        if(lastDieReading>=0 && time.ElapsedMilliseconds-lastDieReading>2500)
            ShowTemperature("通信过期");
    }
    // 状态字低 12 位仍由保存、启动槽及电压能力使用。高半字节 A 标识测温扩展。
    void ReadTemperature(uint flags){
        if((flags>>28)!=10){ShowTemperature("不支持");return;}
        int state=(int)((flags>>24)&15);
        int deci=(int)(flags<<8)>>20; // 有符号 12 位补码，单位 0.1 °C
        if(state==1 && deci>=200 && deci<=1000){
            ShowTemperature((deci/10.0).ToString("F1")+" °C",true);
            return;
        }
        string[] reasons={"无效","无效","读取失败","数据过期","启动中","超量程"};
        ShowTemperature(deci==0 && state<reasons.Length?reasons[state]:"无效");
    }

    void EndRead(){
        historyTimer.Stop();
        if(historyReader!=null)historyTimer.Tick-=historyReader;
        historyReader=null;
        B("powerHistory").IsEnabled=available>0&&!CheckingVoltage;
        B("usbStart").IsEnabled=CheckingVoltage||voltageFresh;
    }
    void ClearSupply(){
        ShowTemperature("—");
        VoltageLost("未连接或读取中断");
        newest=available=0;
        EndRead();records.Clear();
        T("supply").Text="";
        Find<StackPanel>("powerBar").Visibility=Visibility.Collapsed;
    }
    static string Reading(uint[] f){
        return String.Format("{0:0.00} V",f[9]*.001)+(f[1]==2?"    "+f[10]+" mA":f[1]==8?"   电流异常":"   电流未接");
    }
    void ReadSupply(uint flags){
        if((flags&1024)==0){ClearSupply();ReadTemperature(flags);return;}
        Find<StackPanel>("powerBar").Visibility=Visibility.Visible;
        try{PaintSupply(profile.Supply(0));DisplaySave(profile.SupplyFlags);ReadTemperature(profile.SupplyFlags);}
        catch(Exception){
            T("saved").Text="等待相机确认";T("saved").Foreground=Ink("#8A4C23");
            ClearSupply();ShowTemperature("读取中断");Find<StackPanel>("powerBar").Visibility=Visibility.Visible;
            T("supply").Text="读取中断";T("supply").Foreground=Ink("#A0472C");
            T("supply").ToolTip="未获得有效的实时应答，等待重试。";
            B("powerHistory").Content="记录";
        }
    }
    void PaintSupply(uint[] f){
        string[] states={"正在检测","未接检测板","","采样失败","超出量程","数据过期","记录缺失"};
        bool valid=f[1]==2||f[1]==7||f[1]==8;
        bool stale=valid&&f[15]>500;
        valid=valid&&!stale;
        string label=stale?"数据过期":valid?Reading(f):states[f[1]];
        UpdateVoltage(f,valid,label,time.ElapsedMilliseconds);
        bool warn=(f[2]&6)!=0;
        newest=f[3];available=f[4];
        T("supply").Text=(valid&&f[1]==7?String.Format("{0:0.00} V",f[9]*.001):label)+(warn?((f[2]&2)!=0?"  ·  未保存":"  ·  记录异常"):"");
        T("supply").Foreground=Ink(warn||f[1]==8||(!valid&&f[1]>=3)?"#A0472C":valid?"#007568":"#526E82");
        T("supply").ToolTip=(valid?"实际接线测点，"+(f[1]==7?"电流未接。":"")+"采样距今 "+f[15]+" ms。":
             "需接入 5 V 分压检测，电流板可选。未获得有效样本时不记录。")+
             (warn?" 保存或校验异常，请检查存储。":"");
        if(!historyTimer.IsEnabled){
            B("powerHistory").Content="记录  "+available;
            B("powerHistory").IsEnabled=available>0&&!CheckingVoltage;
        }
    }

    // 每次只发一个读取请求，中间让出界面线程。切换版本或停止预览会取消未完成的读取。
    void ShowHistory(Button anchor){
        if(historyTimer.IsEnabled||CheckingVoltage||profile==null||available==0)return;
        B("usbStart").IsEnabled=false;
        records.Clear();
        uint next=newest,top=newest,count=available;
        B("powerHistory").Content="读取中";B("powerHistory").IsEnabled=false;
        historyReader=delegate{
            try{
                var row=profile.Supply(next);
                if(row[1]==2||row[1]==7)records.Add(row);
                else if(row[1]!=6)throw new IOException("记录不可用");
                next--;
                if(next!=0 && top-next<32 && records.Count<count)return;
                EndRead();
                if(records.Count!=count)throw new IOException("历史已更新，请重新读取");
                OpenRecords(records.ToArray(),anchor);
            }
            catch(Exception e){EndRead();Notice("电源记录未读完整。"+e.Message,true);}
            finally{if(!historyTimer.IsEnabled)B("powerHistory").Content="记录  "+available;}
        };
        historyTimer.Tick+=historyReader;
        historyTimer.Start();
    }
    static string Elapsed(uint ms){
        var t=TimeSpan.FromMilliseconds(ms);
        return String.Format("{0:00}:{1:00}:{2:00}",(int)t.TotalHours,t.Minutes,t.Seconds);
    }
    void OpenRecords(uint[][] rows,Button anchor){
        var menu=new ContextMenu{PlacementTarget=anchor.IsVisible?anchor:B("powerHistory"),Placement=System.Windows.Controls.Primitives.PlacementMode.Top};
        menu.Items.Add(new MenuItem{Header="最近记录    /    上电后时间和均值",IsEnabled=false});
        for(int i=0;i<Math.Min(5,rows.Length);i++){
            var r=rows[i];
            menu.Items.Add(new MenuItem{Header="#"+r[5]+"    "+Elapsed(r[8])+"    "+Reading(r),
                ToolTip=String.Format("上电批次 {0}    电压 {1} – {2} mV"+(r[1]==2?"    电流 {3} – {4} mA":""),r[6],r[11],r[12],r[13],r[14])});
        }
        menu.Items.Add(new Separator());
        var export=new MenuItem{Header="导出 "+rows.Length+" 条记录为 CSV"};
        export.Click+=delegate{
            var dialog=new SaveFileDialog{FileName="SC2336_Power_"+DateTime.Now.ToString("yyyyMMdd_HHmmss")+".csv",Filter="CSV 文件|*.csv",OverwritePrompt=true};
            if(dialog.ShowDialog(Window.GetWindow(menu.PlacementTarget)??win)!=true)return;
            try{
                File.WriteAllText(dialog.FileName,PowerCsv(rows),new UTF8Encoding(true));
                Notice("电源记录已导出，共 "+rows.Length+" 条。");
            }catch(Exception e){Notice("导出失败。"+e.Message,true);}
        };
        menu.Items.Add(export);menu.IsOpen=true;
    }
    internal static string PowerCsv(uint[][] rows){
        var s=new StringBuilder();
        s.AppendLine("序号,上电批次,起始毫秒,结束毫秒,平均电压mV,平均电流mA,最低电压mV,最高电压mV,最低电流mA,最高电流mA,有效采样数");
        for(int i=rows.Length-1;i>=0;i--){
            for(int j=5;j<=15;j++){
                if(j!=5)s.Append(',');
                if(rows[i][1]==2 || (j!=10 && j!=13 && j!=14))s.Append(rows[i][j]);
            }
            s.AppendLine();
        }
        return s.ToString();
    }
}
