/* 从视频驱动读回已选模式，再向 SC2336 读取芯片标识。任一检查失败就阻止采集启动。
 * 模式由 esp_cam_sensor 的配置表选择，本模块不改传感器时序。 */
#include "camera_sensor_mode.h"
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include "esp_cam_sensor_types.h"
#include "esp_log.h"
#include "esp_video_ioctl.h"

/* 复用驱动持有的 SCCB 读一个 ID 字节。读失败和读到其他型号分别返回不同的错误。 */
static esp_err_t require_register(int fd, uint16_t address, uint8_t expected)
{
    esp_cam_sensor_reg_val_t reg = {.regaddr = address};
    struct v4l2_ext_control control = {
        .id = ESP_CAM_SENSOR_IOC_G_REG, .size = sizeof(reg), .p_u8 = (uint8_t *)&reg,
    };
    struct v4l2_ext_controls controls = {
        .ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL, .count = 1, .controls = &control,
    };
    if (ioctl(fd, VIDIOC_G_EXT_CTRLS, &controls) != 0) return ESP_FAIL;
    if (reg.value != expected) {
        ESP_LOGE("camera_sensor", "SC2336_ID_MISMATCH reg=%04x expected=%02x actual=%lx",
                 address, expected, (unsigned long)reg.value);
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

/* 核对传感器送入 ISP 的 RAW10 模式。ISP 输出的 RGB565 在 camera_service_start 中另行回读。 */
esp_err_t camera_sensor_configure_30fps(int fd)
{
    if (fd < 0) return ESP_ERR_INVALID_ARG;
    esp_cam_sensor_format_t mode = {0};
    if (ioctl(fd, VIDIOC_G_SENSOR_FMT, &mode) != 0) return ESP_FAIL;
    /* 即使分辨率相同，也要匹配双通道时序、外部时钟与 ISP 参数。两个时钟字段均以 Hz 计。 */
    if (!mode.name || strcmp(mode.name, "MIPI_2lane_24Minput_RAW10_1920x1080_30fps") != 0 ||
        mode.format != ESP_CAM_SENSOR_PIXFORMAT_RAW10 || mode.port != ESP_CAM_SENSOR_MIPI_CSI ||
        mode.width != 1920 || mode.height != 1080 || mode.fps != 30 || mode.xclk != 24000000 ||
        mode.mipi_info.lane_num != 2 || mode.mipi_info.mipi_clk != 405000000 ||
        !mode.regs || !mode.isp_info) {
        ESP_LOGE("camera_sensor", "expected official SC2336 RAW10 1920x1080 30fps 2lane format; actual=%s",
                 mode.name ? mode.name : "null");
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* 0x3107 和 0x3108 分别给出 PID 的高、低字节，合起来应为 0xCB3A。 */
    esp_err_t error = require_register(fd, 0x3107, 0xcb);
    if (error != ESP_OK) return error;
    error = require_register(fd, 0x3108, 0x3a);
    if (error != ESP_OK) return error;
    ESP_LOGI("camera_sensor", "SENSOR_PROFILE SC2336 official=%s PID=cb3a nominal_fps=30 actual_capture_unmeasured=1", mode.name);
    return ESP_OK;
}
