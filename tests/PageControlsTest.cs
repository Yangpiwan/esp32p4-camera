// 离线验证滑条百分比与分页面复位。只用内存对象模拟系统控制，禁止枚举设备。
using System;
using System.Collections.Generic;
using System.IO;
using SC2336.Uvc;
using Id=SC2336.Uvc.ControlId;
using S=SC2336.Uvc.StandardControls;

static class PageControlsTest
{
    // 一组来自 ED6325 的实际范围，索引 6 是 Windows 独立颜色项，设备无此属性。
    static readonly int[,] Limits={
        {-128,127,1,0},{0,255,1,128},{-18000,18000,100,0},{0,255,1,128},{0,255,1,52},{1,500,1,100},
        {0,0,0,0},{2600,10000,100,5700},{0,4,1,0},{0,192,1,0},{-11,-5,1,-6},
        {-10,10,1,0},{-10,10,1,0},{-180,180,1,0},{0,200,25,100}
    };
    class Fake : S.IAMVideoProcAmp,S.IAMCameraControl
    {
        public readonly int[] Values=new int[15];
        public readonly List<Id> Writes=new List<Id>();
        public bool Ae,Awb,NoPtz,Fail;
        public Fake(){for(int i=0;i<Values.Length;i++)Values[i]=Limits[i,3];}
        static int Camera(int n){return n==4?10:n+11;}
        public int GetRange(int n,out int lo,out int hi,out int step,out int def,out int caps)
        {
            lo=Limits[n,0]; hi=Limits[n,1]; step=Limits[n,2]; def=Limits[n,3]; caps=n==7||n==10?3:2;
            return NoPtz && n>=11 ? unchecked((int)0x80070490):0;
        }
        public int Get(int n,out int value,out int flags)
        {
            flags=(n==7 && Awb || n==10 && Ae)?1:2; value=Values[n]; return 0;
        }
        public int Set(int n,int value,int flags)
        {
            Writes.Add((Id)n);
            if(Fail)return unchecked((int)0x8007001F);
            if(n==7)Awb=flags==1;
            if(n==10)Ae=flags==1;
            if(n==9 && Ae) {
                if(value==0)return 0;
                Ae=false;
            }
            if(n==14 && value<=100)Values[11]=Values[12]=0;
            Values[n]=value;
            return 0;
        }
        int S.IAMCameraControl.GetRange(int n,out int a,out int b,out int c,out int d,out int e)
        {return GetRange(Camera(n),out a,out b,out c,out d,out e);}
        int S.IAMCameraControl.Get(int n,out int v,out int f){return Get(Camera(n),out v,out f);}
        int S.IAMCameraControl.Set(int n,int v,int f){return Set(Camera(n),v,f);}
    }
    // 可选设备扩展。每次扩展读取核对 GUID、节点号、只读方向和长度。
    sealed class ColorDevice : Fake,Sc2336Xu.IKsTopologyInfo,Sc2336Xu.IKsControl
    {
        public int memory=137,requests,hr;
        public bool shortRead;
        public int get_NumCategories(out uint n){n=0;return -1;}
        public int get_Category(uint i,out Guid g){g=Guid.Empty;return -1;}
        public int get_NumConnections(out uint n){n=0;return -1;}
        public int get_ConnectionInfo(uint i,IntPtr p){return -1;}
        public int get_NodeName(uint i,IntPtr p,uint n,out uint actual){actual=0;return -1;}
        public int get_NumNodes(out uint n){n=2;return 0;}
        public int get_NodeType(uint i,out Guid g){g=i==1?Sc2336Xu.ExtensionId:Guid.Empty;return 0;}
        public int KsProperty(ref Sc2336Xu.NodeProperty p,uint size,byte[] bytes,uint length,out uint actual)
        {
            Check(p.set==Sc2336Xu.ExtensionId && p.flags==0x10000001 && p.node==1,"Unexpected XU direction or node");
            actual=length;
            if(p.selector==4 || p.selector==5)return 0;
            Check(p.selector==8 && length==1 && bytes.Length==1,"Unexpected XU selector or length");
            ++requests;
            if(shortRead)actual=0;
            bytes[0]=(byte)memory;
            return hr;
        }
    }
    static void TestColor()
    {
        var f=new ColorDevice();
        using(var s=S.Attach(f)){
            s.SetManual(Id.Saturation,137);
            Check(!s.SetColorEnabled(false) && f.Values[3]==0 && f.requests==0,"Probe on disable");
        }
        using(var s=S.Attach(f)){
            Check(s.SetColorEnabled(true) && f.Values[3]==137 && f.requests==1,"Lost device memory on new connection");
            Check(s.SetColorEnabled(true) && f.requests==1,"Probe on idempotent color enable");
            s.SetColorEnabled(false);
            f.memory=211;
            Check(s.SetColorEnabled(true) && f.Values[3]==211,"Local cache overrode device");
            using(var xu=Sc2336Xu.Attach(f)){
                foreach(int n in new[]{1,128,255}){f.memory=n;Check(xu.GetLastSaturation()==n,"XU8 value");}
                f.memory=0;
                Throws<InvalidDataException>(()=>xu.GetLastSaturation());
                s.SetColorEnabled(false);
                Check(s.SetColorEnabled(true) && f.Values[3]==211,"Invalid zero fallback");
                f.memory=137; f.shortRead=true;
                Throws<IOException>(()=>xu.GetLastSaturation());
                s.SetColorEnabled(false);
                Check(s.SetColorEnabled(true) && f.Values[3]==211,"Short XU8 fallback");
                f.shortRead=false;f.hr=unchecked((int)0x80070490);
                Throws<NotSupportedException>(()=>xu.GetLastSaturation());
                s.SetColorEnabled(false);
                Check(s.SetColorEnabled(true) && f.Values[3]==211,"Legacy XU fallback");
            }
        }
        f.Values[3]=0;
        using(var s=S.Attach(f))
            Check(s.SetColorEnabled(true) && f.Values[3]==128,"Legacy new connection fallback");
        Console.WriteLine("PASS XU8 GET only, 137 reconnect, board priority, missing/invalid/short XU8, legacy default");
    }
    static void Check(bool ok,string msg){if(!ok)throw new Exception(msg);}
    static void Throws<T>(Action fn) where T:Exception
    {
        try{fn();}catch(T){return;}
        throw new Exception("Missing "+typeof(T).Name);
    }
    // 验证所有原生档位都可通过带小数的滑条往返，不强求整数百分比有足够分辨率。
    static int TestRanges(S s)
    {
        int total=0;
        foreach(Id id in Enum.GetValues(typeof(Id))){
            var r=s.GetRange(id);
            double previous=-1;
            for(int n=r.Minimum;n<=r.Maximum;n+=r.Step){
                double p=PageControls.ToPosition(r,n);
                Check(p>previous && p<=100 && PageControls.FromPosition(r,p)==n,id+" native round trip");
                previous=p;++total;
            }
            int last=r.Minimum;
            for(int p=0;p<=100;p++){
                int n=PageControls.FromPosition(r,p);
                Check(n>=last && r.Allows(n),id+" step"); last=n;
            }
            Check(PageControls.FromPosition(r,0)==r.Minimum && PageControls.FromPosition(r,100)==r.Maximum,id+" ends");
            Check(PageControls.ReadSlider(s,id).Position==(r.DefaultValue==r.Minimum?0:50),id+" default");
        }
        var wb=s.GetRange(Id.WhiteBalance);
        Throws<ArgumentOutOfRangeException>(()=>PageControls.ToPosition(wb,5701));
        foreach(double p in new[]{-0.1,100.1,double.NaN,double.PositiveInfinity})
            Throws<ArgumentOutOfRangeException>(()=>PageControls.FromPosition(wb,p));
        return total;
    }
    static int Main()
    {
        TestColor();
        var f=new Fake();
        using(var s=S.Attach(f)){
            int count=TestRanges(s);
            Check(f.Writes.Count==0,"Mapping caused a SET");
            f.Awb=true; f.Values[7]=8300;f.Values[9]=42;f.Values[10]=-9;
            Check(PageControls.AfterStreamStarted(s).Automatic && f.Ae && f.Awb,"Enable AE");
            PageControls.AfterStreamStarted(s);
            Check(f.Writes.Count==1 && f.Writes[0]==Id.Exposure,"Duplicate startup or changed WB");
            foreach(Id id in new[]{Id.WhiteBalance,Id.Exposure,Id.Gain}){
                var a=PageControls.ReadSlider(s,id);
                Check(a.Automatic && a.Position==50 && a.Value==f.Values[(int)id],"Automatic "+id);
            }
            f.Values[3]=0;f.Values[4]=220;f.Values[5]=111;f.Values[8]=3;f.Values[14]=125;f.Values[11]=4;f.Values[13]=-81;
            f.Writes.Clear();
            PageControls.ResetProcAmp(s);
            Check(f.Ae && f.Awb && f.Values[3]==0 && f.Values[4]==52 && f.Values[5]==100 && f.Values[8]==0 &&
                f.Values[13]==-81 && f.Writes.Count==3,"Image reset touched an automatic control, color switch or PTZ");
            PageControls.ResetCamera(s);
            Check(f.Ae && f.Awb && f.Values[14]==100 && f.Values[11]==0 && f.Values[13]==0 &&
                f.Values[7]==8300 && f.Values[9]==42 && f.Values[10]==-9,"Camera reset touched AE or AWB");
            f.Writes.Clear();
            PageControls.ResetCamera(s);PageControls.ResetProcAmp(s);
            Check(f.Writes.Count==0,"Idempotency");
            s.SetManual(Id.Gain,0);
            Check(!f.Ae && f.Values[9]==0,"Explicit gain 0");
            f.Awb=false;f.Values[9]=16;f.Values[13]=22;
            PageControls.ResetCamera(s);
            Check(!f.Ae && !f.Awb && f.Values[9]==16 && f.Values[7]==8300 && f.Values[10]==-6,"Manual camera page");
            PageControls.ResetProcAmp(s);
            Check(!f.Ae && !f.Awb && f.Values[9]==0 && f.Values[7]==5700,"Manual image page");
            // AE 与 AWB 独立组合。两种组合刚好各有一组受保护值。
            foreach(bool autoExposure in new[]{true,false}){
                f.Ae=autoExposure;f.Awb=!autoExposure;
                f.Values[10]=-8;f.Values[9]=23;f.Values[7]=3800;
                PageControls.ResetProcAmp(s);PageControls.ResetCamera(s);
                Check(f.Ae==autoExposure && f.Awb!=autoExposure &&
                    f.Values[10]==(autoExposure?-8:-6) && f.Values[9]==(autoExposure?23:0) &&
                    f.Values[7]==(autoExposure?5700:3800),"Mixed modes");
            }
            f.NoPtz=true;f.Values[10]=-8;
            PageControls.ResetCamera(s);
            Check(f.Values[10]==-6,"Missing PTZ");
            f.Fail=true;f.Values[0]=20;f.Values[1]=80;f.Writes.Clear();
            Throws<IOException>(()=>PageControls.ResetProcAmp(s));
            Check(f.Writes.Count==1 && f.Values[1]==80,"Unexpected retry");
            Console.WriteLine("PASS offline x{0}, {1} native levels, startup AE, automatic and manual page scope, mono, explicit zero gain, missing PTZ, error stop",IntPtr.Size*8,count);
        }
        return 0;
    }
}
