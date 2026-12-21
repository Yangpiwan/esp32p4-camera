// 离线验证。使用系统编码器生成的纯色测试帧和 Windows AVI 读取器，不访问相机。
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

static class MjpegRecorderTest {
    [DllImport("avifil32.dll")] static extern void AVIFileInit();
    [DllImport("avifil32.dll")] static extern void AVIFileExit();
    [DllImport("avifil32.dll", CharSet = CharSet.Unicode)] static extern int AVIFileOpenW(out IntPtr file, string path, uint mode, IntPtr clsid);
    [DllImport("avifil32.dll")] static extern int AVIFileGetStream(IntPtr file, out IntPtr stream, uint type, int n);
    [DllImport("avifil32.dll")] static extern int AVIStreamLength(IntPtr stream);
    [DllImport("avifil32.dll")] static extern int AVIStreamRead(IntPtr stream, int at, int count, [Out] byte[] data, int size, out int bytes, out int samples);
    [DllImport("avifil32.dll")] static extern int AVIFileRelease(IntPtr file);
    [DllImport("avifil32.dll")] static extern int AVIStreamRelease(IntPtr stream);

    static void Check(bool ok, string step) { if (!ok) throw new InvalidDataException(step); }
    static byte[] Jpeg(int i) {
        using (var b = new Bitmap(1920,1080))
        using (var g = Graphics.FromImage(b))
        using (var s = new MemoryStream()) {
            g.Clear(Color.FromArgb(32 + i * 16, 130, 165));
            b.Save(s, ImageFormat.Jpeg);
            var data = s.ToArray();
            if (data.Length % 2 == i % 2) return data;
            // 插入合法的 JPEG 注释，使长度奇偶交替，验证 AVI 字节填充。
            return data.Take(2).Concat(new byte[] {255,254,0,3,65}).Concat(data.Skip(2)).ToArray();
        }
    }

    // 独立检查头、块长度及 idx1 地址；按倒序通过 Windows 解复用器再次取帧、解码。
    static void Validate(byte[] f, byte[][] frames) {
        Func<int,int> read = i => BitConverter.ToInt32(f,i);
        Func<int,string> tag = i => Encoding.ASCII.GetString(f,i,4);
        Check(tag(0)=="RIFF" && tag(8)=="AVI " && read(4)==f.Length-8 && tag(220)=="movi","RIFF");
        Check(read(48)==frames.Length && read(64)==1920 && read(68)==1080 && read(32)==33333,"avih");
        Check(tag(108)=="vids" && tag(112)=="MJPG" && read(128)==1 && read(132)==30 && read(140)==frames.Length,"strh");
        int idx = 220 + read(216);
        Check(tag(idx)=="idx1" && idx+8+16*frames.Length==f.Length && read(idx+4)==16*frames.Length,"idx1");
        int offset=224;
        for(int i=0;i<frames.Length;i++) {
            int pos = idx + 8 + i*16, n = frames[i].Length;
            Check(tag(pos)=="00dc" && read(pos+4)==16 && read(pos+8)+220==offset && read(pos+12)==n,"offset");
            Check(tag(offset)=="00dc" && read(offset+4)==n && f.Skip(offset+8).Take(n).SequenceEqual(frames[i]),"chunk");
            offset += 8 + n + (n&1);
        }
        Check(offset==idx,"aligned");
    }
    static void ReadWindows(string path, byte[][] frames) {
        AVIFileInit();
        IntPtr file=IntPtr.Zero, stream=IntPtr.Zero;
        try {
            int hr=AVIFileOpenW(out file,path,0,IntPtr.Zero);
            Check(hr==0,"AVIFileOpenW "+hr.ToString("x"));
            Check(AVIFileGetStream(file,out stream,0x73646976,0)==0,"AVIFileGetStream");
            Check(AVIStreamLength(stream)==frames.Length,"AVIStreamLength");
            for (int i=frames.Length-1; i>=0; i--) {
                int bytes, samples;
                var data=new byte[frames[i].Length+2];
                Check(AVIStreamRead(stream,i,1,data,data.Length,out bytes,out samples)==0,"AVIStreamRead");
                Check(samples==1 && bytes==frames[i].Length && data.Take(bytes).SequenceEqual(frames[i]),"source bytes");
                using(var ms=new MemoryStream(data,0,bytes))
                using(var bitmap=new Bitmap(ms)) {
                    Check(bitmap.Width==1920 && bitmap.Height==1080 && Math.Abs(bitmap.GetPixel(900,450).R-(32+i*16))<5,"decoded image");
                }
            }
        } finally {
            if(stream!=IntPtr.Zero)AVIStreamRelease(stream);
            if(file!=IntPtr.Zero)AVIFileRelease(file);
            AVIFileExit();
        }
    }
    sealed class BlockedOutput : MemoryStream {
        internal ManualResetEvent reached = new ManualResetEvent(false), release = new ManualResetEvent(false);
        public override void Write(byte[] b,int p,int n) {
            if (n>1000) { reached.Set(); if(!release.WaitOne(5000))throw new IOException("test timed out"); }
            base.Write(b,p,n);
        }
    }
    sealed class BrokenOutput : MemoryStream {
        int seen;
        public override void Write(byte[] b,int p,int n) {
            if(n>1000 && ++seen==2) {
                base.Write(b,p,n/2);
                throw new IOException("simulated partial write");
            }
            base.Write(b,p,n);
        }
    }
    static void Run(string folder) {
        var frames=Enumerable.Range(0,8).Select(Jpeg).ToArray();
        string path=Path.Combine(folder,"合成帧.avi");
        var rec=new MjpegRecorder(path);
        using(rec) {
            foreach(var jpeg in frames)rec.Push(jpeg);
            rec.Push(null);rec.Push(new byte[3]);rec.Push(new byte[4]);rec.Push(new byte[4147201]);
        }
        rec.Dispose();rec.Push(frames[0]);
        Check(rec.Frames==8 && rec.Dropped==4 && rec.Error==null,"success stats "+rec.Error);
        var avi=File.ReadAllBytes(path);
        Validate(avi,frames);
        ReadWindows(path,frames);
        Console.WriteLine("PASS synthetic 1920x1080 MJPG/30, 8 frames, AVI header + idx1 + Windows reverse seek, exact original JPEGs, decodes, 4 invalid inputs rejected");
        try {using(var r=new MjpegRecorder(path)){throw new Exception("overwritten");}} catch(IOException) {}
        Check(File.ReadAllBytes(path).SequenceEqual(avi),"no overwrite");
        var empty=new MemoryStream();
        using(rec=new MjpegRecorder(empty,10000)){}
        Check(rec.Error!=null && rec.Frames==0,"empty");
        Console.WriteLine("PASS existing file untouched, empty recording reported, repeated close safe");
        var limited=new MemoryStream();
        using(rec=new MjpegRecorder(limited,avi.Length-1)){foreach(var b in frames)rec.Push(b);}
        Check(rec.Error!=null && rec.Frames==7 && rec.Dropped==1,"file limit");
        Validate(limited.ToArray(),frames.Take(7).ToArray());
        var broken=new BrokenOutput();
        using(rec=new MjpegRecorder(broken,avi.Length)){foreach(var b in frames)rec.Push(b);}
        Check(rec.Error!=null && rec.Frames==1 && rec.Dropped>=1,"disk failure");
        Validate(broken.ToArray(),frames.Take(1).ToArray());
        Console.WriteLine("PASS size limit and simulated partial write reported; index retains complete frames only");
        var blocked=new BlockedOutput();
        using(rec=new MjpegRecorder(blocked,100000000)) {
            rec.Push(frames[0]);
            Check(blocked.reached.WaitOne(3000),"blocked write");
            var watch=Stopwatch.StartNew();
            for(int i=0;i<5000;i++)rec.Push(frames[0]);
            watch.Stop();blocked.release.Set();
            Check(watch.ElapsedMilliseconds<1500,"producer waited on disk");
        }
        Check(rec.Frames==13 && rec.Dropped==4988 && rec.Error==null,"queue bound");
        Validate(blocked.ToArray(),Enumerable.Repeat(frames[0],13).ToArray());
        Console.WriteLine("PASS producer continues with blocked sink, bounded 12-frame queue, 4988 excess frames counted");
        for(int i=0;i<25;i++) {
            var m=new MjpegRecorder(new MemoryStream(),20000000);
            var producer=new Thread(delegate(){for(int k=0;k<5000;k++)m.Push(frames[0]);});
            producer.Start();m.Dispose();producer.Join();
            m.Dispose();
        }
        Console.WriteLine("PASS 25 concurrent close tests; offline inputs only");
    }
    public static int Main(string[] args) {
        try{ Run(args[0]);return 0; }catch(Exception e){Console.Error.WriteLine(e);return 1;}
    }
}
