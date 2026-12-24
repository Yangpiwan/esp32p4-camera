/**
 * @file  camera_board.c
 * @brief 按 Function EV V1.6 板上 J9 插座的接线，启动 SC2336 摄像头驱动。
 *
 * 【新人导读】摄像头和主板之间有两条用途不同的通路。
 *   控制通路（SCCB）用两根信号线读写设置，例如读取摄像头型号、设置曝光时间。
 *   图像通路（MIPI CSI-2）把每个像素的数据送进 P4。控制指令能读通，仍要另外验证能否收到图。
 *
 * app_main() 在准备 J15 维护服务后调用本文件。驱动初始化成功后，camera_service.c 才去打开视频设备。
 */
#include "camera_board.h"
#include "esp_log.h"
#include "esp_video_init.h"

/* 板上用第 0 路 I2C 控制器与摄像头通信。下面的引脚编号按实际接线填写。
 * SCL 负责告诉双方何时读写，SDA 负责传输寄存器地址和数据。 */
#define CAMERA_SCL_PIN GPIO_NUM_8 /* SCCB 时钟线接 P4 的 GPIO8 */
#define CAMERA_SDA_PIN GPIO_NUM_7 /* SCCB 数据线接 P4 的 GPIO7 */

/**
 * @brief 把接线和供电方式交给乐鑫的 esp_video 视频驱动，上电时调用一次。
 *
 * 模组自带 24 MHz 时钟源，P4 无需再为传感器输出外部时钟（XCLK）。
 * 这个时钟和下面读写控制命令用的 100 kHz 时钟用途不同。
 *
 * @return 原样返回 esp_video_init() 的结果。ESP_OK 表示驱动初始化成功。
 *         失败时 app_main() 会打印 BOARD_START_FAIL 和具体错误名。
 */
esp_err_t camera_board_start(void)
{
    /* CSI 配置结构体：描述"摄像头怎么接、怎么供电"，供 esp_video 初始化采集硬件。 */
    const esp_video_init_csi_config_t csi = {
        .sccb_config = {
            .init_sccb = true, /* true = 由 esp_video 顺带初始化 SCCB(I2C) 驱动 */
            .i2c_config = {.port = 0, .scl_pin = CAMERA_SCL_PIN, .sda_pin = CAMERA_SDA_PIN}, /* 用 I2C 外设 0 号口，接上面两个引脚 */
            .freq = 100000, /* 每秒 10 万个时钟周期，用来传控制命令。 */
        },
        /* 这块板不通过 P4 的独立 GPIO 控制模组复位和掉电。-1 表示"没有这个引脚"。 */
        .reset_pin = -1,
        .pwdn_pin = -1,
        .dont_init_ldo = false, /* 字段问的是“是否跳过供电初始化”。填 false 让驱动开启第 3 路稳压电源（2.5 V），给图像接收电路供电。 */
    };
    /* esp_video 的总配置目前只含 CSI 一项，取 csi 的地址传入。 */
    const esp_video_init_config_t video = {.csi = &csi};
    /* BOARD_PROFILE 打印的是"准备采用"的配置。设备是否成功建立由下面的返回值判断。 */
    ESP_LOGI("camera_board", "BOARD_PROFILE Function_EV SC2336 sccb_scl=8 sccb_sda=7 reset=-1 pwdn=-1 xclk=module24MHz csi_ldo=3");
    /* 驱动读取 video 配置，准备接收图像的接口（CSI）和处理像素的硬件（ISP）。 */
    return esp_video_init(&video);
}
