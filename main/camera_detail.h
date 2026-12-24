/**
 * @file camera_detail.h
 * @brief 从整帧读出中心纹理强度，供手动找距和光学测试共用。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

/* 调用者保证 pixels 是一整张 RGB565 图，函数返回后不再持有这块内存。 */
uint32_t camera_detail_score(const uint16_t *pixels);

/** @brief 采集任务在 JPEG 编码前借用取景后的 RGB565 帧，供手动找距。pixels 为空表示停流。
 *  size 以字节计，captured_us 以微秒计。 */
void camera_preview_detail_sample(const uint8_t *pixels, size_t size, int64_t captured_us);
/** @brief 返回最近的有效标志、采样号和中心纹理分数。 */
uint32_t camera_preview_detail(void);
