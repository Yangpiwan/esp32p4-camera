// 经典属性窗的九项 UVC 调节。设备档位决定步长，显示位置以场景基准为中心。
// 高频拖动合并到最后一次请求，放手时立即送出。自动接管时单列实际读数。
using System;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Automation;
using System.Windows.Media;

internal partial class Desk {
    int previousColor=128,previousGamma=100;
    static Grid Line(string label,Slider slider,FrameworkElement value,CheckBox auto){
        var g=new Grid{Height=31};
        foreach(int width in new[]{85,0,59,42})
            g.ColumnDefinitions.Add(new ColumnDefinition{Width=width==0?new GridLength(1,GridUnitType.Star):new GridLength(width)});
        var text=new TextBlock{Text=label,VerticalAlignment=VerticalAlignment.Center,HorizontalAlignment=HorizontalAlignment.Right,Margin=new Thickness(0,0,13,0)};
        g.Children.Add(text);
        slider.VerticalAlignment=VerticalAlignment.Center;slider.Margin=new Thickness(0,0,6,0);
        AutomationProperties.SetName(slider,label);
        Grid.SetColumn(slider,1);g.Children.Add(slider);
        value.HorizontalAlignment=HorizontalAlignment.Center;Grid.SetColumn(value,2);g.Children.Add(value);
        if(auto!=null){
            auto.HorizontalAlignment=HorizontalAlignment.Center;auto.VerticalAlignment=VerticalAlignment.Center;
            Grid.SetColumn(auto,3);g.Children.Add(auto);
        }
        return g;
    }
    static Slider Bar(){
        return new Slider{Minimum=0,Maximum=100,Value=50,SmallChange=1,LargeChange=5,IsMoveToPointEnabled=true};
    }
    void MakeDials(){
        var host=Find<StackPanel>("rows");host.Children.Clear();bars.Clear();nums.Clear();autos.Clear();
        previousColor=128;previousGamma=100;
        for(int k=0;k<9;k++){
            int i=k;var d=lens.Items[i];
            var num=MarkBox(d.Label,()=>lens.Locked(i)?50:d.Mark(d.Raw),v=>SetMark(i,v));nums.Add(num);
            CheckBox toggle=null;
            if(i==6||i==7){
                toggle=new CheckBox{ToolTip=i==6?"自动白平衡":"自动曝光同时控制增益"};
                AutomationProperties.SetName(toggle,"自动"+d.Label);
                toggle.Click+=delegate{
                    if(painting||lens==null)return;
                    bool toAuto=toggle.IsChecked==true;Flush();if(lens==null)return;
                    try{
                        lens.Set(i,d.Raw,toAuto);Edited();PaintDials();
                        Notice("自动"+d.Label+(toAuto?"已开启":"已关闭")+(i==7?(toAuto?"，增益跟随自动曝光。":"，可手动调节增益。"):""));
                    }catch(Exception err){Resync(err);}
                };
            }
            autos.Add(toggle);
            var bar=Bar();bars.Add(bar);
            bar.ValueChanged+=delegate{
                if(painting||lens==null||lens.Locked(i))return;
                QueueDial(i,d.FromMark(bar.Value));
            };
            bar.PreviewKeyDown+=delegate(object o,KeyEventArgs e){
                int direction=(e.Key==Key.Left||e.Key==Key.Down)?-1:(e.Key==Key.Right||e.Key==Key.Up)?1:0;
                if(direction==0||lens==null||lens.Locked(i))return;
                e.Handled=true;
                int raw=Math.Max(d.Min,Math.Min(d.Max,(pending==i?wanted:d.Raw)+direction*d.Step));
                QueueDial(i,raw);Flush();
            };
            bar.LostMouseCapture+=delegate{if(pending==i)Flush();PaintDials();};
            host.Children.Add(Line(d.Label,bar,num,toggle));
        }
    }
    void QueueDial(int i,int raw){
        if(pending!=-1&&pending!=i)Flush();
        if(lens==null)return;
        nums[i].Text=lens.Items[i].Mark(raw).ToString();
        pending=i;wanted=raw;if(!send.IsEnabled)send.Start();
    }

    // 快捷项经现有的相机控制通道下发。保留同一次预览中切换前的读值。
    void SetupShortcuts(){
        foreach(int index in new[]{2,5}){
            int i=index;
            var check=Find<CheckBox>(i==2?"useColor":"shadow");
            check.Click+=delegate{
                if(painting||lens==null)return;
                bool on=check.IsChecked==true;
                Flush();if(lens==null)return;
                int original=lens.Items[i].Raw;
                if(i==2&&!on&&original>0)previousColor=original;
                if(i==5&&on&&original!=120)previousGamma=original;
                int newValue=i==2?(on?previousColor:0):(on?120:previousGamma);
                QueueDial(i,newValue);Flush();
            };
        }
    }
    void PaintDials(){
        if(lens==null)return;
        painting=true;
        try{
            var items=lens.Items;
            for(int i=0;i<bars.Count;i++){
                Dial d=items[i];bool locked=lens.Locked(i);
                if(pending!=i&&!bars[i].IsMouseCaptureWithin){
                    bars[i].Value=locked?50:d.Position(d.Raw);
                    if(editing!=nums[i])nums[i].Text=(locked?50:d.Mark(d.Raw)).ToString();
                }
                bars[i].IsEnabled=nums[i].IsEnabled=!locked;
                if(autos[i]!=null)autos[i].IsChecked=d.Auto;
                nums[i].ToolTip=bars[i].ToolTip=d.Detail()+(locked?"  ·  自动接管，滑块停在基准位":"  ·  方向键单档微调");
                ToolTipService.SetShowOnDisabled(bars[i],true);
            }
            Find<CheckBox>("useColor").IsChecked=items[2].Raw>0;
            Find<CheckBox>("shadow").IsChecked=items[5].Raw==120;
            T("autoLive").Text="50 为基准，自动项停在中点。实际读值"+Environment.NewLine+
             String.Format("白平衡 {0} K{1}　曝光约 {2:0.00} ms{3}　增益档 {4}{3}",items[6].Raw,items[6].Auto?"（自动）":"",items[7].ExposureMs,items[7].Auto?"（自动）":"",items[8].Raw);
            PaintChannels();
        }finally{painting=false;}
    }
    void CancelEdit(){pending=-1;send.Stop();}
    void Flush(){
        int i=pending;CancelEdit();
        if(lens==null||i<0||lens.Locked(i))return;
        try{
            var d=lens.Items[i];
            if(d.Raw!=wanted){
                lens.Set(i,wanted,false);Edited();Log("SET "+d.Id+" target="+wanted+" readback="+d.Raw);
            }
            PaintDials();Notice(d.Label+"   "+d.Mark(d.Raw)+"    ·    已由设备回读");
        }catch(Exception e){Resync(e);}
    }
    void Resync(Exception e){
        CancelEdit();
        try{foreach(var d in lens.Items)lens.Read(d);PaintDials();}catch{StopLive();}
        Notice(e.Message+"，请以设备回读为准。",true);
    }
}
