/**
 * @file  camera_frame_policy.h
 * @brief 帮助采集任务把单张 JPEG 控制在 USB 发送预算内，并在有余量时逐步恢复压缩质量。
 *
 * 【新人导读】在 camera_service.c 的 capture_frame() 里按下面的顺序使用。
 *   编码过程中，图片太大时用 camera_jpeg_lower_quality() 算出下一档，再压缩同一张图。
 *   编码结束后，用 camera_jpeg_publishable() 核对长度和首尾标记。检查不通过就丢掉。
 *   正常预览中，用 camera_jpeg_recover() 根据连续多帧的大小，选择下一帧的首试质量。
 * 这里不保存图片，也不操作硬件。图像内存仍由采集模块管理。
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief 检查压缩后的 JPEG 图片是否满足 USB 视频发送前的基本要求。
 *
 * 能放进编码缓冲区的图片，仍可能超过 USB 允许发送的大小。两个限制都要通过。
 *
 * @param jpeg     JPEG 数据起始地址（只读）
 * @param size     本帧有效字节数
 * @param capacity 缓冲区允许使用的总容量（字节），size 不得超过它
 * @param reserve  需另留的附加数据空间（字节），本版调用传 0
 * @param budget   单帧 USB 发送预算（字节），有效数据 + reserve 合计不得超过
 * @return true = 长度与首尾标记合法可发布（内容能否解码由接收端另查）；false = 拒收
 */
bool camera_jpeg_publishable(const uint8_t *jpeg, size_t size, size_t capacity,
                             size_t reserve, size_t budget);

/**
 * @brief 给出下一次压缩的质量档位。数字越小，图片通常越小，也会损失更多细节。
 *
 * 从 72 起步，依次降到 56、40、24、16、8。到 8 后由调用者停止重试。
 *
 * @param current 采集任务当前使用的质量档位，从 72 起步
 * @return 下一次应尝试的档位（已到最低 8 时仍返回 8）
 */
unsigned camera_jpeg_lower_quality(unsigned current);

/**
 * @brief 连续 90 张预览图均未超过单帧预算的 65% 时，允许下一张提高一档质量。
 * @param current 当前 JPEG 质量档位
 * @param bytes 本帧 JPEG 有效字节数
 * @param budget 单帧发送上限（字节）
 * @param stable 采集任务独占的连续帧计数，传入有效地址。更换预览会话或编码失败时由调用者清零。
 * @return 下一张图第一次编码所用的档位，最高为 72。
 */
unsigned camera_jpeg_recover(unsigned current, size_t bytes, size_t budget, unsigned *stable);
