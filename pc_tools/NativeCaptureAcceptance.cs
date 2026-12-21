// 可选实流计时入口复用NativeCapture和系统渲染器；自动停止并保存实际计数。
// 运行会打开真实Camera。报告只覆盖协商/边界接收/系统渲染，不证明严格解码或传感器零丢帧。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Text;
using System.Windows.Forms;

sealed class NativeStreamOptions
{
    public double DurationSeconds;
    public int Rate = 30;
    public int SaveFrames;
    public bool TopMost;
    public string OutputDirectory;
    public string ReportPath;
    internal static bool TryParse(string[] args, out NativeStreamOptions options, out string error)
    {
        options = new NativeStreamOptions(); error = "用法：--test-stream --duration 900 --report <全新report.json> [--fps 30|15] [--save-frames 5 --output <全新目录>] [--topmost true|false]";
        if (args.Length < 5 || args[0] != "--test-stream" || args.Length % 2 != 1) return false;
        var seen = new HashSet<string>();
        for (int index = 1; index < args.Length; index += 2)
        {
            string key = args[index], value = args[index + 1];
            if (!seen.Add(key)) return false;
            if (key == "--duration") { if (!double.TryParse(value, NumberStyles.Float, CultureInfo.InvariantCulture, out options.DurationSeconds)) return false; }
            else if (key == "--report") options.ReportPath = value;
            else if (key == "--fps") { if (!int.TryParse(value, out options.Rate)) return false; }
            else if (key == "--save-frames") { if (!int.TryParse(value, out options.SaveFrames)) return false; }
            else if (key == "--output") options.OutputDirectory = value;
            else if (key == "--topmost") { if (!bool.TryParse(value, out options.TopMost)) return false; }
            else return false;
        }
        if (double.IsNaN(options.DurationSeconds) || double.IsInfinity(options.DurationSeconds) || options.DurationSeconds < 1 || options.DurationSeconds > 86400 ||
            (options.Rate != 30 && options.Rate != 15) || string.IsNullOrWhiteSpace(options.ReportPath)) return false;
        if (options.SaveFrames < 0 || options.SaveFrames > 120 ||
            (options.SaveFrames != 0 && string.IsNullOrWhiteSpace(options.OutputDirectory)) ||
            (options.SaveFrames == 0 && options.OutputDirectory != null)) return false;
        error = null; return true;
    }
}

sealed class NativeStreamReport
{
    public double RequestedSeconds, ElapsedSeconds, CleanupSeconds;
    public int RequestedRate = 30, RendererDrawn, RendererDropped, FinalRendererDrawn, FinalRendererDropped;
    public long InitialReceivedFrames, ReceivedFrames, RejectedFrames, ReceivedBytes, FinalReceivedFrames;
    public int InitialRendererDrawn;
    public bool Interrupted, CameraOpenAttempted, CameraOpened, InitialRendererCountersAvailable, RendererCountersAvailable, FinalRendererCountersAvailable;
    public string Error = "", CleanupError = "", StartedUtc = "", FinishedUtc = "", StopReason = "";
    public NativeDeviceIdentity Device;
    public NativeVideoMode Negotiated, ReceivedMode;
    public double LastFrameAgeSeconds, MaxReceiveGapSeconds;
    public readonly List<object> Samples = new List<object>();
    public bool TopMostRequested;
    public readonly List<object> WindowEvents = new List<object>();
    public bool Completed { get { return CameraOpened && RequestedSeconds > 0 && ElapsedSeconds >= RequestedSeconds && !Interrupted && string.IsNullOrEmpty(Error) && string.IsNullOrEmpty(CleanupError); } }
    public bool StrictDecodeVerified { get { return false; } }
    public bool ZeroLossProven { get { return false; } }
    public double AverageReceivedFps { get { return ElapsedSeconds > 0 ? Math.Max(0, ReceivedFrames - InitialReceivedFrames) / ElapsedSeconds : 0; } }
    public double AverageRendererFps { get { return ElapsedSeconds > 0 && InitialRendererCountersAvailable && RendererCountersAvailable ? Math.Max(0, RendererDrawn - InitialRendererDrawn) / ElapsedSeconds : 0; } }
    public bool StreamChecksPassed { get { return Completed && ReceivedFrames > InitialReceivedFrames && RejectedFrames == 0 && RendererCountersAvailable &&
        InitialRendererCountersAvailable && RendererDrawn > InitialRendererDrawn && RendererDropped == 0 && Math.Abs(AverageReceivedFps - RequestedRate) <= RequestedRate * 0.01 &&
        Math.Abs(AverageRendererFps - RequestedRate) <= RequestedRate * 0.01 && LastFrameAgeSeconds <= 0.1 && MaxReceiveGapSeconds <= 0.1; } }
    static object Mode(NativeVideoMode mode) { return mode == null ? null : NativeJson.Object("width", mode.Width, "height", mode.Height, "fourcc", "MJPG", "frame_interval_100ns", mode.Interval, "negotiated_fps", mode.Rate); }
    internal object ToData()
    {
        return NativeJson.Object("schema", "p4x-native-real-stream-v1", "source", "hardware_uvc_directshow", "host", NativeDeviceDiagnostics.HostData(),
            "device", Device == null ? null : Device.ToData(), "started_utc", StartedUtc, "finished_utc", FinishedUtc,
            "requested_seconds", RequestedSeconds, "elapsed_seconds", ElapsedSeconds, "cleanup_seconds", CleanupSeconds, "requested_fps", RequestedRate,
            "negotiated", Mode(Negotiated), "receive_mode", Mode(ReceivedMode), "camera_open_attempted", CameraOpenAttempted, "camera_opened", CameraOpened,
            "initial_received_frames", InitialReceivedFrames, "received_frames", ReceivedFrames, "received_bytes", ReceivedBytes, "jpeg_boundary_rejected", RejectedFrames,
            "measurement_received_frames", Math.Max(0, ReceivedFrames - InitialReceivedFrames), "average_received_fps", AverageReceivedFps,
            "last_frame_age_seconds", LastFrameAgeSeconds, "renderer_counters_available", RendererCountersAvailable, "initial_renderer_drawn", InitialRendererDrawn,
            "max_callback_gap_seconds", MaxReceiveGapSeconds, "initial_renderer_counters_available", InitialRendererCountersAvailable,
            "average_renderer_fps", InitialRendererCountersAvailable && RendererCountersAvailable ? (object)AverageRendererFps : null,
            "smoothness_limit_ms", 100, "max_callback_gap_scope", "Entire graph session, excluding wait before first accepted callback; not a displayed-frame gap",
            "renderer_drawn", RendererDrawn, "renderer_dropped", RendererDropped, "final_received_frames_after_stop", FinalReceivedFrames,
            "final_renderer_counters_available", FinalRendererCountersAvailable, "final_renderer_drawn_after_stop", FinalRendererDrawn, "final_renderer_dropped_after_stop", FinalRendererDropped,
            "interrupted", Interrupted, "error", Error, "cleanup_error", CleanupError, "stop_reason", StopReason, "timed_capture_completed", Completed, "stream_checks_passed", StreamChecksPassed,
            "strict_decode_verified", false, "sensor_frame_loss_verified", false, "zero_loss_proven", false, "visual_quality_verified", false,
            "topmost_requested", TopMostRequested, "window_events", WindowEvents,
            "window_observation_scope", "Visibility, minimized and foreground state only. Loss of foreground does not prove occlusion. Thresholds and capture/renderer core unchanged.",
            "samples", Samples, "scope", "Same NativeCapture/System Video Renderer chain as GUI. Counts cover callback/renderer only; no raw recording, strict JPEG decode, sensor sequence or visual-quality acceptance. Measurement begins after Run returns, excludes initial counters; final-after-stop totals are separate.");
    }
}

sealed class NativeStreamTestWindow : Form
{
    readonly NativeStreamOptions options;
    readonly NativeStreamReport report;
    readonly Panel video = new Panel { Dock = DockStyle.Fill, BackColor = Color.Black };
    readonly Label status = new Label { Dock = DockStyle.Bottom, Height = 54 };
    readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer { Interval = 250 };
    readonly Stopwatch clock = new Stopwatch();
    readonly StreamWriter csv;
    List<NativeDevice> devices = new List<NativeDevice>();
    NativeCapture capture;
    NativeFrameSampler sampler;
    double lastSample = -1;
    bool finished;
    public int ExitCode { get; private set; }

    public NativeStreamTestWindow(NativeStreamOptions options)
    {
        this.options = options; ExitCode = 1;
        report = new NativeStreamReport { RequestedSeconds = options.DurationSeconds, RequestedRate = options.Rate, TopMostRequested = options.TopMost };
        string path = Path.GetFullPath(options.ReportPath); Directory.CreateDirectory(Path.GetDirectoryName(path));
        if (File.Exists(path) || File.Exists(path + ".csv") || File.Exists(path + ".request.json")) throw new IOException("验收输出已存在，请使用全新report路径");
        NativeJson.WriteNew(path + ".request.json", NativeJson.Object("source", "real_stream_request", "requested_seconds", options.DurationSeconds,
            "requested_fps", options.Rate, "topmost_requested", options.TopMost, "camera_opened", false, "result_complete", false, "host", NativeDeviceDiagnostics.HostData()));
        csv = new StreamWriter(new FileStream(path + ".csv", FileMode.CreateNew, FileAccess.Write, FileShare.Read), new UTF8Encoding(false));
        csv.WriteLine("elapsed_s,received_frames,rejected_frames,received_interval_fps,renderer_available,renderer_drawn,renderer_dropped,last_frame_age_s,max_callback_gap_s"); csv.Flush();
        Text = "P4 Function EV SC2336 实际视频计时验收"; ClientSize = new Size(1100, 720); Controls.Add(video); Controls.Add(status);
        TopMost = options.TopMost;
        Activated += delegate { ObserveWindowEvent("activated"); };
        Deactivate += delegate { ObserveWindowEvent("deactivated"); };
        Shown += delegate { try { BeginCapture(); } catch (Exception error) { Finish(false, NativeDeviceDiagnostics.ErrorText(error)); Close(); } };
        video.Resize += delegate { if (capture != null && !finished) try { capture.Resize(video.ClientSize); } catch (Exception error) { Finish(false, NativeDeviceDiagnostics.ErrorText(error)); Close(); } };
        timer.Tick += delegate { TickCapture(); };
        FormClosing += delegate { if (!finished) Finish(true, "用户或系统关闭验收窗口"); };
    }

    // 只保留本测试窗的时间和布尔状态，不收集其他应用标题；不在事件里读写磁盘。
    void ObserveWindowEvent(string name)
    {
        if (finished || report.WindowEvents.Count >= 256) return;
        NativeStreamWindowObservation state = NativeStreamWindowObservation.Read(this);
        report.WindowEvents.Add(NativeJson.Object("event", name, "elapsed_seconds", clock.Elapsed.TotalSeconds,
            "measurement_running", clock.IsRunning, "window_visible", state.Visible, "window_state", state.WindowState,
            "window_is_iconic", state.Iconic, "foreground_is_test_window", state.Foreground));
    }

    void BeginCapture()
    {
        var warnings = new List<string>(); devices = NativeDevice.Enumerate(warnings);
        List<NativeDevice> cameras = devices.FindAll(delegate(NativeDevice device) { return device.IsP4x; });
        if (cameras.Count > 1) throw new InvalidOperationException("连接了多个 Camera UVC 接口，请只保留本次待测 Camera");
        NativeDevice selected = cameras.Count == 1 ? cameras[0] : null;
        if (selected == null) {
            NativeDeviceReport diagnosis = NativeDeviceDiagnostics.Collect(devices, warnings, null);
            NativeJson.WriteNew(options.ReportPath + ".connection.json", diagnosis.ToData());
            throw new InvalidOperationException(NativeDeviceDiagnostics.Explain(diagnosis));
        }
        report.Device = new NativeDeviceIdentity { Name = selected.Name, Path = selected.Path };
        capture = new NativeCapture(); report.CameraOpenAttempted = true; // 定时验收保持纯实时显示，不启用GUI照片覆盖状态。
        if (options.SaveFrames > 0) { sampler = new NativeFrameSampler(options.OutputDirectory, options.SaveFrames); capture.FrameSampler = sampler; }
        capture.Start(selected, options.Rate, video.Handle, video.ClientSize);
        report.CameraOpened = true; report.Negotiated = capture.NegotiatedMode; report.ReceivedMode = capture.ReceivedMode;
        NativeReceiveSnapshot initial = capture.ReadReceiveCounters(); report.InitialReceivedFrames = initial.Frames;
        int drawn, dropped; report.InitialRendererCountersAvailable = capture.ReadRenderCounters(out drawn, out dropped);
        if (report.InitialRendererCountersAvailable) report.InitialRendererDrawn = drawn;
        report.StartedUtc = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture); clock.Start(); timer.Start(); Sample();
    }

    void TickCapture()
    {
        if (finished) return;
        try {
            string error = capture.PollError(); if (error != null) { Finish(false, error); Close(); return; }
            if (clock.Elapsed.TotalSeconds - lastSample >= 1) Sample();
            if (clock.Elapsed.TotalSeconds >= options.DurationSeconds) { Finish(false, null); Close(); return; }
            if (report.LastFrameAgeSeconds > 5 && clock.Elapsed.TotalSeconds > 5) { Finish(false, "连续5秒未收到新JPEG，实流验收失败"); Close(); }
        }
        catch (Exception error) { Finish(false, NativeDeviceDiagnostics.ErrorText(error)); Close(); }
    }

    // 读取的是压缩输入回调和renderer真实计数；不拿定时器次数推算帧数。
    void Sample()
    {
        if (capture == null || !report.CameraOpened) return;
        NativeReceiveSnapshot received = capture.ReadReceiveCounters();
        report.ElapsedSeconds = clock.Elapsed.TotalSeconds;
        report.ReceivedFrames = received.Frames; report.RejectedFrames = received.Rejected; report.ReceivedBytes = received.Bytes; report.LastFrameAgeSeconds = received.LastFrameAgeSeconds;
        report.MaxReceiveGapSeconds = received.MaxInterFrameGapSeconds;
        int drawn, dropped; report.RendererCountersAvailable = capture.ReadRenderCounters(out drawn, out dropped);
        report.RendererDrawn = drawn; report.RendererDropped = dropped;
        NativeStreamWindowObservation state = NativeStreamWindowObservation.Read(this);
        report.Samples.Add(NativeJson.Object("elapsed_seconds", report.ElapsedSeconds, "received_frames", received.Frames, "jpeg_boundary_rejected", received.Rejected,
            "received_interval_fps", received.HasRate ? (object)received.Fps : null, "renderer_available", report.RendererCountersAvailable,
            "renderer_drawn", drawn, "renderer_dropped", dropped, "last_frame_age_seconds", received.LastFrameAgeSeconds, "max_callback_gap_seconds", received.MaxInterFrameGapSeconds,
            "window_visible", state.Visible, "window_state", state.WindowState, "window_is_iconic", state.Iconic, "foreground_is_test_window", state.Foreground));
        csv.WriteLine(string.Format(CultureInfo.InvariantCulture, "{0:F6},{1},{2},{3:F6},{4},{5},{6},{7:F6},{8:F6}", report.ElapsedSeconds, received.Frames, received.Rejected,
            received.HasRate ? received.Fps : 0, report.RendererCountersAvailable ? 1 : 0, drawn, dropped, received.LastFrameAgeSeconds, received.MaxInterFrameGapSeconds)); csv.Flush();
        lastSample = report.ElapsedSeconds;
        status.Text = string.Format(CultureInfo.InvariantCulture, "实际视频验收 {0:F1}/{1:F0} 秒；实收{2}帧，JPEG边界异常{3}；渲染{4}帧，renderer丢弃{5}。关闭窗口会标记中断。",
            report.ElapsedSeconds, options.DurationSeconds, received.Frames, received.Rejected, drawn, dropped);
    }

    void Finish(bool interrupted, string error)
    {
        if (finished) return;
        finished = true; timer.Stop(); report.Interrupted = interrupted; report.Error = error ?? "";
        try { Sample(); } catch (Exception sampleError) { report.Error += "\n读取结束计数失败：" + NativeDeviceDiagnostics.ErrorText(sampleError); }
        clock.Stop(); var cleanup = Stopwatch.StartNew();
        try {
            if (capture != null) {
                capture.Dispose();
                report.CleanupError = capture.CleanupError ?? "";
                if (capture.FinalReceiveCounters != null) report.FinalReceivedFrames = capture.FinalReceiveCounters.Frames;
                report.FinalRendererCountersAvailable = capture.FinalRendererCountersAvailable;
                report.FinalRendererDrawn = capture.FinalRendererDrawn; report.FinalRendererDropped = capture.FinalRendererDropped;
            }
        }
        catch (Exception stopError) { report.Error += "\n停止失败：" + NativeDeviceDiagnostics.ErrorText(stopError); }
        finally { capture = null; foreach (NativeDevice device in devices) device.Dispose(); devices.Clear(); }
        if (sampler != null) try { sampler.Complete(); if (sampler.Error.Length != 0 || sampler.SavedCount != options.SaveFrames)
            report.Error += "\n抽帧未完成：" + sampler.Error; } catch (Exception sampleError) { report.Error += "\n抽帧失败：" + sampleError.Message; }
        cleanup.Stop(); report.CleanupSeconds = cleanup.Elapsed.TotalSeconds;
        report.FinishedUtc = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
        report.StopReason = interrupted ? "interrupted" : !string.IsNullOrEmpty(report.Error) || !string.IsNullOrEmpty(report.CleanupError) ? "error" : "duration_reached";
        try { csv.Dispose(); NativeJson.WriteNew(options.ReportPath, report.ToData()); ExitCode = report.StreamChecksPassed ? 0 : 1; }
        catch (Exception writeError) { ExitCode = 1; Console.Error.WriteLine("验收报告写入失败：" + writeError.ToString()); }
    }
}
