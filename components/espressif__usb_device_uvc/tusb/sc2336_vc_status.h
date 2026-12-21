/* SC2336 单相机，视频与 J15 升级分别占用 0x81 和 0x82。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SC2336_VC_STATUS_EP 0x83
#define SC2336_VC_STATUS_MAX 16
#define SC2336_VC_STATUS_DESC_LEN (7 + 5)
/* 高速 bInterval=6 对应 4 ms。VC 的 wTotalLength 不含以下两个端点描述符。 */
#define SC2336_VC_STATUS_DESCRIPTOR \
    7, 0x05, SC2336_VC_STATUS_EP, 0x03, SC2336_VC_STATUS_MAX, 0, 6, \
    5, 0x25, 0x03, SC2336_VC_STATUS_MAX, 0

/* 由图像控制任务发布状态，实际 IN 传输归 TinyUSB 任务。 */
void camera_uvc_mode_notify(bool ae, bool enabled);
void camera_uvc_auto_value_notify(uint8_t entity, uint8_t selector, int32_t value);
void camera_uvc_ct_notify(uint8_t selector, int32_t first, int32_t second);
/* 本次 USB 会话中完整发出的值通知，低 16 位白平衡，高 16 位曝光，分别循环计数。 */
uint32_t camera_uvc_status_counts(void);
void sc2336_vc_status_poll(void);
