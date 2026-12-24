/**
 * @file  camera_sensor_mode.c
 * @brief 先从视频驱动读出拍摄模式，再从摄像头芯片读出型号，两项都对才允许采集。
 *
 * 【新人导读】驱动里选了 SC2336，不能据此断定板上真的接了这颗芯片。
 * 芯片内部存放设置和状态的位置叫寄存器。这里读两个寄存器，拼成产品编号（PID）。
 * SC2336 的编号应为 0xCB3A。看到 SC2336_ID_MISMATCH，可以对照日志里的预期值和读回值。
 */
#include "camera_sensor_mode.h"
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include "esp_cam_sensor_types.h"
#include "esp_log.h"
#include "esp_video_ioctl.h"

/**
 * @brief 借用驱动已经打开的控制通路，读取芯片编号中的一个字节。
 *
 * 视频驱动使用 V4L2 这套视频设备接口。下面的 ioctl() 把“读哪个地址”的请求交给驱动，
 * 驱动再通过摄像头的控制线（SCCB）读芯片，结果放回同一个 reg 变量。
 *
 * @param fd 已打开的视频设备编号
 * @param address 要读的寄存器地址，16 位
 * @param expected 这个地址上应读到的值，1 字节
 * @return ESP_OK 表示相符，ESP_FAIL 表示没读成功，ESP_ERR_NOT_SUPPORTED 表示读出的值不同。
 */
static esp_err_t require_register(int fd, uint16_t address, uint8_t expected)
{
    /* esp_cam_sensor 的"读寄存器"入参/出参结构体：regaddr 填地址，读回后 value 存结果。 */
    esp_cam_sensor_reg_val_t reg = {.regaddr = address};
    /* V4L2 扩展控制单元：id 指定命令(ESP_CAM_SENSOR_IOC_G_REG=读寄存器)，
     * size 是载荷大小，p_u8 指向载荷（这里就是 reg 结构体）。 */
    struct v4l2_ext_control control = {
        .id = ESP_CAM_SENSOR_IOC_G_REG, .size = sizeof(reg), .p_u8 = (uint8_t *)&reg,
    };
    /* 接口允许一次提交多条命令。这次只读一个地址，所以 count 填 1，controls 指向上面那条命令。 */
    struct v4l2_ext_controls controls = {
        .ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL, .count = 1, .controls = &control,
    };
    /* 驱动读失败时没有可用的值，直接返回。只有读成功，才接着判断型号是否匹配。 */
    if (ioctl(fd, VIDIOC_G_EXT_CTRLS, &controls) != 0) return ESP_FAIL;
    if (reg.value != expected) {
        ESP_LOGE("camera_sensor", "SC2336_ID_MISMATCH reg=%04x expected=%02x actual=%lx",
                 address, expected, (unsigned long)reg.value);
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

/**
 * @brief 核对传感器送给图像处理器（ISP）的数据格式，然后检查实际连接的芯片。
 *
 * 传感器输出 RAW10，ISP 收到每个感光点的 10 位读数。处理后每个像素有红、绿、蓝三种分量，
 * 各占 5、6、5 位，合起来叫 RGB565。后者由 camera_service_start() 单独核对。
 *
 * @param fd 采集模块打开视频设备时取得的编号
 * @return 两项都通过才返回 ESP_OK。任何一步失败就把错误码交回采集模块，本次启动停止。
 */
esp_err_t camera_sensor_configure_30fps(int fd)
{
    if (fd < 0) return ESP_ERR_INVALID_ARG;
    /* VIDIOC_G_SENSOR_FMT = 读取传感器当前输出模式（由 esp_cam_sensor 配置表选定）。 */
    esp_cam_sensor_format_t mode = {0};
    if (ioctl(fd, VIDIOC_G_SENSOR_FMT, &mode) != 0) return ESP_FAIL;
    /* 同样是 1920×1080，像素格式或传输时钟也可能不同。逐项核对 30 帧模式、两条数据通道、
     * 24 MHz 外部时钟、405 MHz 接口时钟，并确认寄存器表和图像处理参数都存在。 */
    if (!mode.name || strcmp(mode.name, "MIPI_2lane_24Minput_RAW10_1920x1080_30fps") != 0 ||
        mode.format != ESP_CAM_SENSOR_PIXFORMAT_RAW10 || mode.port != ESP_CAM_SENSOR_MIPI_CSI ||
        mode.width != 1920 || mode.height != 1080 || mode.fps != 30 || mode.xclk != 24000000 ||
        mode.mipi_info.lane_num != 2 || mode.mipi_info.mipi_clk != 405000000 ||
        !mode.regs || !mode.isp_info) {
        ESP_LOGE("camera_sensor", "expected official SC2336 RAW10 1920x1080 30fps 2lane format; actual=%s",
                 mode.name ? mode.name : "null");
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* 0x3107 和 0x3108 分别给出 PID 的高、低字节，合起来应为 0xCB3A（SC2336 的芯片 ID）。 */
    esp_err_t error = require_register(fd, 0x3107, 0xcb);
    if (error != ESP_OK) return error;
    error = require_register(fd, 0x3108, 0x3a);
    if (error != ESP_OK) return error;
    /* nominal_fps=30 是驱动设置的目标值。此处还没有统计帧数，所以同时标明实际帧率未测。 */
    ESP_LOGI("camera_sensor", "SENSOR_PROFILE SC2336 official=%s PID=cb3a nominal_fps=30 actual_capture_unmeasured=1", mode.name);
    return ESP_OK;
}
