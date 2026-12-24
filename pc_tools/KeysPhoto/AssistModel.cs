/**
 * @file  AssistModel.cs
 * @brief 把按键状态中的纹理样本转换为随时间变化的参考值。
 *
 * 【新人导读】读取的是板端已算好的分数，本类既不取图也不移动镜头。
 * 请在同一场景下比较。百分比表示相对于近期峰值的高低，不能判断光学合焦。
 */
using System;
using System.Collections.Generic;

sealed class AssistModel {
    // 每项是采样到达的单调时间（毫秒）和纹理值。这里只保存数字，队列里没有图像。
    readonly Queue<KeyValuePair<long,int>> history=new Queue<KeyValuePair<long,int>>();
    public int Score, Peak, Conflicts;
    public bool Valid, Warning;
    // 以窗口内最高分作为 100%，取整到整数百分比。没有有效峰值时返回 0。
    public int Percent {get{return Peak>0 ? (100*Score+Peak/2)/Peak : 0;}}
    PhotoStatus last;
    int sequence=-1;
    long fresh, warnUntil;
    /** @brief 废弃上次的比较基准，等待新序号。 */
    void ClearPeak() {history.Clear(); Score=Peak=0; Valid=false;}

    /**
     * @brief 根据一份 KEY1 快照更新显示数据。只有新采样到达才更新峰值窗口。
     * @param ms 界面启动后经过的毫秒数。使用单调时钟，避免系统时间调整影响有效期。
     */
    public void Update(PhotoStatus s,long ms) {
        bool reset=last==null || last.Boot!=s.Boot;
        bool change=!reset && (last.ClarityOn!=s.ClarityOn || last.Sharpness!=s.Sharpness || last.ClarityCount!=s.ClarityCount);
        int count=(int)((s.AssistWord>>16)&255);
        if(reset){warnUntil=0;sequence=-1;}
        // 冲突计数按 8 位回绕。计数变化或双键同时按住时，保留约 4 秒警告。
        if((!reset && count!=Conflicts) || (s.Flags&3)==3)warnUntil=ms+4000;
        Warning=ms<warnUntil;
        Conflicts=count; last=s;
        // 重启或增强条件变化后清空历史，避免把两种锐化效果放在一起比较。
        if(reset || change)ClearPeak();
        if((s.AssistWord&0x80000000)==0){ClearPeak();sequence=-1;return;}
        int seq=(int)((s.AssistWord>>24)&127);
        // 采样序号只有 7 位。连续 1.5 秒没有新序号，就不再沿用旧峰值。
        if(seq==sequence) {
            if(ms-fresh>=1500)ClearPeak();
            return;
        }
        fresh=ms; sequence=seq;
        Score=(int)(s.AssistWord&65535); Valid=true;
        history.Enqueue(new KeyValuePair<long,int>(ms,Score));
        // 每有新样本就剔除已满 8 秒的记录，再计算剩余样本的峰值。
        while(history.Peek().Key<=ms-8000)history.Dequeue();
        Peak=0;
        foreach(var entry in history)Peak=Math.Max(Peak,entry.Value);
    }
}
