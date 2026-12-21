/* 采集服务在分配帧缓冲前，通过此接口确认 J9 上的模组与固件匹配。 */
#pragma once
#include "esp_err.h"

/* 借用已打开的 CSI 文件描述符 fd，只读核对驱动模式及芯片 ID，调用者继续持有 fd。
 * ESP_OK 表示配置和型号吻合，实际帧率要等视频流启动后测量。 */
esp_err_t camera_sensor_configure_30fps(int fd);
