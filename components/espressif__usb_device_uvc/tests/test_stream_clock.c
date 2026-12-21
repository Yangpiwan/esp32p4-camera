/* 故障注入直接调用产品调度策略；失败提交不得锁死，重开不得继承旧忙状态。 */
#include <stdio.h>
#include <stdint.h>
#include "uvc_stream_clock.h"
#define CHECK(value) do { if (!(value)) { fprintf(stderr, "line %d: %s\n", __LINE__, #value); return 1; } } while (0)
int main(void)
{
    uvc_stream_clock_t clock = {0};
    uvc_stream_clock_start(&clock, 0, 333333);
    CHECK(!uvc_stream_clock_due(&clock, 33333));
    CHECK(uvc_stream_clock_due(&clock, 33334));
    uvc_stream_clock_submit(&clock, 33334, false);
    CHECK(!clock.busy && clock.submit_failed == 1 && clock.submitted == 0);
    CHECK(uvc_stream_clock_due(&clock, 66667));
    uvc_stream_clock_submit(&clock, 66667, true);
    CHECK(clock.busy && clock.submitted == 1 && clock.completed == 0);
    CHECK(!uvc_stream_clock_due(&clock, 200000));
    uvc_stream_clock_complete(&clock);
    CHECK(!clock.busy && clock.completed == 1);
    uvc_stream_clock_start(&clock, 300000, 333333);
    uvc_stream_clock_submit(&clock, 333334, true);
    uvc_stream_clock_abort(&clock);
    CHECK(!clock.busy && clock.transfer_failed == 1 && clock.completed == 1);
    uvc_stream_clock_complete(&clock); /* 失败后不接受第二份完成通知。 */
    CHECK(clock.completed == 1);
    uvc_stream_clock_stop(&clock);
    uvc_stream_clock_complete(&clock);
    CHECK(clock.completed == 1);
    uvc_stream_clock_start(&clock, 1000000, 333333);
    CHECK(!clock.busy && !uvc_stream_clock_due(&clock, 1000000));
    CHECK(uvc_stream_clock_due(&clock, 1033334));
    uvc_stream_clock_submit(&clock, 2000000, false);
    CHECK(!uvc_stream_clock_due(&clock, 2000000)); /* 错过节拍也不连续追赶、饿死USB任务。 */
    CHECK(uvc_stream_clock_due(&clock, 2033334));

    uvc_stream_clock_t soak = {0};
    uvc_stream_clock_start(&soak, 0, 333333);
    uint64_t now = 0;
    for (unsigned i = 1; i <= 108000; ++i) {
        now = ((uint64_t)i * 333333 + 9) / 10;
        CHECK(uvc_stream_clock_due(&soak, now));
        const bool accepted = i % 101 != 0;
        uvc_stream_clock_submit(&soak, now, accepted);
        uvc_stream_clock_complete(&soak);
    }
    CHECK(now == 3599996400ULL); /* 一小时/108000帧，33ms实现会提前35.9964秒。 */
    CHECK(soak.submitted == 106931 && soak.submit_failed == 1069);
    CHECK(soak.completed == soak.submitted && !soak.busy);
    puts("PASS: 108000 synthetic slots, failed-submit recovery, stop/reopen, exact 100ns cadence");
    return 0;
}
