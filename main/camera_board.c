/* Function EV V1.6 的 J9 接 SC2336。SCCB 传控制命令，MIPI CSI-2 传像素。
 * 此处把板级接线交给 esp_video，采集模块随后打开它注册的 CSI 设备。 */
#include "camera_board.h"
#include "esp_log.h"
#include "esp_video_init.h"

#define CAMERA_SCL_PIN GPIO_NUM_8
#define CAMERA_SDA_PIN GPIO_NUM_7

/* 用模组自带的 24 MHz 晶振启动 CSI 和 ISP，向上电入口返回驱动初始化结果。 */
esp_err_t camera_board_start(void)
{
    const esp_video_init_csi_config_t csi = {
        .sccb_config = {
            .init_sccb = true,
            .i2c_config = {.port = 0, .scl_pin = CAMERA_SCL_PIN, .sda_pin = CAMERA_SDA_PIN},
            .freq = 100000, /* SCCB 总线频率，单位 Hz。 */
        },
        /* 这块板不通过 P4 的独立 GPIO 控制模组复位和掉电。 */
        .reset_pin = -1,
        .pwdn_pin = -1,
        .dont_init_ldo = false, /* 由 esp_video 初始化 CSI PHY 所需的 LDO3，电压 2.5 V。 */
    };
    const esp_video_init_config_t video = {.csi = &csi};
    /* BOARD_PROFILE 打印的是准备采用的配置。设备是否成功建立由下面的返回值判断。 */
    ESP_LOGI("camera_board", "BOARD_PROFILE Function_EV SC2336 sccb_scl=8 sccb_sda=7 reset=-1 pwdn=-1 xclk=module24MHz csi_ldo=3");
    return esp_video_init(&video);
}
