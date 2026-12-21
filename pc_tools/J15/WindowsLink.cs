// 实板适配只编入 BOARD_LAB 版。仅查找单口工程专用接口，不搜索串口，不修改驱动。
// 同一物理连接上，WinUSB 只拥有接口 2，0/1 留给 Windows 摄像头驱动。
#if BOARD_LAB
using System;
using System.IO;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.Threading;
using System.Text;
using System.Diagnostics;

sealed partial class WindowsLink : ILink,IPreviewTransport {
    [StructLayout(LayoutKind.Sequential,Pack=1)]
    struct Setup {public byte type,code;public ushort value,index,length;}
    [DllImport("winusb.dll",SetLastError=true)]
    static extern bool WinUsb_ControlTransfer(IntPtr usb,Setup setup,[In,Out]byte[] data,uint n,out uint count,IntPtr ov);
    bool? preview;
    // 控制传输的缓冲区始终由本次请求持有。未识别旧版时只回退状态查询，不重发写操作。
    public byte[] Query(uint op,uint at){
        if(pipeTimeout!=450u || preview==false || (op!=1 && op!=9 && op!=17))return null;
        var data=new byte[96];uint n;
        var setup=new Setup{type=0xc0,code=(byte)(0x50+op),value=(ushort)at,index=(ushort)(at>>16),length=96};
        if(!WinUsb_ControlTransfer(usb,setup,data,96,out n,IntPtr.Zero)){
            int err=Marshal.GetLastWin32Error();
            if(preview==null && op==1 && (err==31||err==1||err==50||err==87||err==121)){
                preview=false;return null;
            }
            throw new IOException(new Win32Exception(err).Message);
        }
        if(n!=96)throw new IOException("USB 控制应答不完整");
        preview=true;
        return data;
    }
    public bool UsesPreviewControl{get{return preview==true;}}
    public bool SetColor(byte[] rgb){
        if(preview!=true)return false;
        if(rgb.Length!=3||Array.Exists(rgb,b=>b>100))throw new ArgumentException("RGB 参数越界");
        var setup=new Setup{type=0x40,code=0x5a,length=3};uint n;
        Check(WinUsb_ControlTransfer(usb,setup,rgb,3,out n,IntPtr.Zero));
        if(n!=3)throw new IOException("RGB 写入长度错误");
        return true;
    }
    static Guid identifier=new Guid("102E27E4-B896-45E9-A2FD-62521C04B809");
    static IntPtr bad=new IntPtr(-1);
    [StructLayout(LayoutKind.Sequential)]
    struct Entry {public int cb;public Guid type;public uint flags;public IntPtr reserved;}
    [DllImport("setupapi.dll",CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr SetupDiGetClassDevs(ref Guid g,string type,IntPtr hwnd,uint flags);
    [DllImport("setupapi.dll",SetLastError=true)]
    static extern bool SetupDiEnumDeviceInterfaces(IntPtr h,IntPtr info,ref Guid g,uint index,ref Entry data);
    [DllImport("setupapi.dll",CharSet=CharSet.Unicode,SetLastError=true)]
    static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr h,ref Entry e,IntPtr data,uint n,out uint used,IntPtr info);
    [DllImport("setupapi.dll")]static extern bool SetupDiDestroyDeviceInfoList(IntPtr h);
    [DllImport("kernel32.dll",CharSet=CharSet.Unicode,SetLastError=true)]
    static extern SafeFileHandle CreateFile(string path,uint access,uint share,IntPtr sa,uint mode,uint flags,IntPtr template);
    [DllImport("winusb.dll",SetLastError=true)]static extern bool WinUsb_Initialize(SafeFileHandle file,out IntPtr usb);
    [DllImport("winusb.dll")]static extern bool WinUsb_Free(IntPtr usb);
    [DllImport("winusb.dll",SetLastError=true)]
    static extern bool WinUsb_SetPipePolicy(IntPtr usb,byte pipe,uint policy,uint size,ref uint value);
    [DllImport("winusb.dll",SetLastError=true)]
    static extern bool WinUsb_GetDescriptor(IntPtr usb,byte kind,byte index,ushort language,[Out]byte[] data,uint length,out uint count);
    [DllImport("winusb.dll",SetLastError=true)]
    static extern bool WinUsb_WritePipe(IntPtr usb,byte pipe,byte[] data,uint n,out uint count,IntPtr ov);
    [DllImport("winusb.dll",SetLastError=true)]
    static extern bool WinUsb_ReadPipe(IntPtr usb,byte pipe,[Out]byte[] data,uint n,out uint count,IntPtr ov);
    [DllImport("winusb.dll", SetLastError=true)]
    static extern bool WinUsb_QueryDeviceInformation(IntPtr h,uint key,ref uint len,out byte value);
    public byte Speed {get;private set;}
    SafeFileHandle file; IntPtr usb;
    static void Check(bool good){if(!good)throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);}
    // 当前原型板的 USB 串号是配置值，不能用作量产时的独立硬件认证。
    static string PathForDevice(){
        IntPtr h=SetupDiGetClassDevs(ref identifier,null,IntPtr.Zero,0x12);
        Check(h!=bad);
        try{
            string selected=null;
            for(uint i=0;;i++){
                var e=new Entry{cb=Marshal.SizeOf(typeof(Entry))};
                if(!SetupDiEnumDeviceInterfaces(h,IntPtr.Zero,ref identifier,i,ref e)){
                    if(Marshal.GetLastWin32Error()==259)break;
                    Check(false);
                }
                uint length;
                SetupDiGetDeviceInterfaceDetail(h,ref e,IntPtr.Zero,0,out length,IntPtr.Zero);
                if(length<8 || length>65536)throw new IOException("Invalid device path");
                var ptr=Marshal.AllocHGlobal((int)length);
                try{
                    Marshal.WriteInt32(ptr,IntPtr.Size==8?8:6);
                    Check(SetupDiGetDeviceInterfaceDetail(h,ref e,ptr,length,out length,IntPtr.Zero));
                    string path=Marshal.PtrToStringUni(IntPtr.Add(ptr,4));
                    if(selected!=null || path.IndexOf(@"usb#vid_303a&pid_8000&mi_02#",StringComparison.OrdinalIgnoreCase)<0)
                        throw new InvalidOperationException("Require one J15 SC2336 update interface");
                    selected=path;
                }finally{Marshal.FreeHGlobal(ptr);}
            }
            return selected;
        }finally{SetupDiDestroyDeviceInfoList(h);}
    }
    readonly uint pipeTimeout;
    public WindowsLink() : this(false) {}
    public WindowsLink(bool readOnly){
        pipeTimeout=readOnly?450u:12000u;
        int self=Process.GetCurrentProcess().Id;
        if(!readOnly)
        foreach(var p in Process.GetProcesses())using(p){
            if(p.Id!=self && p.ProcessName.StartsWith("amcap",StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("请退出 AMCap 后重试。");
        }
        Open();
    }
    void Open(){
        string path=PathForDevice();
        if(path==null)throw new IOException("J15 WinUSB interface not present");
        try{
            file=CreateFile(path,0xc0000000,0,IntPtr.Zero,3,0x40000000,IntPtr.Zero);
            Check(!file.IsInvalid);
            Check(WinUsb_Initialize(file,out usb));
            uint count;
            byte[] desc=new byte[256];
            Check(WinUsb_GetDescriptor(usb,3,3,0x409,desc,256,out count));
            if(count<4 || count!=desc[0] || desc[1]!=3 || Encoding.Unicode.GetString(desc,2,(int)count-2)!="SC2336-ED6325")
                throw new InvalidOperationException("Serial mismatch");
            uint speedLen=1;byte speed;Check(WinUsb_QueryDeviceInformation(usb,1,ref speedLen,out speed));Speed=speed;
            if(speed!=3)throw new IOException("请将 J15 接到高速 USB 数据口");
            uint timeout=pipeTimeout;
            Check(WinUsb_SetPipePolicy(usb,0x02,3,4,ref timeout));
            Check(WinUsb_SetPipePolicy(usb,0x82,3,4,ref timeout));
        }catch{Dispose();throw;}
    }
    public byte[] Exchange(byte[] request){
        if(request.Length!=4096)throw new ArgumentException("Record length");
        byte[] response=new byte[512];
        uint n;
        Check(WinUsb_WritePipe(usb,2,request,4096,out n,IntPtr.Zero));
        if(n!=4096)throw new IOException("Short USB write");
        Check(WinUsb_ReadPipe(usb,0x82,response,512,out n,IntPtr.Zero));
        if(n!=96)throw new IOException("Short USB response");
        Array.Resize(ref response,96);
        return response;
    }
    public void Reconnect(){
        Dispose();
        Thread.Sleep(1600);
        for(int i=0;i<45;i++){
            try{Open();return;}catch(IOException){Thread.Sleep(500);}
        }
        throw new IOException("Re-enumeration timeout, inspect active version before retry");
    }
    public void Dispose(){
        if(usb!=IntPtr.Zero){WinUsb_Free(usb);usb=IntPtr.Zero;}
        if(file!=null){file.Dispose();file=null;}
    }
}
#endif
