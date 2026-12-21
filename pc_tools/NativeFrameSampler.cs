// 实板验收时可选抽取少量原始 JPEG。回调只复制有界数量的完整样本，后台写入全新文件。
// 文件只做取证，不参与预览；保留原字节、SHA256、到达顺序和系统解码尺寸供独立复验。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Threading;

sealed class NativeFrameSampler
{
    sealed class Sample { public byte[] Bytes; public int Index; public long Arrival; }
    readonly object sync = new object();
    readonly Queue<Sample> pending = new Queue<Sample>();
    readonly List<object> saved = new List<object>();
    readonly AutoResetEvent ready = new AutoResetEvent(false);
    readonly Thread worker;
    readonly string directory;
    readonly int limit;
    int accepted;
    long lastArrival;
    bool stopping;
    string error = "";
    internal string Error { get { lock (sync) { return error; } } }
    internal int SavedCount { get { lock (sync) { return saved.Count; } } }

    internal NativeFrameSampler(string outputDirectory, int frames)
    {
        if (frames < 1 || frames > 120) throw new ArgumentOutOfRangeException("frames");
        directory = Path.GetFullPath(outputDirectory); limit = frames;
        // 不与已有输出合并，防止将旧照片误认为本次实板输入。
        if (Directory.Exists(directory) || File.Exists(directory)) throw new IOException("抽帧输出目录已存在，请指定全新路径");
        Directory.CreateDirectory(directory);
        worker = new Thread(WriteSamples); worker.IsBackground = true; worker.Name = "Camera evidence JPEG writer"; worker.Start();
    }

    internal void ObserveBorrowed(IntPtr pointer, int length)
    {
        try {
            if (pointer == IntPtr.Zero || length < 4 || length > NativeReceiveStatistics.MaximumSampleBytes ||
                Marshal.ReadByte(pointer) != 0xff || Marshal.ReadByte(pointer, 1) != 0xd8 ||
                Marshal.ReadByte(pointer, length - 2) != 0xff || Marshal.ReadByte(pointer, length - 1) != 0xd9) return;
            long now = Stopwatch.GetTimestamp();
            lock (sync) {
                if (stopping || accepted >= limit || (accepted != 0 && now - lastArrival < Stopwatch.Frequency)) return;
                byte[] bytes = new byte[length]; Marshal.Copy(pointer, bytes, 0, length);
                pending.Enqueue(new Sample { Bytes = bytes, Index = ++accepted, Arrival = now }); lastArrival = now;
            }
            ready.Set();
        }
        catch (Exception failure) { lock (sync) { if (error.Length == 0) error = failure.ToString(); } }
    }

    void WriteSamples()
    {
        while (true) {
            Sample sample = null;
            lock (sync) {
                if (pending.Count > 0) sample = pending.Dequeue();
                else if (stopping) break;
            }
            if (sample == null) { ready.WaitOne(); continue; }
            try {
                string filename = "frame-" + sample.Index.ToString("D3", CultureInfo.InvariantCulture) + ".jpg";
                string path = Path.Combine(directory, filename);
                using (var stream = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.Read)) stream.Write(sample.Bytes, 0, sample.Bytes.Length);
                string sha; using (var digest = SHA256.Create()) sha = BitConverter.ToString(digest.ComputeHash(sample.Bytes)).Replace("-", "").ToLowerInvariant();
                int width, height;
                using (var stream = new MemoryStream(sample.Bytes, false))
                using (var image = Image.FromStream(stream, true, true))
                using (var pixels = new Bitmap(image)) { width = pixels.Width; height = pixels.Height; }
                lock (sync) saved.Add(NativeJson.Object("file", filename, "bytes", sample.Bytes.Length, "sha256", sha,
                    "width", width, "height", height, "arrival_stopwatch_ticks", sample.Arrival,
                    "decoder", "Windows GDI+ materialized bitmap; independent strict decoder still required"));
            }
            catch (Exception failure) { lock (sync) { if (error.Length == 0) error = failure.ToString(); } }
        }
    }

    internal object Complete()
    {
        lock (sync) stopping = true;
        ready.Set(); bool joined = worker.Join(30000);
        lock (sync) {
            if (!joined && error.Length == 0) error = "抽帧后台写入未在30秒内结束";
            object report = NativeJson.Object("source", "hardware_uvc_original_mjpeg_samples", "requested_frames", limit,
                "accepted_frames", accepted, "saved_frames", saved.Count, "sample_interval_seconds", 1,
                "stopwatch_frequency", Stopwatch.Frequency, "worker_completed", joined, "error", error,
                "strict_decode_verified", false, "frames", saved.ToArray());
            NativeJson.WriteNew(Path.Combine(directory, "frames.json"), report);
            return report;
        }
    }
}
