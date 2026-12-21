// 调用发布 DLL 对温度的解析逻辑。仅合成四字节 XU 报文，不打开相机或枚举驱动。
using System;
using System.Reflection;
using SC2336.Uvc;

static class UvcTemperatureTest
{
    static readonly ConstructorInfo Decode=typeof(ChipTemperature).GetConstructor(
        BindingFlags.Instance|BindingFlags.NonPublic,null,new[]{typeof(byte[])},null);

    // 状态和值必须同时有效。无效时确认温度为空，尤其注意区分超量程与真实 0 °C。
    static void Test(int status,int tenths,double? expected)
    {
        byte[] packet={ (byte)tenths,(byte)(tenths>>8),(byte)status,(byte)(status>>8) };
        var t=(ChipTemperature)Decode.Invoke(new object[]{packet});
        if((int)t.Status!=status || t.IsValid!=expected.HasValue || t.Celsius!=expected)
            throw new Exception("Unexpected temperature state "+status+" data "+tenths);
    }
    static int Main()
    {
        for(int n=0;n<=1000;n++)Test(1,n,n/10.0);
        foreach(int n in new[]{-32768,-1,1001,32767})Test(1,n,null);
        foreach(int status in new[]{0,2,3,4,5,6,65535}){
            Test(status,0,null);
            Test(status,199,null);
            Test(status,428,null);
        }
        Console.WriteLine("PASS offline x{0}: SDK XU 1001 valid levels 0..100 C, signed bounds, unavailable and unknown states",IntPtr.Size*8);
        return 0;
    }
}
