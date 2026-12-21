// 命令行示例不依赖图形框架，默认使用模拟数据。--device 只读自动模式与温度。
using System;
using System.Runtime.InteropServices;
class Program
{
    static void Check(int rc) {
        if(rc!=0)throw new InvalidOperationException(rc+" "+Marshal.PtrToStringAnsi(Camera.ErrorText(rc)));
    }
    static void Expect(bool value) {
        if(!value)throw new InvalidOperationException("unexpected control state");
    }
    static int Main(string[] args) {
        bool demo=args.Length==0 || (args.Length==1 && args[0]=="--self-test");
        if(!demo && (args.Length!=1 || args[0]!="--device"))return 2;
        IntPtr h=IntPtr.Zero;
        Expect(Camera.Version()==0x10600);
        Check(demo?Camera.OpenDemo(out h):Camera.Open(IntPtr.Zero,out h));
        try {
            Expect(Camera.IsDemo(h)==(demo?1:0));
            int v,mode;
            Check(Camera.Get(h,Camera.EXPOSURE,out v,out mode));
            Console.WriteLine("{0} exposure={1} AE={2}",demo?"SIMULATION":"DEVICE",v,mode);
            int rc=Camera.GetTemperature(h,out v,out mode);
            if(rc==0)Console.WriteLine("P4 {0:F1} C",v/10.0);
            else if(rc==-12 && !demo)Console.WriteLine("temperature unavailable, state={0}",mode);
            else Check(rc);
            if(demo) {
                Expect(v==367 && mode==1);
                Camera.Range range;
                Check(Camera.GetRange(h,Camera.WB,out range));
                Expect(range.Default==5700 && range.SupportsAuto==1);
                Check(Camera.SetAuto(h,Camera.WB,1));
                Expect(Camera.SetRGB(h,49,50,55)==-7);
                Check(Camera.SetAuto(h,Camera.WB,0));
                Check(Camera.SetRGB(h,49,50,55));
                int r,g,b;
                Check(Camera.GetRGB(h,out r,out g,out b));
                Expect(r==49 && g==50 && b==55);
                Check(Camera.Set(h,Camera.SATURATION,137));
                Check(Camera.SetColorEnabled(h,0));
                Check(Camera.SetColorEnabled(h,1));
                Check(Camera.Get(h,Camera.SATURATION,out v,out mode));
                Expect(v==137);
            }
        } finally { Check(Camera.Close(h)); }
        Console.WriteLine("PASS C# {0}-bit {1}",8*IntPtr.Size,demo?"SIMULATION":"read");
        return 0;
    }
}
