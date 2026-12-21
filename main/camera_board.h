/* 板级入口集中管理 Function EV 的 SCCB 引脚和 CSI 供电，供 app_main 上电时调用一次。 */
#pragma once
#include "esp_err.h"

/* 原样返回 esp_video_init 的结果。成功后由 camera_service 检查传感器和首帧。 */
esp_err_t camera_board_start(void);
