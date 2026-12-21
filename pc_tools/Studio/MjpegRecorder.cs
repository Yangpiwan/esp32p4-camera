// 接收线程交给本模块完整、不再修改的 JPEG 数组。后台单线程原样写入 MJPEG AVI，
// 不截取显示窗口。结束时排空队列、写入索引并修正帧数，只有关闭成功后文件才完整。
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Threading;

internal sealed class MjpegRecorder : IDisposable {
    const int Width = 1920, Height = 1080, Fps = 30;
    const int DataStart = 224; // RIFF 12 字节 + hdrl 200 字节 + LIST movi 12 字节
    const int MaxFrame = Width * Height * 2;
    const int MaxFrames = 1000000; // 索引只保存帧长，最多约 4 MiB
    const long FileLimit = 2000000000L; // AVI 1.0 兼容上限，含索引
    const int DataId = 0x63643030, Mjpg = 0x47504A4D; // 小端 00dc、MJPG

    readonly BlockingCollection<byte[]> queue = new BlockingCollection<byte[]>(12);
    readonly List<int> lengths = new List<int>();
    readonly object closeLock = new object();
    readonly Thread worker;
    readonly Stream output;
    readonly long byteLimit;
    long frames, dropped;
    int videoBytes, largest;
    volatile bool stopped;
    volatile string error;

    public long Frames { get { return Interlocked.Read(ref frames); } }
    public long Dropped { get { return Interlocked.Read(ref dropped); } }
    public string Error { get { return error; } }

    // 禁止覆盖已有文件。创建失败时将原因直接交给窗口，不启动录制。
    public MjpegRecorder(string path)
        : this(new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None, 65536), FileLimit) {}

    // 构造成功后输出流归录制线程所有。离线测试可注入限长或故障流。
    internal MjpegRecorder(Stream stream, long limit) {
        output = stream;
        byteLimit = Math.Min(limit, FileLimit);
        try {
            worker = new Thread(WriteLoop) { IsBackground = true, Name = "SC2336 MJPEG AVI" };
            worker.Start();
        } catch {
            output.Dispose();
            queue.Dispose();
            throw;
        }
    }

    // 不等待队列空位、不访问文件系统。队列满时舍弃新帧并累加，预览继续。
    public void Push(byte[] jpeg) {
        if (stopped || error != null) return;
        try {
            int n = jpeg == null ? 0 : jpeg.Length;
            if (n < 4 || n > MaxFrame || jpeg[0] != 255 || jpeg[1] != 216 ||
                jpeg[n - 2] != 255 || jpeg[n - 1] != 217 || !queue.TryAdd(jpeg))
                Interlocked.Increment(ref dropped);
        } catch (InvalidOperationException) {
            // 停止录制与最后一次接收并发，队列已关闭。此帧不再属于本次录制。
        }
    }

    // 每帧为独立关键帧，数据块按偶数字节对齐，长度字段不包含补齐字节。
    static int Chunk(int n) { return n + 8 + (n & 1); }

    void WriteLoop() {
        try {
            var w = new BinaryWriter(output);
            try {
                w.Write(new byte[DataStart]);
                foreach (byte[] jpeg in queue.GetConsumingEnumerable()) {
                    int n = jpeg.Length;
                    long size = DataStart + (long)videoBytes + Chunk(n) + 8 + (lengths.Count + 1) * 16L;
                    if (size > byteLimit || lengths.Count >= MaxFrames) {
                        error = "已达单个 AVI 的容量上限，请另存新文件继续录制。";
                        Interlocked.Increment(ref dropped);
                        break;
                    }
                    try {
                        w.Write(DataId); w.Write(n); w.Write(jpeg);
                        if ((n & 1) != 0) w.Write((byte)0);
                        lengths.Add(n);
                        videoBytes += Chunk(n);
                        largest = Math.Max(largest, n);
                        Interlocked.Increment(ref frames);
                    } catch {
                        Interlocked.Increment(ref dropped);
                        throw;
                    }
                }
            } catch (Exception ex) {
                error = "录制中断，文件可能不完整。" + ex.Message;
            }
            if (lengths.Count == 0 && error == null) error = "未收到可录制的完整图像。";
            // 出错时仅尝试保留已完成的数据块。索引或文件关闭失败不能报告保存成功。
            Finish(w);
        } catch (Exception ex) {
            error = "AVI 索引或文件头写入失败，文件可能不完整。" + ex.Message;
        } finally {
            try { output.Dispose(); }
            catch (Exception ex) { error = "AVI 关闭失败，文件可能不完整。" + ex.Message; }
            queue.CompleteAdding();
            byte[] unused;
            while (queue.TryTake(out unused)) Interlocked.Increment(ref dropped);
        }
    }

    // idx1 偏移从 movi 标记首字节算起，第一帧偏移为 4。帧率按设备标称值固定为 30。
    void Finish(BinaryWriter w) {
        int count = lengths.Count;
        output.Position = DataStart + videoBytes;
        w.Write(0x31786469); w.Write(count * 16); // idx1
        int offset = 4;
        foreach (int n in lengths) {
            w.Write(DataId); w.Write(0x10); w.Write(offset); w.Write(n);
            offset += Chunk(n);
        }
        int fileSize = checked((int)output.Position);
        output.SetLength(fileSize);
        output.Position = 0;
        w.Write(0x46464952); w.Write(fileSize - 8); w.Write(0x20495641); // RIFF AVI
        w.Write(0x5453494C); w.Write(192); w.Write(0x6C726468); // LIST hdrl
        w.Write(0x68697661); w.Write(56); // avih
        w.Write(1000000 / Fps); w.Write(Chunk(largest) * Fps); w.Write(0); w.Write(0x10);
        w.Write(count); w.Write(0); w.Write(1); w.Write(largest);
        w.Write(Width); w.Write(Height); w.Write(new byte[16]);
        w.Write(0x5453494C); w.Write(116); w.Write(0x6C727473); // LIST strl
        w.Write(0x68727473); w.Write(56); // strh
        w.Write(0x73646976); w.Write(Mjpg); w.Write(0); w.Write(0); w.Write(0);
        w.Write(1); w.Write(Fps); w.Write(0); w.Write(count); w.Write(largest);
        w.Write(-1); w.Write(0); w.Write(0); w.Write((short)Width); w.Write((short)Height);
        w.Write(0x66727473); w.Write(40); // strf
        w.Write(40); w.Write(Width); w.Write(Height); w.Write((short)1); w.Write((short)24);
        w.Write(Mjpg); w.Write(Width * Height * 3); w.Write(new byte[16]);
        w.Write(0x5453494C); w.Write(videoBytes + 4); w.Write(0x69766F6D); // LIST movi
        if (output.Position != DataStart) throw new InvalidDataException("AVI 头大小异常");
        w.Flush();
    }

    // 先从帧回调解除本次录制，再在控制线程调用。可重复关闭，统计和错误仍可读取。
    public void Dispose() {
        lock (closeLock) {
            if (stopped) return;
            stopped = true;
            queue.CompleteAdding();
            worker.Join();
            queue.Dispose();
        }
    }
}
