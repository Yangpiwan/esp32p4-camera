/**
 * @file  chip_temperature.h
 * @brief 读取 ESP32-P4 芯片内部的温度，供电脑通过 USB 查询。
 *
 * 【新人导读】这里测的是主控芯片自身的温度，不能用来判断环境、摄像头或灯板的温度。
 * 后台任务约每秒测一次。电脑查询时直接取最近一次结果，无需等待传感器重新测量。
 * J15 维护应答把温度和状态放在一个 32 位整数的高 20 位。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/**
 * @brief 视频服务启动后创建后台测温任务。
 * @return true 仅表示任务已创建。传感器初始化和第一次读取由任务执行，失败也不影响视频预览。
 */
bool chip_temperature_start(void);

/**
 * @brief 从内存读取最近一次测温结果，低 12 位留给其他状态。
 * @return 高 4 位为固定标记，再往下是 4 位状态和 12 位温度。只在状态为 TEMP_VALID 时读取温度，
 *         单位为 0.1 ℃。正在更新或有效样本超过 3 秒时，返回 TEMP_STALE，表示本次读数不可用。
 */
uint32_t chip_temperature_health(void);
