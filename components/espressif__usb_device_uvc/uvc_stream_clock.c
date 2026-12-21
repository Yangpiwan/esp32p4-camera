/* 以100ns整周期安排发送，避免30fps被33ms舍入成30.303fps并周期性重复。 */
#include "uvc_stream_clock.h"

void uvc_stream_clock_start(uvc_stream_clock_t *clock, uint64_t now_us, uint32_t interval_100ns)
{
    clock->interval_100ns = interval_100ns ? interval_100ns : 333333;
    clock->deadline_100ns = now_us * 10 + clock->interval_100ns;
    clock->active = true;
    clock->busy = false;
}

void uvc_stream_clock_stop(uvc_stream_clock_t *clock)
{
    clock->active = false;
    clock->busy = false;
}

bool uvc_stream_clock_due(const uvc_stream_clock_t *clock, uint64_t now_us)
{
    return clock->active && !clock->busy && now_us * 10 >= clock->deadline_100ns;
}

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

void uvc_stream_clock_skip(uvc_stream_clock_t *clock, uint64_t now_us)
{
    clock->deadline_100ns += clock->interval_100ns;
    if (clock->deadline_100ns <= now_us * 10) {
        clock->deadline_100ns = now_us * 10 + clock->interval_100ns;
    }
}

void uvc_stream_clock_complete(uvc_stream_clock_t *clock)
{
    if (clock->active && clock->busy) {
        ++clock->completed;
        clock->busy = false;
    }
}

void uvc_stream_clock_abort(uvc_stream_clock_t *clock)
{
    if (clock->active && clock->busy) {
        ++clock->transfer_failed;
        clock->busy = false;
    }
}
