/* UVC取帧/提交共用的节拍策略。只由视频任务读写，不含RTOS或USB驱动调用。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t deadline_100ns; /* 下次允许发送时间，单位100ns，来自单调时钟。 */
    uint32_t interval_100ns; /* 主机提交的UVC dwFrameInterval，禁止截断成毫秒。 */
    uint32_t submitted;     /* TinyUSB真正接受的整帧；不代表主机已解码。 */
    uint32_t completed;     /* 接受提交后收到整帧发送完成回调。 */
    uint32_t submit_failed; /* TinyUSB拒绝提交，未借出缓冲，可以稍后重试。 */
    uint32_t transfer_failed; /* 已接受提交后，USB端点报告失败，帧无效。 */
    bool active;
    bool busy;             /* 为真时transport缓冲归TinyUSB持有，禁止覆盖。 */
} uvc_stream_clock_t;

/* 开始/重新协商一轮流；保留累计诊断计数，丢弃旧忙状态。 */
void uvc_stream_clock_start(uvc_stream_clock_t *clock, uint64_t now_us, uint32_t interval_100ns);
/* 停流后不再计入过期完成通知。USB层须先关闭端点，才能复用transport。 */
void uvc_stream_clock_stop(uvc_stream_clock_t *clock);
/* 判断是否到节拍且transport已归还。 */
bool uvc_stream_clock_due(const uvc_stream_clock_t *clock, uint64_t now_us);
/* 记录提交结果。拒绝提交不保留busy；严重滞后时跳过积压，避免忙循环。 */
void uvc_stream_clock_submit(uvc_stream_clock_t *clock, uint64_t now_us, bool accepted);
/* 只有在当前会话确有待完成提交时，才接受一次完成通知。 */
void uvc_stream_clock_complete(uvc_stream_clock_t *clock);

/* 异步USB错误归还transport，失败帧不得计为完成。 */
void uvc_stream_clock_abort(uvc_stream_clock_t *clock);

/* 空帧或超限帧只跳过当前节拍，不伪造USB提交失败。 */
void uvc_stream_clock_skip(uvc_stream_clock_t *clock, uint64_t now_us);
