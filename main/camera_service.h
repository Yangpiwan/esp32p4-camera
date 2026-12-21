/* 采集模块从 CSI 取出 RGB565，硬件压缩后发布最新一张 JPEG。
 * 单路 USB 消费者只拿到副本，帧缓冲的生命周期由采集模块管理。 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define CAMERA_FRAME_WIDTH 1920u
#define CAMERA_FRAME_HEIGHT 1080u
#define CAMERA_TARGET_FPS 30u
#define CAMERA_JPEG_CAPACITY (1024u * 1024u) /* 每块 JPEG 数据缓冲的可用容量，单位字节。 */
#define CAMERA_USB_JPEG_BUDGET 225280u /* 允许发布的单帧上限为 220 KiB，小于缓冲容量。 */
#define CAMERA_FRAME_WAIT_MS 45u /* 一次取帧中等待互斥锁与新帧通知共用的毫秒预算。 */

typedef struct {
    uint32_t sequence; /* 每次成功取出 CSI 缓冲加一，含预热帧和随后被拒的帧，允许回绕。 */
    int64_t captured_us; /* DQBUF 返回时的单调时钟读数，单位微秒。曝光开始时间未知。 */
} camera_frame_info_t;

/* 上电调用一次。首张真实 JPEG 通过边界检查且采集任务已创建才返回 ESP_OK。 */
esp_err_t camera_service_start(void);

/* UVC 开流和停流都会更新会话号并唤醒等待者，新会话只读取新采集的帧。 */
void camera_service_set_streaming(bool active);

/* 调用者提供 capacity 字节的 buffer 和可写的 info。成功返回实际复制字节数。
 * 未就绪、停流、切换会话、容量不足或等待超时都返回 0，此时不要发送上次的内容。 */
size_t camera_service_copy_latest(uint8_t *buffer, size_t capacity, camera_frame_info_t *info);
/* 只供 J15 的 EP0 任务顺序调用。独立快照不消耗 UVC 的新帧通知。 */
bool camera_sdk_snapshot(uint32_t meta[4]);
const uint8_t *camera_sdk_chunk(uint16_t ticket, uint16_t index, uint16_t length);
