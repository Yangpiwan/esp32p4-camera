// 只使用此进程中的模拟筛选器，无硬件访问。
using System;
using System.Threading;
using System.Runtime.InteropServices;
using System.IO;
using SC2336.Uvc;
using S=SC2336.Uvc.StandardControls;
using D=SC2336.Uvc.StandardControls.FrequencyData;
sealed class Fake:S.IAMVideoProcAmp,S.IAMCameraControl,S.IKsPropertySet,S.IKsControl {
    public int mode=1,exposure=-5,wbMode=1,wb=5700,brightness=0,freq=1,sets=0;
    public bool ignore,failFreq,shortReply,ksOnly,readOnly;
    public int GetRange(int id,out int min,out int max,out int step,out int def,out int caps){
        min=-128;max=127;step=1;def=0;caps=2;
        if(id==7){min=2600;max=10000;step=100;def=5700;caps=3;} return 0;}
    public int Get(int id,out int val,out int flags){
        val=id==7 ? wb:id==0?brightness:0;flags=id==7?wbMode:2;return 0;}
    public int Set(int id,int val,int flags){
        ++sets;
        if(ignore)return 0;
        if(id==7){wb=val;wbMode=flags;}
        if(id==0)brightness=val;
        return 0;}
    int S.IAMCameraControl.GetRange(int id,out int min,out int max,out int step,out int def,out int caps){
        min=-11;max=-5;step=1;def=-6;caps=3;return id==4?0:-1;}
    int S.IAMCameraControl.Get(int id,out int val,out int flags){val=exposure;flags=mode;return id==4?0:-1;}
    int S.IAMCameraControl.Set(int id,int val,int flags){++sets;mode=flags;exposure=val;return id==4?0:-1;}
    public int QuerySupported(ref Guid set,uint id,out uint support){support=readOnly?1u:3u;return ksOnly?-1:0;}
    public int Get(ref Guid set,uint id,ref D input,uint len,ref D data,uint size,out uint copied){
        copied=shortReply?28u:40u;data.flags=0;data.value=freq;
        return input.operation==1 && input.id==13 && input.flags==0 && len==40 && size==40 ? 0 : -1;}
    public int Set(ref Guid set,uint id,ref D input,uint len,ref D data,uint size){
        ++sets;
        if(input.operation!=2 || input.flags!=2 || input.id!=13 || len!=40 || size!=40 || failFreq)return -1;
        freq=input.value;return 0;}
    public int KsProperty(ref D input,uint len,ref D data,uint size,out uint copied){
        Guid set=input.set;copied=0;
        return input.operation==1? Get(ref set,input.id,ref input,len,ref data,size,out copied):Set(ref set,input.id,ref input,len,ref data,size);}
}
class Mock {
    static void Check(bool predicate){if(!predicate)throw new Exception("Unexpected result.");}
    static void Throws<T>(Action action) where T:Exception {
        try{action();}catch(T){return;}throw new Exception("Expected "+typeof(T).Name);}
    static void Main(){
        Check(Marshal.SizeOf(typeof(D))==40);
        Fake f=new Fake();
        S s=S.Attach(f);
        foreach(ControlId id in Enum.GetValues(typeof(ControlId)))s.Get(id);
        Check(s.GetPowerLine()==PowerLineFrequency.Hz50);
        Throws<ArgumentOutOfRangeException>(()=>s.SetManual(ControlId.Exposure,-12));
        Throws<ArgumentOutOfRangeException>(()=>s.SetManual(ControlId.WhiteBalance,5550));
        Throws<ArgumentOutOfRangeException>(()=>s.SetManual((ControlId)6,1));
        Throws<ArgumentOutOfRangeException>(()=>s.SetPowerLine((PowerLineFrequency)3));
        Throws<InvalidOperationException>(()=>s.SetManual(ControlId.Gain,0));
        Throws<NotSupportedException>(()=>s.SetAutomatic(ControlId.Gain,true));
        Check(f.sets==0);
        Check(!s.SetAutomatic(ControlId.Exposure,false).Automatic && f.exposure==-5);
        Check(!s.SetManual(ControlId.Gain,0).Automatic);
        Check(s.SetManual(ControlId.Exposure,-6).Value==-6);
        Check(s.SetAutomatic(ControlId.Exposure,true).Automatic);
        Check(!s.SetManual(ControlId.WhiteBalance,5800).Automatic && f.wb==5800);
        Check(s.SetAutomatic(ControlId.WhiteBalance,true).Automatic);
        Check(s.SetManual(ControlId.Brightness,1).Value==1);
        Check(s.SetPowerLine(PowerLineFrequency.Hz60)==PowerLineFrequency.Hz60);
        int writes=f.sets;
        f.ignore=true; Throws<IOException>(()=>s.SetManual(ControlId.Brightness,2));
        Check(f.sets==++writes);
        f.failFreq=true; Throws<IOException>(()=>s.SetPowerLine(PowerLineFrequency.Hz50));
        Check(f.sets==++writes);
        f.shortReply=true; Throws<InvalidDataException>(()=>s.GetPowerLine());
        var t=new Thread(()=>Throws<InvalidOperationException>(()=>s.Get(ControlId.Gamma)));
        t.Start(); t.Join();
        s.Dispose();Throws<ObjectDisposedException>(()=>s.Get(ControlId.Hue));
        using(var ks=S.Attach(new Fake{ksOnly=true})){Check(ks.SetPowerLine(PowerLineFrequency.Hz60)==PowerLineFrequency.Hz60);}
        using(var ro=S.Attach(new Fake{readOnly=true})){Throws<NotSupportedException>(()=>ro.SetPowerLine(PowerLineFrequency.Hz60));}
        Console.WriteLine("PASS {0}bit simulated controls, 10 GETs, WB/AE Lock, range/step/invalid id, KS fallback, flags=0, failed SET, short GET, no retry, COM thread, dispose.",IntPtr.Size*8);
    }
}
