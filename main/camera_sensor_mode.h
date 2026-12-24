/**
 * @file  camera_sensor_mode.h
 * @brief 开拍前，检查实际接入的摄像头和驱动选择的拍摄模式是否匹配。
 *
 * 【新人导读】传感器把光转成数字，每个感光点用 10 位记录亮度（RAW10）。
 * 本模组用两条数据通道（每条一对差分线）传输像素。CSI-2 是接口规范名，通道数由模组和驱动配置决定。
 * camera_service_start() 在申请图像内存前做这项检查，避免按错误的规格读图。
 */
#pragma once
#include "esp_err.h"

/**
 * @brief 函数名里的 configure 容易让人误会。这里只核对驱动已选的 30 帧模式和芯片编号。
 * @param fd 调用者打开视频设备后取得的编号。这里只借用它读数据，设备仍由采集模块管理。
 * @return ESP_OK 表示驱动模式与芯片编号都匹配。实际每秒能收到几张图仍需测量。
 *         ESP_ERR_INVALID_ARG 表示编号为负，ESP_FAIL 表示读取失败。
 *         ESP_ERR_NOT_SUPPORTED 表示读到了数据，但模式或芯片编号与预期不符。
 */
esp_err_t camera_sensor_configure_30fps(int fd);
