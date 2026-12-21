// 直接调用原生库，WinForms/WPF 可复用此文件。所有操作放在同一线程，关闭后释放回调。
using System;
using System.Runtime.InteropServices;
public static class Camera
{
    const string Lib="SC2336_Camera.dll";
    public const int BRIGHTNESS=0, CONTRAST=1, HUE=2, SATURATION=3, SHARPNESS=4, GAMMA=5, WB=6, BACKLIGHT=7, GAIN=8, EXPOSURE=9, ZOOM=10, PAN=11, TILT=12, ROLL=13, FREQUENCY=14, LOW_LIGHT=15;
    [StructLayout(LayoutKind.Sequential)]
    public struct Range { public int Min,Max,Step,Default,SupportsAuto; }
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate int Transfer(IntPtr user,byte type,byte request,ushort value,ushort index,IntPtr data,ushort length,uint timeoutMs);
    // Open 的 device_utf8 为以零结尾的 UTF-8 路径指针，自动选择唯一设备时传 IntPtr.Zero。
    // 使用 OpenUvc 时保持 Transfer 强引用至 Close。ErrorText 返回静态 ASCII 字符串，无需释放。
    [DllImport(Lib, EntryPoint="Camera_Version", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern uint Version();
    [DllImport(Lib, EntryPoint="Camera_ErrorText", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern IntPtr ErrorText(int code);
    [DllImport(Lib, EntryPoint="Camera_LastNativeError", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int LastNativeError(IntPtr h);
    [DllImport(Lib, EntryPoint="Camera_Open", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int Open(IntPtr device_utf8, out IntPtr output);
    [DllImport(Lib, EntryPoint="Camera_AttachDirectShow", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int AttachDirectShow(IntPtr source_filter, out IntPtr output);
    [DllImport(Lib, EntryPoint="Camera_OpenUvc", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int OpenUvc(Transfer transfer, IntPtr user, byte vc_interface, out IntPtr output);
    [DllImport(Lib, EntryPoint="Camera_OpenDemo", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int OpenDemo(out IntPtr output);
    [DllImport(Lib, EntryPoint="Camera_IsDemo", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int IsDemo(IntPtr h);
    [DllImport(Lib, EntryPoint="Camera_Close", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int Close(IntPtr h);
    [DllImport(Lib, EntryPoint="Camera_GetRange", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetRange(IntPtr h, int id, out Range output);
    [DllImport(Lib, EntryPoint="Camera_Get", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int Get(IntPtr h, int id, out int value, out int automatic);
    [DllImport(Lib, EntryPoint="Camera_Set", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int Set(IntPtr h, int id, int value);
    [DllImport(Lib, EntryPoint="Camera_SetAuto", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int SetAuto(IntPtr h, int id, int enabled);
    [DllImport(Lib, EntryPoint="Camera_SetColorEnabled", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int SetColorEnabled(IntPtr h, int enabled);
    [DllImport(Lib, EntryPoint="Camera_GetLastSaturation", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetLastSaturation(IntPtr h, out int level);
    [DllImport(Lib, EntryPoint="Camera_GetRGB", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetRGB(IntPtr h, out int red, out int green, out int blue);
    [DllImport(Lib, EntryPoint="Camera_SetRGB", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int SetRGB(IntPtr h, int red, int green, int blue);
    [DllImport(Lib, EntryPoint="Camera_GetTemperature", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetTemperature(IntPtr h, out int tenths, out int state);
    [DllImport(Lib, EntryPoint="Camera_GetVoltage", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetVoltage(IntPtr h, out int mv, out int state);
    [DllImport(Lib, EntryPoint="Camera_GetCurrent", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetCurrent(IntPtr h, out int ma, out int state);
    [DllImport(Lib, EntryPoint="Camera_GetPersistence", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetPersistence(IntPtr h, out uint flags);
    [DllImport(Lib, EntryPoint="Camera_GetNotificationCounts", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int GetNotificationCounts(IntPtr h, out int wb, out int ae);
    [DllImport(Lib, EntryPoint="Camera_ResetPage", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int ResetPage(IntPtr h, int page);
    [DllImport(Lib, EntryPoint="Camera_RestoreDefaults", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int RestoreDefaults(IntPtr h);
    [DllImport(Lib, EntryPoint="Camera_ToSlider", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int ToSlider(IntPtr h, int id, int value, out int position);
    [DllImport(Lib, EntryPoint="Camera_FromSlider", CallingConvention=CallingConvention.Cdecl, ExactSpelling=true)]
    public static extern int FromSlider(IntPtr h, int id, int position, out int value);
}
