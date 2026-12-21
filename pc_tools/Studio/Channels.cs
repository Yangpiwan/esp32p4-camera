// 两种上位机共用 RGB 控件与自动状态。写入由各自会话确认。
using System;
using System.Linq;
using System.Windows.Controls;
internal partial class Desk {
    // 校色与主面板复用同一摄像头和同一会话，切页不会停止预览或切换曝光。
    void SetupColor(){
        var stack=Find<StackPanel>("channels");
        string[] titles={"红   R","绿   G","蓝   B"};
        for(int k=0;k<3;k++){
            int i=k;
            var number=MarkBox(titles[i],()=>trims[i],delegate(int v){
                var req=(byte[])trims.Clone();req[i]=(byte)v;SetTrim(req);
            });
            rgbNumbers[i]=number;
            var bar=Bar();bar.TickFrequency=1;bar.IsSnapToTickEnabled=true;
            bar.ValueChanged+=delegate{
                if(paintRGB||!hasProfile||lens==null||lens.Items[6].Auto)return;
                byte[] request=(byte[])trims.Clone();request[i]=(byte)Math.Round(bar.Value);
                if(request[i]!=trims[i])SetTrim(request);
            };
            stack.Children.Add(Line(titles[i],bar,number,null));rgbBars[i]=bar;
        }
        B("neutral").Click+=delegate{SetTrim(new byte[]{50,50,50});};
        B("lockLight").Click+=delegate{
            if(lens==null||!hasProfile)return;
            try{
#if J15_PANEL
                lens.Lock5700();
#else
                lens.Set(6,5700,false);
#endif
                Edited();PaintDials();Notice("已锁定白平衡至 5700 K，保留当前 RGB 微调。");}
            catch(Exception e){Resync(e);}
        };
        B("sample").Click+=delegate{CheckGray();};
    }

    void PaintChannels(){
        if(lens==null||!hasProfile)return;
        bool manual=!lens.Items[6].Auto;
        string wb=manual?"手动":"自动";
        T("wbState").Text=wb+"白平衡   "+lens.Items[6].Raw+" K"+(manual?"   ·   微调生效":"   ·   微调暂停");
        B("lockLight").IsEnabled=!manual||lens.Items[6].Raw!=5700;
        B("neutral").IsEnabled=manual&&trims.Any(x=>x!=50);
        B("sample").IsEnabled=manual;
        if(!manual)T("sampleText").Text=GrayAuto;
        else if(T("sampleText").Text==GrayAuto)T("sampleText").Text=GrayHelp;
        paintRGB=true;
        try{
            for(int i=0;i<3;i++){
                rgbBars[i].IsEnabled=rgbNumbers[i].IsEnabled=manual;
                rgbBars[i].Value=trims[i];
                if(editing!=rgbNumbers[i])rgbNumbers[i].Text=trims[i].ToString();
                rgbNumbers[i].ToolTip=rgbBars[i].ToolTip="增益   "+((150+trims[i])/200.0).ToString("0.000")+" ×";
            }
        }finally{paintRGB=false;}
    }

}
