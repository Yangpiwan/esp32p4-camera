// 共用的数值映射。通过 J15 读取原始曝光时以 100 微秒为单位。
using System;
sealed class Dial {
    public readonly int Id;
    public readonly string Label;
    public int Min,Max,Step,Default,Caps,Raw,Flags;
    public Dial(int id,string name){Id=id;Label=name;}
    public bool Auto {get{return (Flags&1)!=0;}}
    // 50 对应当前场景默认。增益的出厂值恰好为最小档，手动时用全量程，避免舍弃低档。
    public int Middle {
        get {
            if(Default>Min&&Default<Max&&(Default-Min)%Step==0)return Default;
            return Min+((Max-Min)/Step/2)*Step;
        }
    }
    public double Position(int raw){
        if(Middle<=Min||Middle>=Max)return (raw-Min)*100.0/(Max-Min);
        return raw<=Middle ? 50.0*(raw-Min)/(Middle-Min) : 50+50.0*(raw-Middle)/(Max-Middle);
    }
    public int Mark(int value){
        return (int)Math.Round(Position(value),MidpointRounding.AwayFromZero);
    }
    public int FromMark(double value){
        double pct=Math.Max(0,Math.Min(value,100));
        double raw=Middle<=Min||Middle>=Max?Min+(Max-Min)*pct/100:
            pct<=50? Min+(Middle-Min)*pct/50 : Middle+(Max-Middle)*(pct-50)/50;
        return Min+Step*(int)Math.Round((raw-Min)/Step,MidpointRounding.AwayFromZero);
    }
    public double ExposureMs {
#if J15_PANEL
        get{return Raw/10.0;}
#else
        get{return 1000*Math.Pow(2,Raw);}
#endif
    }
    public string Detail(){
        string note=Id==7?" K":Id==10?"  ≈ "+ExposureMs.ToString("0.00")+" ms":Id==2?"  /  "+(Raw/100)+"°":"";
        return Label+"   "+Raw+note+"     范围 "+Min+" 至 "+Max+"    步长 "+Step;
    }
}
