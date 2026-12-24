/* 以100ns整周期安排发送，避免30fps被33ms舍入成30.303fps并周期性重复。 */
#include "uvc_stream_clock.h"

/* 新会话按当前时刻重新计时，保留累计统计。未指定间隔时按约 30 帧/秒安排。 */
void uvc_stream_clock_start(uvc_stream_clock_t *clock, uint64_t now_us, uint32_t interval_100ns)
{
    clock->interval_100ns = interval_100ns ? interval_100ns : 333333;
    clock->deadline_100ns = now_us * 10 + clock->interval_100ns;
    clock->active = true;
    clock->busy = false;
}

/* 停流后不再等待旧通知。发送区的实际归还由 USB 取消流程确认。 */
void uvc_stream_clock_stop(uvc_stream_clock_t *clock)
{
    clock->active = false;
    clock->busy = false;
}

/* 检查发送区空闲且已到下一帧时间。输入取自微秒时钟，乘 10 换算到 100 纳秒。 */
bool uvc_stream_clock_due(const uvc_stream_clock_t *clock, uint64_t now_us)
{
    return clock->active && !clock->busy && now_us * 10 >= clock->deadline_100ns;
}

/* 只有提交成功才将发送区交给 USB。被拒绝时等下一次机会，避免反复重试。 */
void uvc_stream_clock_submit(uvc_stream_clock_t *clock, uint64_t now_us, bool accepted)
{
    if (accepted) {
        clock->busy = true;
        ++clock->submitted;
    } else {
        ++clock->submit_failed;
    }
    uvc_stream_clock_skip(clock, now_us);
}

/* 正常按上一帧的计划时间递推。积压时从当前时刻重新计时，避免突发补帧。 */
void uvc_stream_clock_skip(uvc_stream_clock_t *clock, uint64_t now_us)
{
    clock->deadline_100ns += clock->interval_100ns;
    if (clock->deadline_100ns <= now_us * 10) {
        clock->deadline_100ns = now_us * 10 + clock->interval_100ns;
    }
}

/* 同一次提交只记一次完成，重复或停流后的通知不计。 */
void uvc_stream_clock_complete(uvc_stream_clock_t *clock)
{
    if (clock->active && clock->busy) {
        ++clock->completed;
        clock->busy = false;
    }
}

/* 传输失败时收回发送区并单独计数，本帧不能计入已完成。 */
void uvc_stream_clock_abort(uvc_stream_clock_t *clock)
{
    if (clock->active && clock->busy) {
        ++clock->transfer_failed;
        clock->busy = false;
    }
}
