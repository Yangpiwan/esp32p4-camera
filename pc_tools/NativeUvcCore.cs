// 纯 UVC 预览：复用旧工程的 DirectShow 采集、MJPEG 计数和系统渲染核心。
// JPEG 回调只借用数据做边界/帧率统计，界面不经过磁盘、网络或重复图像解码。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Text;
using System.Threading;
using System.Windows.Forms;

// AvgTimePerFrame 单位为 100ns。它表示协商周期，不代表传感器实际完整帧率。
sealed class NativeVideoMode
{
    public static readonly Guid VideoInfo = new Guid("05589f80-c356-11ce-bf01-00aa0055595a");
    public static readonly Guid VideoInfo2 = new Guid("f72a76a0-eb0a-11d0-ace4-0000c0cc16ba");
    public static readonly Guid Mjpeg = new Guid("47504a4d-0000-0010-8000-00aa00389b71");
    public int Width;
    public int Height;
    public long Interval;
    public double Rate { get { return 10000000.0 / Interval; } }
    public bool IsHdMjpeg(Guid subtype) { return subtype == Mjpeg && Width == 1920 && Height == 1080; }
    public bool MatchesRate(int rate)
    {
        return (rate == 30 || rate == 15) && Math.Abs(Rate - rate) < 0.1;
    }

    // 两种系统视频头的 bitmap 偏移不同；先检查有效长度再读，拒绝溢出高度。
    public static bool TryRead(Guid format, IntPtr data, int length, out NativeVideoMode mode)
    {
        mode = null;
        int bitmapOffset = format == VideoInfo ? 48 : format == VideoInfo2 ? 72 : -1;
        if (bitmapOffset < 0 || data == IntPtr.Zero || length < bitmapOffset + 40) return false;
        int bitmapSize = Marshal.ReadInt32(data, bitmapOffset);
        int width = Marshal.ReadInt32(data, bitmapOffset + 4);
        int height = Marshal.ReadInt32(data, bitmapOffset + 8);
        long interval = Marshal.ReadInt64(data, 40);
        if (bitmapSize < 40 || bitmapSize > length - bitmapOffset || width <= 0 ||
            height == 0 || height == int.MinValue || interval <= 0) return false;
        mode = new NativeVideoMode { Width = width, Height = Math.Abs(height), Interval = interval };
        return true;
    }

    public override string ToString()
    {
        return string.Format(CultureInfo.InvariantCulture, "MJPEG {0}×{1} / {2:0.###} FPS（周期 {3}×100ns）", Width, Height, Rate, Interval);
    }
}

// IMoniker 由列表持有，刷新或退出时释放。流只在用户按“开始预览”后打开。
sealed class NativeDevice : IDisposable
{
    public string Name;
    public string Path;
    public IMoniker Moniker;
    public bool IsP4x { get { return Path.IndexOf("vid_303a&pid_8000", StringComparison.OrdinalIgnoreCase) >= 0; } }
    public override string ToString() { return Name + (IsP4x ? "  [P4 Function EV SC2336]" : ""); }
    public void Dispose() { NativeCom.Release(Moniker); Moniker = null; }

    public static List<NativeDevice> Enumerate()
    {
        return Enumerate(new List<string>());
    }

    public static List<NativeDevice> Enumerate(List<string> warnings)
    {
        object factory = Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("62be5d10-60eb-11d0-bd3b-00a0c911ce86")));
        try { return Enumerate((ICreateDevEnum)factory, warnings); }
        finally { NativeCom.Release(factory); }
    }

    // 工厂只提供COM枚举边界；列表接手moniker。名称失败保留路径，枚举失败保留HRESULT。
    internal static List<NativeDevice> Enumerate(ICreateDevEnum factory, List<string> warnings)
    {
        var result = new List<NativeDevice>();
        IEnumMoniker enumerator = null;
        try
        {
            Guid category = new Guid("860bb310-5d01-11d0-bd3b-00a0c911ce86");
            int status = factory.CreateClassEnumerator(ref category, out enumerator, 0);
            if (status == 1) return result; // S_FALSE：没有视频设备，不是枚举器故障。
            NativeCom.Check(status, "枚举视频设备");
            if (status != 0 || enumerator == null) throw new InvalidDataException("系统视频枚举器返回了无效结果");
            var monikers = new IMoniker[1];
            while (true)
            {
                status = enumerator.Next(1, monikers, IntPtr.Zero);
                if (status == 1) break;
                NativeCom.Check(status, "读取下一项视频设备");
                if (status != 0 || monikers[0] == null) throw new InvalidDataException("系统视频枚举器未返回有效moniker");
                IMoniker moniker = monikers[0];
                monikers[0] = null;
                object bagObject = null;
                try
                {
                    string path;
                    moniker.GetDisplayName(null, null, out path);
                    string name = path;
                    try
                    {
                        Guid bagId = typeof(IPropertyBag).GUID;
                        moniker.BindToStorage(null, null, ref bagId, out bagObject);
                        object value;
                        int readStatus = ((IPropertyBag)bagObject).Read("FriendlyName", out value, IntPtr.Zero);
                        NativeCom.Check(readStatus, "读取FriendlyName");
                        string friendly = Convert.ToString(value, CultureInfo.InvariantCulture);
                        if (!string.IsNullOrWhiteSpace(friendly)) name = friendly;
                    }
                    catch (COMException error) { warnings.Add(path + "：FriendlyName不可用，保留设备路径；" + NativeDeviceDiagnostics.ErrorText(error)); }
                    result.Add(new NativeDevice { Name = name, Path = path, Moniker = moniker });
                    moniker = null;
                }
                finally { NativeCom.Release(bagObject); NativeCom.Release(moniker); }
            }
            return result;
        }
        catch { foreach (NativeDevice device in result) device.Dispose(); throw; }
        finally { NativeCom.Release(enumerator); }
    }
}

// 回调与界面共用的接收快照；时间来自Stopwatch，单位秒，计数是本次图表会话累计值。
sealed class NativeReceiveSnapshot
{
    public long Frames, Rejected, Bytes;
    public bool HasRate;
    public double Fps, LastFrameAgeSeconds, MaxInterFrameGapSeconds;
}

// 只检查JPEG首尾和长度，不复制/解码图像。熵编码损坏仍需严格解码验收单独发现。
sealed class NativeReceiveStatistics
{
    internal const int MaximumSampleBytes = 1920 * 1080 * 2;
    readonly object sync = new object();
    readonly long frequency;
    long frames, rejected, bytes, lastFrameTicks, reportTicks, reportFrames, maxGapTicks;

    public NativeReceiveStatistics(long timestampFrequency, long startedTicks)
    {
        if (timestampFrequency <= 0) throw new ArgumentOutOfRangeException("timestampFrequency");
        frequency = timestampFrequency;
        reportTicks = lastFrameTicks = startedTicks;
    }

    // buffer仅借用到本次回调返回；先核对有效长度，绝不把指针交给界面线程。
    public void RecordJpeg(IntPtr buffer, int length, long arrivalTicks)
    {
        bool valid = buffer != IntPtr.Zero && length >= 4 && length <= MaximumSampleBytes;
        if (valid)
            valid = Marshal.ReadByte(buffer, 0) == 0xff && Marshal.ReadByte(buffer, 1) == 0xd8 &&
                    Marshal.ReadByte(buffer, length - 2) == 0xff && Marshal.ReadByte(buffer, length - 1) == 0xd9;
        lock (sync)
        {
            if (!valid) { rejected++; return; }
            // 最大间隙只比较实际通过边界检查的相邻回调，不拿请求周期推算。
            if (frames != 0 && arrivalTicks - lastFrameTicks > maxGapTicks) maxGapTicks = arrivalTicks - lastFrameTicks;
            frames++; bytes += length;
            if (arrivalTicks > lastFrameTicks) lastFrameTicks = arrivalTicks;
        }
    }

    // 每次统计使用实际经过的墙钟时间；停帧后下一统计周期返回0，不沿用最后显示图的帧率。
    public NativeReceiveSnapshot Snapshot(long nowTicks)
    {
        lock (sync)
        {
            double seconds = (nowTicks - reportTicks) / (double)frequency;
            bool hasRate = seconds >= 0.25;
            double rate = hasRate ? (frames - reportFrames) / seconds : 0;
            var result = new NativeReceiveSnapshot {
                Frames = frames, Rejected = rejected, Bytes = bytes, HasRate = hasRate, Fps = rate, MaxInterFrameGapSeconds = maxGapTicks / (double)frequency,
                LastFrameAgeSeconds = frames == 0 ? double.PositiveInfinity : Math.Max(0, (nowTicks - lastFrameTicks) / (double)frequency)
            };
            if (hasRate) { reportTicks = nowTicks; reportFrames = frames; }
            return result;
        }
    }
}

// Sample Grabber 在 DirectShow 接收线程调用，仅统计原始 MJPEG，不复制整帧。
// 不解码、不写磁盘、不调用窗口API；借用指针只在本次BufferCB内使用。
[ComVisible(true), ClassInterface(ClassInterfaceType.None)]
public sealed class NativeMjpegReceiver : ISampleGrabberCB
{
    readonly NativeReceiveStatistics statistics = new NativeReceiveStatistics(Stopwatch.Frequency, Stopwatch.GetTimestamp());
    internal NativeFrameSampler FrameSampler;
    int active = 1;
    public NativeMjpegReceiver() { }
    public int SampleCB(double sampleTime, IntPtr sample) { return 0; } // 本程序选择BufferCB，不持有IMediaSample。
    public int BufferCB(double sampleTime, IntPtr buffer, int bufferLength)
    {
        // SampleTime可以重复或重置，实收FPS始终使用本机单调墙钟。
        if (Interlocked.CompareExchange(ref active, 0, 0) != 0) {
            statistics.RecordJpeg(buffer, bufferLength, Stopwatch.GetTimestamp());
#if SC2336_TEST_CONTROLS
#if STUDIO
            FramePump.Capture(buffer,bufferLength);
#else
            CameraControls.Sample(buffer, bufferLength);
#endif
#endif
            if (FrameSampler != null) FrameSampler.ObserveBorrowed(buffer, bufferLength);
        }
        return 0;
    }
    internal NativeReceiveSnapshot SnapshotNow() { return statistics.Snapshot(Stopwatch.GetTimestamp()); }
    internal void Stop() { Interlocked.Exchange(ref active, 0); }
}

// 预览始终显示完整帧，保持比例并用黑边补齐。
static class NativePreviewGeometry
{
    internal static Rectangle Fit(Size source, Size available)
    {
        if (source.Width <= 0 || source.Height <= 0 || available.Width <= 0 || available.Height <= 0) return Rectangle.Empty;
        int width, height;
        // 用64位乘积比较比例；只在最终像素边界取整，不裁切或改写源图像。
        if ((long)available.Width * source.Height <= (long)available.Height * source.Width) {
            width = available.Width; height = Math.Max(1, (int)((long)width * source.Height / source.Width));
        }
        else {
            height = available.Height; width = Math.Max(1, (int)((long)height * source.Width / source.Height));
        }
        return new Rectangle((available.Width - width) / 2, (available.Height - height) / 2, width, height);
    }
}

// 每次开始建立新图表；停止先停流、解绑子窗口，再释放 COM，不复用旧 USB 连接。
sealed class NativeCapture : IDisposable
{
    static readonly Guid CaptureCategory = new Guid("fb6c4281-0353-11d1-905f-0000c0cc16ba");
    internal static readonly Guid VideoType = new Guid("73646976-0000-0010-8000-00aa00389b71");
    object graphObject;
    object builderObject;
    object sourceObject;
#if SC2336_TEST_CONTROLS
    internal object ControlSource { get { return sourceObject; } }
#endif
    object rendererObject;
    object grabberObject;
    NativeMjpegReceiver receiver;
    IVideoWindow videoWindow;
    IMediaControl control;
    IMediaEvent mediaEvent;
    IQualProp quality;
    internal NativeFrameSampler FrameSampler;
    public NativeCapture() { }
    public NativeVideoMode NegotiatedMode { get; private set; }
    public NativeVideoMode ReceivedMode { get; private set; }
    public NativeReceiveSnapshot FinalReceiveCounters { get; private set; }
    public bool FinalRendererCountersAvailable { get; private set; }
    public int FinalRendererDrawn { get; private set; }
    public int FinalRendererDropped { get; private set; }
    public string CleanupError { get; private set; }

    // 系统内置Qedit过滤器；这里只创建过滤器，不枚举或打开任何设备。
    internal static object CreateSampleGrabber()
    {
        return Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("c1f400a0-3f08-11d3-9f0b-006008039e37")));
    }

    // 系统Sample Grabber不接受VIDEOINFOHEADER2或负高度。能力枚举时就跳过，避免先选到不能连接的格式。
    internal static bool TryReceiveMode(NativeMediaType media, out NativeVideoMode mode)
    {
        mode = null;
        return media != null && media.majorType == VideoType && media.subType == NativeVideoMode.Mjpeg &&
            media.formatType == NativeVideoMode.VideoInfo && NativeVideoMode.TryRead(media.formatType, media.format, media.formatSize, out mode) &&
            Marshal.ReadInt32(media.format, 56) > 0;
    }

    public void Start(NativeDevice device, int rate, IntPtr owner, Size size)
    {
        if (device == null || !device.IsP4x) throw new InvalidOperationException("仅允许打开 VID303A/PID8000 的 Camera UVC 接口");
        if (graphObject != null) throw new InvalidOperationException("采集已启动");
        try
        {
            graphObject = Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("e436ebb3-524f-11ce-9f53-0020af0ba770")));
            builderObject = Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("bf87b6e1-8c27-11d0-b3f0-00aa003761c5")));
            IGraphBuilder graph = (IGraphBuilder)graphObject;
            ICaptureGraphBuilder2 builder = (ICaptureGraphBuilder2)builderObject;
            NativeCom.Check(builder.SetFiltergraph(graph), "建立 DirectShow 图表");
            Guid filterId = typeof(IBaseFilter).GUID;
            device.Moniker.BindToObject(null, null, ref filterId, out sourceObject);
            NativeCom.Check(graph.AddFilter((IBaseFilter)sourceObject, "P4 Function EV SC2336 UVC"), "加入相机源");
            Guid category = CaptureCategory, type = VideoType, configId = typeof(IAMStreamConfig).GUID;
            object configObject;
            NativeCom.Check(builder.FindInterface(ref category, ref type, (IBaseFilter)sourceObject, ref configId, out configObject), "读取相机采集模式");
            try
            {
                IAMStreamConfig config = (IAMStreamConfig)configObject;
                Configure(config, rate);
                // 计数器固定在压缩MJPEG这一侧，避免把渲染刷新或解码后的重复帧算成USB实收。
                grabberObject = CreateSampleGrabber();
                var grabber = (ISampleGrabber)grabberObject;
                NativeCom.Check(grabber.SetOneShot(false), "关闭单帧截取");
                NativeCom.Check(grabber.SetBufferSamples(false), "关闭Sample Grabber整帧缓存");
                NativeCom.Check(grabber.SetMediaType(new NativeMediaType { majorType = VideoType, subType = NativeVideoMode.Mjpeg,
                    formatType = NativeVideoMode.VideoInfo }),
                                "设置实收计数器为MJPEG");
                NativeCom.Check(graph.AddFilter((IBaseFilter)grabberObject, "MJPEG receive counter"), "加入MJPEG实收计数器");
                // 显式使用系统 Video Renderer，避免依赖新系统才有的 WinRT 或外置解码程序。
#if STUDIO
                // 实时工作站只接收一份 MJPEG，借助 WIC 在后台解码，避免系统渲染器再次绘制。
                rendererObject = Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("C1F400A4-3F08-11D3-9F0B-006008039E37")));
#else
                rendererObject = Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("70e102b0-5556-11ce-97c0-00aa0055595a")));
#endif
                NativeCom.Check(graph.AddFilter((IBaseFilter)rendererObject, "System Video Renderer"), "加入系统视频渲染器");
                NativeCom.Check(builder.RenderStream(ref category, ref type, sourceObject, (IBaseFilter)grabberObject, (IBaseFilter)rendererObject),
                                "连接MJPEG实收计数、系统解码和显示；系统需提供Sample Grabber与MJPEG解码器");
                NegotiatedMode = ReadCurrent(config, rate); // 连接后再次核对驱动实际接受的参数。
                var connected = new NativeMediaType();
                try
                {
                    NativeCom.Check(grabber.GetConnectedMediaType(connected), "回读实收端媒体格式");
                    NativeVideoMode received;
                    if (!TryReceiveMode(connected, out received) || !received.IsHdMjpeg(connected.subType) || !received.MatchesRate(rate))
                        throw new InvalidDataException("实收计数器未连接到要求的1080p MJPEG采集流");
                    ReceivedMode = received;
                }
                finally { NativeCom.FreeMediaContents(connected); }
                receiver = new NativeMjpegReceiver();
                receiver.FrameSampler = FrameSampler;
                NativeCom.Check(grabber.SetCallback(receiver, 1), "注册MJPEG实收回调");
            }
            finally { NativeCom.Release(configObject); }
#if !STUDIO
            videoWindow = (IVideoWindow)graphObject;
            BindVideoOwner(owner);
            NativeCom.Check(videoWindow.put_WindowStyle(0x40000000 | 0x04000000 | 0x02000000), "设置视频子窗口");
            Resize(size);
            NativeCom.Check(videoWindow.put_Visible(-1), "显示视频窗口");
#endif
            control = (IMediaControl)graphObject;
            mediaEvent = (IMediaEvent)graphObject;
            quality = rendererObject as IQualProp;
            NativeCom.Check(control.Run(), "启动视频流；请关闭其他占用相机的软件");
        }
        catch { Dispose(); throw; }
    }

    // 系统渲染子窗口获得焦点时，将键消息交回本窗体拥有的预览控件。
    internal void BindVideoOwner(IntPtr owner)
    {
        NativeCom.Check(videoWindow.put_Owner(owner), "绑定预览窗口");
        NativeCom.Check(videoWindow.put_MessageDrain(owner), "转交预览按键消息");
    }

    static void Configure(IAMStreamConfig config, int rate)
    {
        if (rate != 30 && rate != 15) throw new ArgumentOutOfRangeException("rate");
        int count, capabilityBytes;
        NativeCom.Check(config.GetNumberOfCapabilities(out count, out capabilityBytes), "查询相机模式数量");
        if (count < 1 || count > 4096 || capabilityBytes < 1 || capabilityBytes > 65536)
            throw new InvalidDataException("驱动返回了无效的模式能力长度");
        IntPtr capabilities = Marshal.AllocCoTaskMem(capabilityBytes);
        try
        {
            for (int index = 0; index < count; index++)
            {
                IntPtr pointer = IntPtr.Zero;
                try
                {
                    NativeCom.Check(config.GetStreamCaps(index, out pointer, capabilities), "读取相机模式");
                    NativeMediaType media = (NativeMediaType)Marshal.PtrToStructure(pointer, typeof(NativeMediaType));
                    NativeVideoMode mode;
                    if (!TryReceiveMode(media, out mode) ||
                        !mode.IsHdMjpeg(media.subType)) continue;
                    if (!mode.MatchesRate(rate))
                    {
                        // VIDEO_STREAM_CONFIG_CAPS 的最短/最长周期位于 104、112，单位 100ns。
                        long wanted = 10000000L / rate;
                        if (capabilityBytes < 128 || wanted < Marshal.ReadInt64(capabilities, 104) ||
                            wanted > Marshal.ReadInt64(capabilities, 112)) continue;
                        Marshal.WriteInt64(media.format, 40, wanted);
                    }
                    if (config.SetFormat(media) >= 0) { ReadCurrent(config, rate); return; }
                }
                finally { NativeCom.FreeMediaType(pointer); }
            }
        }
        finally { Marshal.FreeCoTaskMem(capabilities); }
        throw new InvalidOperationException("相机没有接受 MJPEG 1920×1080 / " + rate + " FPS 的标准VIDEOINFOHEADER。请核对固件、系统驱动及 USB 2.0 高速透传；程序不会静默降帧。");
    }

    static NativeVideoMode ReadCurrent(IAMStreamConfig config, int rate)
    {
        IntPtr pointer = IntPtr.Zero;
        try
        {
            NativeCom.Check(config.GetFormat(out pointer), "回读实际协商模式");
            NativeMediaType media = (NativeMediaType)Marshal.PtrToStructure(pointer, typeof(NativeMediaType));
            NativeVideoMode mode;
            if (!TryReceiveMode(media, out mode) ||
                !mode.IsHdMjpeg(media.subType) || !mode.MatchesRate(rate))
                throw new InvalidOperationException("驱动实际协商结果不符合 1080p / " + rate + " FPS，请检查设备档位。");
            return mode;
        }
        finally { NativeCom.FreeMediaType(pointer); }
    }

    public void Resize(Size size)
    {
        if (videoWindow == null || ReceivedMode == null) return;
        Rectangle bounds = NativePreviewGeometry.Fit(new Size(ReceivedMode.Width, ReceivedMode.Height), size);
        if (!bounds.IsEmpty) NativeCom.Check(videoWindow.SetWindowPosition(bounds.X, bounds.Y, bounds.Width, bounds.Height), "调整预览尺寸");
    }

    public NativeReceiveSnapshot ReadReceiveCounters()
    {
        if (receiver == null) throw new InvalidOperationException("MJPEG实收计数尚未启动");
        return receiver.SnapshotNow();
    }

    // 此处仅统计 renderer 真正画出的帧数；USB漏包、传感器漏帧仍需板端及严格解码验收。
    public bool ReadRenderCounters(out int drawn, out int dropped)
    {
        drawn = dropped = 0;
        return quality != null && quality.get_FramesDrawn(out drawn) >= 0 && quality.get_FramesDroppedInRenderer(out dropped) >= 0;
    }

    public string PollError()
    {
        if (mediaEvent == null) return null;
        int code;
        IntPtr first, second;
        while (mediaEvent.GetEvent(out code, out first, out second, 0) == 0)
        {
            try
            {
                string stopped = DescribeStoppedEvent(code, first, second);
                if (stopped != null) return stopped;
            }
            finally { mediaEvent.FreeEventParams(code, first, second); }
        }
        return null;
    }

    // 设备重新出现时旧filter也已失效，必须释放图表；刷新后由用户重新开始，不自动抢占相机。
    internal static string DescribeStoppedEvent(int code, IntPtr first, IntPtr second)
    {
        if (code == 3 || code == 6)
            return "视频流已中止，系统错误 0x" + unchecked((uint)first.ToInt64()).ToString("X8") + "；请刷新设备后重新开始。";
        if (code == 1) return "视频流已结束；请刷新设备后重新开始。";
        if (code == 0x1f)
            return second == IntPtr.Zero ? "相机已断开；虚拟机中请重新确认 USB 设备归属，刷新后重新开始。" :
                "相机已重新出现；旧采集图表已释放，请刷新设备后重新开始。";
        return null;
    }

    public void Dispose()
    {
        var errors = new List<string>();
        NativeMjpegReceiver retired = receiver;
        if (retired != null) retired.Stop();
        if (control != null) CleanupStep(errors, "停止视频图表", delegate { return control.Stop(); });
        if (grabberObject != null) CleanupStep(errors, "注销MJPEG回调", delegate { return ((ISampleGrabber)grabberObject).SetCallback(null, 1); });
        if (retired != null) CleanupStep(errors, "读取结束接收统计", delegate { FinalReceiveCounters = retired.SnapshotNow(); return 0; });
        if (quality != null) {
            CleanupStep(errors, "读取结束渲染统计", delegate {
                int drawn, dropped;
                FinalRendererCountersAvailable = ReadRenderCounters(out drawn, out dropped);
                FinalRendererDrawn = drawn; FinalRendererDropped = dropped;
                return 0;
            });
        }
        if (videoWindow != null) {
            CleanupStep(errors, "隐藏视频窗口", delegate { return videoWindow.put_Visible(0); });
            CleanupStep(errors, "清除预览按键消息转交", delegate { return videoWindow.put_MessageDrain(IntPtr.Zero); });
            CleanupStep(errors, "解绑视频窗口", delegate { return videoWindow.put_Owner(IntPtr.Zero); });
        }
        control = null; mediaEvent = null; videoWindow = null; quality = null;
        CleanupStep(errors, "释放采集构建器", delegate { NativeCom.Release(builderObject); return 0; }); builderObject = null;
        CleanupStep(errors, "释放视频图表", delegate { NativeCom.Release(graphObject); return 0; }); graphObject = null;
        CleanupStep(errors, "释放系统渲染器", delegate { NativeCom.Release(rendererObject); return 0; }); rendererObject = null;
        CleanupStep(errors, "释放MJPEG计数器", delegate { NativeCom.Release(grabberObject); return 0; }); grabberObject = null;
        CleanupStep(errors, "释放相机源", delegate { NativeCom.Release(sourceObject); return 0; }); sourceObject = null;
        receiver = null;
        GC.KeepAlive(retired); // Stop与注销回调完成以前，CCW不能被GC提前回收。
        if (errors.Count > 0) CleanupError = (string.IsNullOrEmpty(CleanupError) ? "" : CleanupError + "\n") + string.Join("\n", errors.ToArray());
    }

    // 每一步单独兜底：Stop失败仍继续注销、解绑和释放，其HRESULT保留到验收结果。
    static void CleanupStep(List<string> errors, string operation, Func<int> work)
    {
        try { NativeCom.Check(work(), operation); }
        catch (Exception error) { errors.Add(operation + "：" + NativeDeviceDiagnostics.ErrorText(error)); }
    }
}

static class NativeCom
{
    public static void Check(int result, string operation)
    {
        if (result < 0) throw new COMException(operation + "：0x" + unchecked((uint)result).ToString("X8"), result);
    }
    public static void Release(object value) { if (value != null && Marshal.IsComObject(value)) Marshal.ReleaseComObject(value); }
    // GetFormat/GetStreamCaps 的三处内存分别由 COM 分配，调用方完成回读后全部归还。
    public static void FreeMediaType(IntPtr pointer)
    {
        if (pointer == IntPtr.Zero) return;
        var media = (NativeMediaType)Marshal.PtrToStructure(pointer, typeof(NativeMediaType));
        FreeMediaContents(media);
        Marshal.FreeCoTaskMem(pointer);
    }
    public static void FreeMediaContents(NativeMediaType media)
    {
        if (media.format != IntPtr.Zero) { Marshal.FreeCoTaskMem(media.format); media.format = IntPtr.Zero; }
        if (media.unknown != IntPtr.Zero) { Marshal.Release(media.unknown); media.unknown = IntPtr.Zero; }
    }
}

[StructLayout(LayoutKind.Sequential)]
sealed class NativeMediaType
{
    public Guid majorType;
    public Guid subType;
    [MarshalAs(UnmanagedType.Bool)] public bool fixedSizeSamples;
    [MarshalAs(UnmanagedType.Bool)] public bool temporalCompression;
    public int sampleSize;
    public Guid formatType;
    public IntPtr unknown;
    public int formatSize;
    public IntPtr format;
}

// COM 声明按 Windows SDK vtable 顺序排列。未调用的方法保留占位，避免接口错位。
[ComImport, Guid("29840822-5b84-11d0-bd3b-00a0c911ce86"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface ICreateDevEnum { [PreserveSig] int CreateClassEnumerator(ref Guid category, out IEnumMoniker enumerator, int flags); }
[ComImport, Guid("55272a00-42cb-11ce-8135-00aa004bb851"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IPropertyBag
{
    [PreserveSig] int Read([MarshalAs(UnmanagedType.LPWStr)] string name, [MarshalAs(UnmanagedType.Struct)] out object value, IntPtr errorLog);
    [PreserveSig] int Write([MarshalAs(UnmanagedType.LPWStr)] string name, ref object value);
}
[ComImport, Guid("56a86895-0ad4-11ce-b03a-0020af0ba770"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IBaseFilter { }
[ComImport, Guid("56a868a9-0ad4-11ce-b03a-0020af0ba770"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IGraphBuilder { [PreserveSig] int AddFilter(IBaseFilter filter, [MarshalAs(UnmanagedType.LPWStr)] string name); }
[ComImport, Guid("93e5a4e0-2d50-11d2-abfa-00a0c9c6e38d"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface ICaptureGraphBuilder2
{
    [PreserveSig] int SetFiltergraph(IGraphBuilder graph);
    [PreserveSig] int GetFiltergraph(out IGraphBuilder graph);
    [PreserveSig] int SetOutputFileName(ref Guid type, [MarshalAs(UnmanagedType.LPWStr)] string file, out IBaseFilter filter, out IntPtr sink);
    [PreserveSig] int FindInterface(ref Guid category, ref Guid type, IBaseFilter filter, ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object result);
    [PreserveSig] int RenderStream(ref Guid category, ref Guid type, [MarshalAs(UnmanagedType.IUnknown)] object source, IBaseFilter intermediate, IBaseFilter sink);
}
// Windows自带Sample Grabber的vtable；BufferCB=1只借用当前原始样本，不需要Qedit.h或外部DLL。
[ComImport, Guid("6b652fff-11fe-4fce-92ad-0266b5d7c78f"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface ISampleGrabber
{
    [PreserveSig] int SetOneShot([MarshalAs(UnmanagedType.Bool)] bool oneShot);
    [PreserveSig] int SetMediaType([In] NativeMediaType media);
    [PreserveSig] int GetConnectedMediaType([Out] NativeMediaType media);
    [PreserveSig] int SetBufferSamples([MarshalAs(UnmanagedType.Bool)] bool bufferSamples);
    [PreserveSig] int GetCurrentBuffer(ref int size, IntPtr buffer);
    [PreserveSig] int GetCurrentSample(out IntPtr sample);
    [PreserveSig] int SetCallback([MarshalAs(UnmanagedType.Interface)] ISampleGrabberCB callback, int method);
}
[ComVisible(true), Guid("0579154a-2b53-4994-b0d0-e773148eff85"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface ISampleGrabberCB
{
    [PreserveSig] int SampleCB(double sampleTime, IntPtr sample);
    [PreserveSig] int BufferCB(double sampleTime, IntPtr buffer, int bufferLength);
}
[ComImport, Guid("c6e13340-30ac-11d0-a18c-00a0c9118956"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IAMStreamConfig
{
    [PreserveSig] int SetFormat([In] NativeMediaType media);
    [PreserveSig] int GetFormat(out IntPtr media);
    [PreserveSig] int GetNumberOfCapabilities(out int count, out int size);
    [PreserveSig] int GetStreamCaps(int index, out IntPtr media, IntPtr capabilities);
}
[ComImport, Guid("56a868b1-0ad4-11ce-b03a-0020af0ba770"), InterfaceType(ComInterfaceType.InterfaceIsDual)]
interface IMediaControl
{
    [PreserveSig] int Run();
    [PreserveSig] int Pause();
    [PreserveSig] int Stop();
}
[ComImport, Guid("56a868b6-0ad4-11ce-b03a-0020af0ba770"), InterfaceType(ComInterfaceType.InterfaceIsDual)]
interface IMediaEvent
{
    [PreserveSig] int GetEventHandle(out IntPtr handle);
    [PreserveSig] int GetEvent(out int code, out IntPtr first, out IntPtr second, int timeoutMs);
    [PreserveSig] int WaitForCompletion(int timeoutMs, out int code);
    [PreserveSig] int CancelDefaultHandling(int code);
    [PreserveSig] int RestoreDefaultHandling(int code);
    [PreserveSig] int FreeEventParams(int code, IntPtr first, IntPtr second);
}
[ComImport, Guid("1bd0ecb0-f8e2-11ce-aac6-0020af0b99a3"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IQualProp
{
    [PreserveSig] int get_FramesDroppedInRenderer(out int value);
    [PreserveSig] int get_FramesDrawn(out int value);
    [PreserveSig] int get_AvgFrameRate(out int value);
    [PreserveSig] int get_Jitter(out int value);
    [PreserveSig] int get_AvgSyncOffset(out int value);
    [PreserveSig] int get_DevSyncOffset(out int value);
}
[ComImport, Guid("56a868b4-0ad4-11ce-b03a-0020af0ba770"), InterfaceType(ComInterfaceType.InterfaceIsDual)]
interface IVideoWindow
{
    [PreserveSig] int put_Caption([MarshalAs(UnmanagedType.BStr)] string caption);
    [PreserveSig] int get_Caption([MarshalAs(UnmanagedType.BStr)] out string caption);
    [PreserveSig] int put_WindowStyle(int style);
    [PreserveSig] int get_WindowStyle(out int style);
    [PreserveSig] int put_WindowStyleEx(int style);
    [PreserveSig] int get_WindowStyleEx(out int style);
    [PreserveSig] int put_AutoShow(int show);
    [PreserveSig] int get_AutoShow(out int show);
    [PreserveSig] int put_WindowState(int state);
    [PreserveSig] int get_WindowState(out int state);
    [PreserveSig] int put_BackgroundPalette(int palette);
    [PreserveSig] int get_BackgroundPalette(out int palette);
    [PreserveSig] int put_Visible(int visible);
    [PreserveSig] int get_Visible(out int visible);
    [PreserveSig] int put_Left(int left);
    [PreserveSig] int get_Left(out int left);
    [PreserveSig] int put_Width(int width);
    [PreserveSig] int get_Width(out int width);
    [PreserveSig] int put_Top(int top);
    [PreserveSig] int get_Top(out int top);
    [PreserveSig] int put_Height(int height);
    [PreserveSig] int get_Height(out int height);
    [PreserveSig] int put_Owner(IntPtr owner);
    [PreserveSig] int get_Owner(out IntPtr owner);
    [PreserveSig] int put_MessageDrain(IntPtr drain);
    [PreserveSig] int get_MessageDrain(out IntPtr drain);
    [PreserveSig] int get_BorderColor(out int color);
    [PreserveSig] int put_BorderColor(int color);
    [PreserveSig] int get_FullScreenMode(out int mode);
    [PreserveSig] int put_FullScreenMode(int mode);
    [PreserveSig] int SetWindowForeground(int focus);
    [PreserveSig] int NotifyOwnerMessage(IntPtr hwnd, int message, IntPtr first, IntPtr second);
    [PreserveSig] int SetWindowPosition(int left, int top, int width, int height);
}

