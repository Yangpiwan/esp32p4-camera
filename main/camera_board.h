/**
 * @file  camera_board.h
 * @brief 提供上电时初始化摄像头硬件的入口。
 *
 * 【新人导读】app_main() 先调用这里声明的函数，成功后才启动采集。
 * 要查摄像头接了哪两个控制引脚、谁给图像接收电路供电，打开 camera_board.c。
 */
#pragma once
#include "esp_err.h"

/**
 * @brief 把摄像头的接线和供电配置交给驱动，准备好可供采集模块打开的视频设备。
 * @return ESP_OK 表示初始化成功。失败时返回驱动错误码。
 *         是否接对了型号、是否真的能拍到第一张图，由 camera_service_start() 接着检查。
 */
esp_err_t camera_board_start(void);
