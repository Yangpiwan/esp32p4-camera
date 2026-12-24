/**
 * @file  camera_uvc.h
 * @brief 把板上已压缩的图像接到 USB 摄像头接口，供电脑预览。
 *
 * 【新人导读】UVC 是电脑识别和控制 USB 摄像头用的标准协议。
 * main.c 在上电时调用下面的函数，告诉 USB 组件今后去哪里取图。
 * 电脑开始预览后，组件才向 camera_service.c 要新图。上电时的试拍只验证采集能力。
 * 预览中按 SW2 或 F3 取静态图，电脑负责显示和保存，板端沿用同一套取帧和发送缓冲。
 * 具体如何响应电脑的请求，请看 camera_uvc.c 开头列出的 5 个回调。
 */
#pragma once

#include "esp_err.h"

/**
 * @brief 采集服务已通过首帧检查、图像参数已准备好时，由 app_main() 调用一次。
 * @return ESP_OK 表示板端 USB 服务启动成功。还要等电脑选好视频格式并开始取图。
 *         其他返回值表示启动失败，入口会记录 UVC_START_FAIL 并跳过后续的测温任务。
 */
esp_err_t camera_uvc_start(void);
