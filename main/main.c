/* Function EV 板的上电入口。沿 camera_board → camera_service → camera_uvc 看一帧如何送到电脑。
 * J15 同时枚举 UVC 和 WinUSB。升级任务等待采集停稳后再写入空闲的应用分区。 */
#include "camera_board.h"
#include "camera_service.h"
#include "camera_uvc.h"
#include "camera_iq.h"
#include "camera_profile.h"
#include "j15_update.h"
#include "power_log.h"
#include "chip_temperature.h"
#include "esp_log.h"

/* 按依赖顺序启动。任一步失败就停止后续初始化，已启动的任务仍可能在运行。 */
void app_main(void)
{
    if (!j15_start()) { ESP_LOGE("camera_main","J15_START_FAIL"); return; }
    /* 先建立控制总线和图像通路，采集服务才能打开 CSI 设备。 */
    esp_err_t error = camera_board_start();
    if (error != ESP_OK) {
        ESP_LOGE("camera_main", "BOARD_START_FAIL %s", esp_err_to_name(error));
        return;
    }
    /* 核对传感器和输出格式，等到第一张 JPEG 通过边界检查后才允许注册 USB。 */
    error = camera_service_start();
    if (error != ESP_OK) {
        ESP_LOGE("camera_main", "CAMERA_START_FAIL %s; no UVC readiness", esp_err_to_name(error));
        return;
    }
    /* 返回后由后台任务和 UVC 回调接力。电脑是否收到图像，要看接收器的实收计数。 */
    if (!camera_iq_start()) {
        ESP_LOGE("camera_main", "IQ_INIT_FAIL; no USB control advertised");
        return;
    }
    /* 先恢复上次已提交的值，再让主机查询 UVC 属性。 */
    profile_start();
    /* 电源检测独立启动，未接检测板或校准失败不阻断视频。 */
    power_start();
    error = camera_uvc_start();
    if (error == ESP_OK) {
        j15_usb_ready();
        /* 视频就绪后再分配可选的测温任务，失败时仍可预览和升级。 */
        if (!chip_temperature_start()) ESP_LOGW("camera_main", "P4_TEMP_TASK_FAIL");
    }
    if (error != ESP_OK) ESP_LOGE("camera_main", "UVC_START_FAIL %s", esp_err_to_name(error));
    else ESP_LOGI("camera_main", "SERVICES_STARTED board=Function_EV sensor=SC2336; PC receipt must be measured separately");
}
