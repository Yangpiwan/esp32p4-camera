// 用设备采样时刻统计 USB 电压，重复查询同一个 ADC 样本不会增加样本数。
// 滚动曲线仅描述最近一分钟，独立检测才判断稳定性。两者都无法排除瞬降或纹波。
using System;
using System.Collections.Generic;
using System.Text;

internal sealed class VoltageRun {
    public const int Duration=60000,Low=4750,High=5250,MaxSpread=100,GapMs=450;
    public struct Sample {
        public uint Stamp,Ms,Millivolts;
        public int Zone {get{return Millivolts<Low?-1:Millivolts>High?1:0;}}
    }
    readonly List<Sample> series=new List<Sample>();
    public IEnumerable<Sample> Samples{get{return series.AsReadOnly();}}
    public int Count{get{return series.Count;}}
    public uint Elapsed{get{return Count==0?0:series[Count-1].Ms;}}
    public uint Minimum{get;private set;}
    public uint Maximum{get;private set;}
    public uint Span{get{return Maximum-Minimum;}}
    public int Events{get;private set;}
    public int Outside{get;private set;}
    public int Gaps{get;private set;}
    public bool Running{get;private set;}
    public bool Rolling{get;private set;}
    public bool Complete{get{return !Rolling && Elapsed>=Duration && Gaps==0 && Count>=210 && issue==null;}}
    public bool Stable{get{return Complete && Events==0 && Span<=MaxSpread;}}
    public string Point{get;private set;}
    public string Version{get;private set;}
    long startPc,lastNew;
    string issue;
    DateTime startLocal;

    public string Outcome {
        get{
            if(Rolling)return "实时曲线 · 未做稳定性判定";
            if(Running)return Events!=0?"检测中 · 已发现越界":Span>MaxSpread?"检测中 · 电压波动较大":"正在检测";
            if(issue!=null)return "未完成 · "+issue;
            if(!Complete)return "数据不完整 · 请复测";
            if(Minimum<Low && Maximum>High)return "偏低及偏高 · 请复核";
            if(Minimum<Low)return "电压偏低 · 请复核";
            if(Maximum>High)return "电压偏高 · 请复核";
            return Stable?"本次采样稳定":"波动偏大 · 请复核";
        }
    }

    // 每段开始时锁定物理测点标签，禁止导出时替换成另一个测点。
    public VoltageRun(string point,string version,long now):this(point,version,now,false){}
    public VoltageRun(string point,string version,long now,bool rolling) {
        Point=point;Version=version;Rolling=rolling;
        startLocal=DateTime.Now;
        startPc=lastNew=now;Running=true;
    }
    public void Abort(string why){if(Running){issue=why;Running=false;}}

    // 连续同向越界只算一次。间断后的首点不沿用间断前的状态。
    void Include(int index){
        Sample row=series[index];
        bool gap=index>0 && row.Ms-series[index-1].Ms>GapMs;
        if(gap)Gaps++;
        if(index==0)Minimum=Maximum=row.Millivolts;
        Minimum=Math.Min(Minimum,row.Millivolts);
        Maximum=Math.Max(Maximum,row.Millivolts);
        if(row.Zone!=0){
            Outside++;
            if(index==0||gap||series[index-1].Zone!=row.Zone)Events++;
        }
    }

    // 淘汰窗口外样本后重算极值和事件。相对时间和 CSV 起点随实际首点一起移动。
    void Trim(){
        int remove=0;
        while(Elapsed-series[remove].Ms>Duration)remove++;
        uint shift=series[remove].Ms;
        series.RemoveRange(0,remove);
        startLocal=startLocal.AddMilliseconds(shift);
        startPc+=shift;
        Events=Outside=Gaps=0;
        for(int i=0;i<Count;i++){
            var row=series[i];row.Ms-=shift;series[i]=row;
            Include(i);
        }
    }

    // 设备计时器可回绕。时间异常会终止检测，实时页则另起一段，避免跨重启拼接。
    public void Take(uint stamp,uint mv,uint age,long pcMs){
        if(!Running)return;
        if(age>500 || mv<3500 || mv>5700){Abort("采样无效");return;}
        if(pcMs-lastNew>1200 || pcMs<lastNew){Abort("读取超时");return;}
        uint elapsed=0;
        if(Count!=0){
            uint dt=unchecked(stamp-series[Count-1].Stamp);
            if(dt==0)return;
            if(dt>1200 || dt<200){Abort("采样时钟中断");return;}
            elapsed=Elapsed+dt;
            if(Math.Abs(pcMs-startPc-elapsed)>1300){Abort("采样时间不一致");return;}
        }else startPc=pcMs;
        lastNew=pcMs;
        series.Add(new Sample{Stamp=stamp,Ms=elapsed,Millivolts=mv});
        if(Rolling && elapsed>Duration)Trim();
        else Include(Count-1);
        if(!Rolling && elapsed>=Duration)Running=false;
    }

    // 按当前窗口导出，保留原始毫伏值及设备计时，不用图上舍入后的显示值。
    public string Csv(){
        var s=new StringBuilder();
        s.AppendLine("设备,固件,接线测点,电脑开始时间,结论,下限mV,上限mV,允许极差mV,最低mV,最高mV,极差mV,越界次数,越界采样数,间断次数,样本数");
        s.AppendFormat(System.Globalization.CultureInfo.InvariantCulture,
            "SC2336-ED6325,{0},{1},{2:yyyy-MM-dd HH:mm:ss zzz},{3},{4},{5},{6},{7},{8},{9},{10},{11},{12},{13}\r\n",
            Version,Point,startLocal,Outcome,Low,High,MaxSpread,Minimum,Maximum,Span,Events,Outside,Gaps,Count);
        s.AppendLine("相对时间ms,设备上电时间ms,电压mV,区间");
        foreach(var r in series)s.AppendLine(r.Ms+","+r.Stamp+","+r.Millivolts+","+(r.Zone<0?"偏低":r.Zone>0?"偏高":"区间内"));
        return s.ToString();
    }
}
