/**
 * @file  sc2336_vc_status.h
 * @brief 声明按键与 USB 任务共用的状态通知接口。
 *
 * 【新人导读】快门通知的完成只代表 USB 传输结束，电脑保存照片需要单独确认。
 */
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
/* SW2 独立短按和诊断命令 UVCT 均可调用。快门与图像属性共用 EP 0x83。 */
void camera_uvc_shutter_notify(void);
/* 本 USB 会话的成对发送完成数和丢弃数。主机保存结果不在此计数内。 */
void camera_uvc_shutter_counts(uint32_t *sent, uint32_t *lost);
/* TinyUSB 任务报告实际帧发送完成或停流。 */
void sc2336_vc_preview(bool frame);
/* 本次 USB 会话中完整发出的值通知，低 16 位白平衡，高 16 位曝光，分别循环计数。 */
uint32_t camera_uvc_status_counts(void);
/* 由 TinyUSB 任务轮询，每次最多提交一个通知，上一包完成前不可重写。 */
void sc2336_vc_status_poll(void);
