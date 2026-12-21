/* 将采集服务发布的 JPEG 接到标准 USB 视频设备，供电脑端打开预览。 */
#pragma once

#include "esp_err.h"

/* 首帧自检通过后调用一次。ESP_OK 表示 UVC 初始化成功，仍须等待主机协商开流。 */
esp_err_t camera_uvc_start(void);
