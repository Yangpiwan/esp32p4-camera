/**
 * @file  PhotoUsb.cs
 * @brief 打开 J15 接口 2，将诊断请求交给 Windows 的 WinUSB 驱动。
 *
 * 【新人导读】WindowsLink 在 ../J15/WindowsLink.cs 与本文件中分开定义，编译时合为同一个类。
 * UVC 视频和静态图继续由系统相机驱动管理，本类只传输控制请求。
 */
using System;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;

// 保持 WindowsLink 所需的两个接口，与 J15/Updater.cs 分开编译。
interface ILink : IDisposable {
    byte[] Exchange(byte[] request);
    void Reconnect();
}
interface IPreviewTransport {
    byte[] Query(uint op, uint at);
    bool SetColor(byte[] rgb);
}

sealed partial class WindowsLink : IPhotoWire {
    public string Serial { get; private set; }

    // 只打开一台符合 J15 标识的设备。串号来自固件配置，不能用来区分重号的原型板。
    /**
     * @brief 独占打开指定设备的诊断接口，核对 USB 字符串描述符中的串号。
     * @param expectedSerial 为 null 时仍检查串号格式。初始化失败释放本次已打开的句柄。
     */
    public WindowsLink(string expectedSerial) {
        pipeTimeout = 450;
        string path;
        try { path = PathForDevice(); }
        catch (InvalidOperationException) {
            throw new IOException("请只连接一台 SC2336 的 J15 接口，再运行接收器。");
        }
        if (path == null) throw new IOException("未找到 SC2336 的 J15 接口，请检查数据线及固件。");
        try {
            file = CreateFile(path, 0xc0000000, 0, IntPtr.Zero, 3, 0x40000000, IntPtr.Zero);
            if (file.IsInvalid) throw new IOException("无法打开 J15，请先关闭其他拍照接收器或升级工具。");
            Check(WinUsb_Initialize(file, out usb));
            byte[] desc = new byte[256];
            uint n;
            Check(WinUsb_GetDescriptor(usb, 3, 3, 0x409, desc, 256, out n));
            if (n < 4 || n != desc[0] || n % 2 != 0 || desc[1] != 3)
                throw new IOException("设备串号描述符不完整。");
            Serial = Encoding.Unicode.GetString(desc, 2, (int)n - 2);
            if (!Regex.IsMatch(Serial, @"\ASC2336-[A-Za-z0-9_-]{1,48}\z") ||
                (expectedSerial != null && !String.Equals(Serial, expectedSerial, StringComparison.OrdinalIgnoreCase)))
                throw new IOException("设备串号不符合要求，请检查 --serial。");
        } catch { Dispose(); throw; }
    }

    /**
     * @brief 按协议方向同步执行一次控制传输。短读或短写抛出异常。
     * @param value 读 0x67 时为从 0 开始的分片号，读 0x66 时为页号。
     * @param index 读诊断照片时为票号。
     * @param data 由调用方持有。读操作写入此数组，写操作发送数组内所有字节。
     */
    public void Transfer(byte code, ushort value, ushort index, byte[] data) {
        byte direction;
        switch (code) {
            // 0x66 读状态，0x67 取诊断片。0x68 归档确认，0x69 试拍，0x6a 切换增强或请求调焦。
            case 0x66: case 0x67: direction = 0xc0; break;
            case 0x68: case 0x69: case 0x6a: direction = 0x40; break;
            default: throw new ArgumentOutOfRangeException("code");
        }
        var setup = new Setup { type = direction, code = code, value = value,
                                index = index, length = checked((ushort)data.Length) };
        uint n;
        try {
            Check(WinUsb_ControlTransfer(usb, setup, data, setup.length, out n, IntPtr.Zero));
            if (n != setup.length) throw new IOException("传输长度不完整。");
        } catch (IOException ex) {
            throw new IOException(String.Format("J15 0x{0:X2} 失败，请核对按键版固件和连接。{1}", code, ex.Message), ex);
        }
    }
}
