// 只读对照Windows当前PnP设备与DirectShow注册，诊断连接在哪一层缺失。
// SetupAPI只获取设备信息集合；本模块不打开设备句柄、不建采集图表、不安装驱动。
using System;
using System.Collections;
using System.Collections.Generic;
using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;

sealed class NativeDeviceIdentity
{
    public string Name = "", Path = "";
    public bool IsCamera { get { return NativeDeviceDiagnostics.HasId(Path, "8000"); } }
    public object ToData() { return NativeJson.Object("name", Name, "path", Path, "matches_camera", IsCamera); }
}

sealed class NativePnpDevice
{
    public string InstanceId = "", Name = "", DeviceClass = "", Service = "", HardwareIds = "";
    public bool StatusKnown;
    public uint StatusFlags, ProblemCode;
    public object ToData() { return NativeJson.Object("instance_id", InstanceId, "name", Name, "class", DeviceClass, "service", Service,
        "hardware_ids", HardwareIds, "present", true, "status_known", StatusKnown, "status_flags", StatusKnown ? (object)StatusFlags : null,
        "problem_code", StatusKnown ? (object)ProblemCode : null); }
}

sealed class NativeDeviceReport
{
    public string PnpStatus = "not_run", DirectShowStatus = "not_run", PnpError = "", DirectShowError = "";
    public readonly string CreatedUtc = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
    public readonly List<NativePnpDevice> PnpDevices = new List<NativePnpDevice>();
    public readonly List<NativeDeviceIdentity> DirectShowDevices = new List<NativeDeviceIdentity>();
    public readonly List<string> Warnings = new List<string>();
    public bool CameraOpened { get { return false; } }
    public bool VideoVerified { get { return false; } }
    public object ToData()
    {
        var pnp = new List<object>(); foreach (NativePnpDevice device in PnpDevices) pnp.Add(device.ToData());
        var video = new List<object>(); foreach (NativeDeviceIdentity device in DirectShowDevices) video.Add(device.ToData());
        return NativeJson.Object("schema", "p4x-windows-connection-v1", "source", "windows_pnp_directshow_registration", "created_utc", CreatedUtc,
            "host", NativeDeviceDiagnostics.HostData(), "pnp_status", PnpStatus, "pnp_error", PnpError, "pnp_devices", pnp,
            "directshow_status", DirectShowStatus, "directshow_error", DirectShowError, "directshow_devices", video, "warnings", Warnings,
            "diagnosis", NativeDeviceDiagnostics.Classify(this), "message", NativeDeviceDiagnostics.Explain(this), "camera_opened", false,
            "graph_opened", false, "video_verified", false, "scope", "Device presence/registration only; no video stream or USB throughput tested.");
    }
}

static class NativeDeviceDiagnostics
{
    internal static bool HasId(string value, string product) { return value != null && value.IndexOf("vid_303a&pid_" + product, StringComparison.OrdinalIgnoreCase) >= 0; }
    internal static string ErrorText(Exception error)
    {
        string text = error.Message + " [HRESULT 0x" + unchecked((uint)Marshal.GetHRForException(error)).ToString("X8") + "]";
        var com = error as COMException;
        if (com != null && com.ErrorCode == unchecked((int)0x80040154)) text += "；系统COM组件未注册，请检查当前" + (IntPtr.Size * 8) + "位DirectShow/Sample Grabber组件。Win7需SP1和.NET4或兼容4.x。";
        return text;
    }

    // 调用方拥有传入moniker；这里只复制身份，不保留或释放设备对象。
    internal static NativeDeviceReport Collect(List<NativeDevice> devices, List<string> warnings, Exception enumerationError)
    {
        var report = new NativeDeviceReport { DirectShowStatus = enumerationError == null ? "success" : "failed",
            DirectShowError = enumerationError == null ? "" : ErrorText(enumerationError) + "\n" + enumerationError.ToString() };
        foreach (NativeDevice device in devices) report.DirectShowDevices.Add(new NativeDeviceIdentity { Name = device.Name, Path = device.Path });
        report.Warnings.AddRange(warnings);
        try { report.PnpDevices.AddRange(NativePnpInventory.Read(report.Warnings)); report.PnpStatus = "success"; }
        catch (Exception error) { report.PnpStatus = "failed"; report.PnpError = ErrorText(error) + "\n" + error.ToString(); }
        return report;
    }

    internal static NativeDeviceReport Collect()
    {
        var devices = new List<NativeDevice>(); var warnings = new List<string>(); Exception failure = null;
        try { devices = NativeDevice.Enumerate(warnings); }
        catch (Exception error) { failure = error; }
        try { return Collect(devices, warnings, failure); }
        finally { foreach (NativeDevice device in devices) device.Dispose(); }
    }

    internal static string Classify(NativeDeviceReport report)
    {
        if (report.DirectShowStatus == "failed") return "directshow_enumeration_failed";
        foreach (NativeDeviceIdentity device in report.DirectShowDevices) if (device.IsCamera) return "camera_registered";
        if (report.PnpStatus != "success") return "pnp_query_failed";
        bool cmos = false, serial = false, camera = false, problem = false;
        foreach (NativePnpDevice device in report.PnpDevices)
        {
            if (HasId(device.InstanceId + ";" + device.HardwareIds, "8000")) { camera = true; problem |= device.StatusKnown && device.ProblemCode != 0; }
            cmos |= HasId(device.InstanceId + ";" + device.HardwareIds, "4010");
            serial |= device.DeviceClass.Equals("Ports", StringComparison.OrdinalIgnoreCase) && device.InstanceId.StartsWith("USB\\", StringComparison.OrdinalIgnoreCase);
        }
        if (camera) return problem ? "camera_pnp_problem" : "camera_not_registered_directshow";
        if (cmos) return "cmos_firmware_detected";
        if (serial) return "serial_only_no_camera";
        return report.DirectShowDevices.Count > 0 ? "other_cameras_only" : "camera_usb_not_present";
    }

    internal static string Explain(NativeDeviceReport report)
    {
        switch (Classify(report))
        {
            case "camera_registered": return "已找到P4 Function EV SC2336 Camera；默认1080p30，点开始预览后才打开视频。" + (report.PnpStatus == "failed" ? " PnP附加查询失败，可导出诊断。" : "");
            case "directshow_enumeration_failed": return "系统视频设备枚举失败：" + report.DirectShowError.Split('\n')[0] + "。请导出连接诊断。";
            case "pnp_query_failed": return "未找到Camera视频注册项，PnP查询也失败，尚不能判断USB是否连接。请导出连接诊断。";
            case "camera_pnp_problem": return "系统已见Camera 303A:8000，但PnP报告设备问题，尚无DirectShow视频项。请在设备管理器核对驱动/禁用状态并导出诊断。";
            case "camera_not_registered_directshow": return "USB已识别Camera 303A:8000，但尚未注册为系统视频设备。请核对系统UVC驱动，稍候刷新；虚拟机需将设备独占交给当前系统。";
            case "cmos_firmware_detected": return "当前USB识别为CMOS 303A:4010，未发现Camera 303A:8000。请核对板卡及Camera固件，再连接USB2.0数据口；CMOS接收器与本程序不同。";
            case "serial_only_no_camera": return "仅见USB串口候选，未见Camera 303A:8000；串口不等于视频连接。请核对DEBUG与USB2.0数据口，接好后刷新。";
            case "other_cameras_only": return "系统有其他视频设备，但未发现P4 Function EV SC2336 Camera 303A:8000。请连接Camera的USB2.0数据口并刷新；列表中的其他摄像头不代表本板通过。";
            default: return "当前系统未见Camera 303A:8000。请核对Camera固件、USB2.0数据线及虚拟机USB归属，连接后刷新；可导出连接诊断。";
        }
    }

    internal static object HostData()
    {
        string executable = System.Reflection.Assembly.GetExecutingAssembly().Location, hash = "";
        try { using (var stream = File.OpenRead(executable)) using (var algorithm = SHA256.Create()) hash = BitConverter.ToString(algorithm.ComputeHash(stream)).Replace("-", "").ToLowerInvariant(); }
        catch (Exception error) { hash = "unavailable: " + error.Message; }
        return NativeJson.Object("os_version_api", Environment.OSVersion.VersionString, "process_bits", IntPtr.Size * 8,
            "os_64bit", Environment.Is64BitOperatingSystem, "clr", Environment.Version.ToString(), "executable", executable, "executable_sha256", hash);
    }
}

static class NativePnpInventory
{
    const uint PresentAllClasses = 0x2 | 0x4;
    [StructLayout(LayoutKind.Sequential)]
    struct DeviceInfo { public uint Size; public Guid ClassGuid; public uint DevInst; public UIntPtr Reserved; }
    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr SetupDiGetClassDevsW(IntPtr guid, string enumerator, IntPtr parent, uint flags);
    [DllImport("setupapi.dll", SetLastError = true)] static extern bool SetupDiEnumDeviceInfo(IntPtr set, uint index, ref DeviceInfo info);
    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool SetupDiGetDeviceInstanceIdW(IntPtr set, ref DeviceInfo info, StringBuilder id, uint capacity, out uint needed);
    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool SetupDiGetDeviceRegistryPropertyW(IntPtr set, ref DeviceInfo info, uint property, out uint type, byte[] buffer, uint capacity, out uint needed);
    [DllImport("setupapi.dll", SetLastError = true)] static extern bool SetupDiDestroyDeviceInfoList(IntPtr set);
    [DllImport("cfgmgr32.dll")] static extern uint CM_Get_DevNode_Status(out uint status, out uint problem, uint devInst, uint flags);

    // 属性缺失是可选信息；其他错误保存为warning。缓冲上限64KiB，设备集合由本函数归还。
    static string Property(IntPtr set, ref DeviceInfo info, uint property, List<string> warnings)
    {
        uint type, needed;
        var buffer = new byte[1024];
        if (!SetupDiGetDeviceRegistryPropertyW(set, ref info, property, out type, buffer, (uint)buffer.Length, out needed))
        {
            int error = Marshal.GetLastWin32Error();
            if (error == 13) return "";
            if (error == 122 && needed > 0 && needed <= 65536) {
                buffer = new byte[needed];
                if (SetupDiGetDeviceRegistryPropertyW(set, ref info, property, out type, buffer, (uint)buffer.Length, out needed))
                    return Encoding.Unicode.GetString(buffer, 0, (int)Math.Min(needed, buffer.Length)).TrimEnd('\0').Replace('\0', ';');
                error = Marshal.GetLastWin32Error();
            }
            warnings.Add("PnP property=" + property + " Win32=" + error); return "";
        }
        return Encoding.Unicode.GetString(buffer, 0, (int)Math.Min(needed, buffer.Length)).TrimEnd('\0').Replace('\0', ';');
    }

    internal static List<NativePnpDevice> Read(List<string> warnings)
    {
        IntPtr set = SetupDiGetClassDevsW(IntPtr.Zero, null, IntPtr.Zero, PresentAllClasses);
        if (set == new IntPtr(-1)) throw new Win32Exception(Marshal.GetLastWin32Error(), "读取当前PnP设备集合失败");
        var result = new List<NativePnpDevice>();
        try {
            for (uint index = 0; ; index++) {
                var info = new DeviceInfo { Size = (uint)Marshal.SizeOf(typeof(DeviceInfo)) };
                if (!SetupDiEnumDeviceInfo(set, index, ref info)) {
                    int error = Marshal.GetLastWin32Error();
                    if (error == 259) break;
                    throw new Win32Exception(error, "枚举当前PnP设备失败");
                }
                var id = new StringBuilder(1024); uint needed;
                if (!SetupDiGetDeviceInstanceIdW(set, ref info, id, (uint)id.Capacity, out needed)) { warnings.Add("PnP实例ID读取失败 Win32=" + Marshal.GetLastWin32Error()); continue; }
                string instance = id.ToString();
                if (!instance.StartsWith("USB\\", StringComparison.OrdinalIgnoreCase)) continue;
                string name = Property(set, ref info, 12, warnings);
                if (string.IsNullOrEmpty(name)) name = Property(set, ref info, 0, warnings);
                uint status, problem; uint statusResult = CM_Get_DevNode_Status(out status, out problem, info.DevInst, 0);
                result.Add(new NativePnpDevice { InstanceId = instance, Name = name, DeviceClass = Property(set, ref info, 7, warnings),
                    Service = Property(set, ref info, 4, warnings), HardwareIds = Property(set, ref info, 1, warnings),
                    StatusKnown = statusResult == 0, StatusFlags = status, ProblemCode = problem });
                if (statusResult != 0) warnings.Add(instance + "：CM_Get_DevNode_Status CONFIGRET=" + statusResult);
            }
        }
        finally { SetupDiDestroyDeviceInfoList(set); }
        return result;
    }
}

// 仅序列化显式组成的报告字段；使用.NET4基础库，避免外部JSON/FFmpeg运行依赖。
static class NativeJson
{
    internal static Dictionary<string, object> Object(params object[] pairs) {
        var result = new Dictionary<string, object>();
        for (int index = 0; index < pairs.Length; index += 2) result.Add((string)pairs[index], pairs[index + 1]);
        return result;
    }
    internal static void WriteNew(string path, object value) {
        string absolute = Path.GetFullPath(path); Directory.CreateDirectory(Path.GetDirectoryName(absolute));
        using (var stream = new FileStream(absolute, FileMode.CreateNew, FileAccess.Write, FileShare.Read))
        using (var writer = new StreamWriter(stream, new UTF8Encoding(false))) { writer.Write(Encode(value)); writer.Flush(); stream.Flush(true); }
    }
    internal static string Encode(object value) {
        if (value == null) return "null";
        if (value is string) {
            var text = new StringBuilder("\"");
            foreach (char c in (string)value) { if (c == '"' || c == '\\') text.Append('\\').Append(c); else if (c < 32) text.Append("\\u").Append(((int)c).ToString("x4")); else text.Append(c); }
            return text.Append('"').ToString();
        }
        if (value is bool) return (bool)value ? "true" : "false";
        var dictionary = value as IDictionary;
        if (dictionary != null) { var parts = new List<string>(); foreach (DictionaryEntry entry in dictionary) parts.Add(Encode(entry.Key) + ":" + Encode(entry.Value)); return "{" + string.Join(",", parts.ToArray()) + "}"; }
        var items = value as IEnumerable;
        if (items != null) { var parts = new List<string>(); foreach (object item in items) parts.Add(Encode(item)); return "[" + string.Join(",", parts.ToArray()) + "]"; }
        if (value is double && (double.IsNaN((double)value) || double.IsInfinity((double)value))) return "null";
        return Convert.ToString(value, CultureInfo.InvariantCulture);
    }
}
