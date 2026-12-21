// 同一 STA 消息循环内刷新宿主界面。只借用已有 StandardControls，不新建图表、线程或设备连接。
// 宿主关闭时先 Dispose。任何读取或更新异常都会停止计时器，并向宿主报告一次。
using System;
using System.Threading;
using UiTimer=System.Windows.Forms.Timer;

namespace SC2336.Uvc
{
    // 三次顺序回读。SampledUtc 标记最后一次读取完成的时间，不对应同一幅图像的元数据。
    public sealed class LiveReadings
    {
        public readonly ControlReading WhiteBalance; // K
        public readonly ControlReading Exposure;     // Windows log2 秒
        public readonly ControlReading Gain;         // 驱动档位
        public readonly DateTime SampledUtc;
        internal LiveReadings(ControlReading wb,ControlReading exposure,ControlReading gain)
        {
            WhiteBalance=wb;Exposure=exposure;Gain=gain;SampledUtc=DateTime.UtcNow;
        }
    }

    public sealed class LiveControls : IDisposable
    {
        readonly int thread=Thread.CurrentThread.ManagedThreadId;
        StandardControls source;
        UiTimer timer;
        Action<LiveReadings> updated;
        Action<Exception> failed;
        bool polling;

        // 在 Attach 同一 UI 线程调用。需宿主运行 Windows 消息循环；首次回调在首个 Tick，到期时间非实时保证。
        public static LiveControls Start(StandardControls controls,Action<LiveReadings> updated,
                                        Action<Exception> failed,int intervalMilliseconds=250)
        {
            if(controls==null)throw new ArgumentNullException("controls");
            if(updated==null)throw new ArgumentNullException("updated");
            if(failed==null)throw new ArgumentNullException("failed");
            if(intervalMilliseconds<=0)throw new ArgumentOutOfRangeException("intervalMilliseconds");
            controls.CheckThread();
            if(Thread.CurrentThread.GetApartmentState()!=ApartmentState.STA)
                throw new InvalidOperationException("请在有消息循环的 STA 界面线程使用实时读回。");
            return new LiveControls(controls,updated,failed,intervalMilliseconds);
        }
        LiveControls(StandardControls controls,Action<LiveReadings> update,Action<Exception> error,int interval)
        {
            source=controls;
            updated=update;failed=error;
            timer=new UiTimer();
            try {
                timer.Interval=interval;
                timer.Tick+=Poll;
                controls.Closing+=Dispose;
                timer.Start();
            } catch { Dispose();throw; }
        }
        public bool IsRunning { get { return timer!=null; } }

        // COM 调用或宿主事件可能嵌套泵消息。禁止重入，不允许关闭后的迟到回调访问已释放的界面。
        void Poll(object sender,EventArgs args)
        {
            if(!IsRunning || polling)return;
            polling=true;
            try {
                var wb=source.Get(ControlId.WhiteBalance);
                if(!IsRunning)return;
                var exposure=source.Get(ControlId.Exposure);
                if(!IsRunning)return;
                var gain=source.Get(ControlId.Gain);
                if(IsRunning)updated(new LiveReadings(wb,exposure,gain));
            } catch(Exception ex) {
                var report=failed;
                Dispose();
                if(report!=null)report(ex);
            } finally { polling=false; }
        }

        // 允许在更新回调中停止，也可由 StandardControls.Dispose 先行停止。借入的源仍由宿主释放。
        public void Dispose()
        {
            if(!IsRunning)return;
            if(thread!=Thread.CurrentThread.ManagedThreadId)
                throw new InvalidOperationException("请回到启动实时读回的界面线程停止。");
            var active=timer;
            timer=null;
            source.Closing-=Dispose;
            source=null;updated=null;failed=null;
            active.Tick-=Poll;
            active.Dispose();
        }
    }
}
