/**
 * @file  camera_af.h
 * @brief 声明可选的光学测试接口。预览评分接口由 camera_detail.h 提供。
 *
 * 【新人导读】提交、推进和取样由三个任务分工完成，读取状态不会移动镜头。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "camera_detail.h" /* 兼容早期只包含本头文件的调用方。 */

/* KEY1 第 1 个标志字的光学状态。两种编译配置都使用同一套位号。 */
enum {
    AF_BUSY_FLAG = 1u << 7,
    AF_NO_DRIVER_FLAG = 1u << 8,
    AF_STATE_SHIFT = 9
};

/** @brief 请求光学搜索。返回 true 后仍应查询状态，确认驱动是否可用。 */
bool camera_af_request(void);
/** @brief 按键任务推进一次搜索，live 为假时取消正在进行的搜索。 */
void camera_af_poll(bool live);
/** @brief 用 size 字节的 RGB565 整帧评分，以出队微秒数 dequeued_us 排除过早的样本。 */
void camera_af_sample(const uint8_t *rgb565, size_t size, int64_t dequeued_us);
/** @brief 光学搜索占用镜头时返回 true，本次增强请求会标为失败，结束后需重新触发。 */
bool camera_af_is_running(void);
/** @brief 向 score 写入最近的中值，返回搜索状态和驱动标志。 */
uint32_t camera_af_status(uint32_t *score);
