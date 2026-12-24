/**
 * @file  main.c
 * @brief 220D 摄像头上电后，从这里按顺序启动各个模块。
 *
 * 【新人导读】先看下面的 app_main()。它负责把各项工作安排好，后面每拍一张图都不用再进来。
 *
 * 想看电脑上的画面是怎么来的，可以顺着这三个文件读。
 *   1. camera_board.c    让板子能给 SC2336 摄像头发指令，也能接收它送来的像素。
 *   2. camera_service.c  从驱动取出一张图，按需要缩放、旋转，再压缩成一张 JPEG 图片。
 *   3. camera_uvc.c      电脑打开预览后，通过 USB 摄像头标准协议（UVC）连续取图。
 *                        这样一张接一张发送 JPEG 图片，就是这里的 MJPEG 视频。
 *
 * 绿板 SW2 的短按和长按在 camera_keys.c 中分开处理。短按把快门通知送给电脑，
 * 后续拍照与 AMCAP 主窗口的 F3 共用 UVC 静态图通道。确认按下满 800 毫秒只记录长按，松手不补拍，画面设置保持不变。
 * 想知道调亮度后谁在改画面，先看 camera_iq.c，再看 camera_isp_controls.inc。
 * 想知道关机后哪些设置能保留，看 camera_profile.c。
 */
#include "camera_board.h"
#include "camera_service.h"
#include "camera_keys.h"
#include "camera_uvc.h"
#include "camera_iq.h"
#include "camera_profile.h"
#include "j15_update.h"
#include "power_log.h"
#include "chip_temperature.h"
#include "esp_log.h"

/**
 * @brief ESP-IDF 在上电后调用一次，先确认板子能拍出图，再向电脑提供视频服务。
 *
 * 这里说的“任务”是由 FreeRTOS（板上的操作系统）安排运行的函数。
 * 例如，采集任务创建成功后会一直取图，app_main() 返回也不会让它停下来。
 *
 * @return 无返回值。遇到必须停止的错误时，先记下出错步骤再返回。
 *         之前已启动的任务可能还在运行，排查时从第一条失败日志查起。
 */
void app_main(void)
{
    /* 第 1 步，准备 J15 接口上的固件升级和设备查询功能。
     * j15_device.c 会核对当前固件所在的存储区域，再创建维护任务。
     * 这一步失败就不再往下启动。成功也要等第 8 步，电脑才能通过 USB 通信。 */
    if (!j15_start()) {
        ESP_LOGE("camera_main", "J15_START_FAIL");
        return;
    }
    /* 第 2 步，让驱动按这块板的接线初始化摄像头。后面要通过这个驱动取图。
     * error 记录当前步骤的结果，ESP_OK 表示成功，其他值说明失败的原因。 */
    esp_err_t error = camera_board_start();
    if (error != ESP_OK) {
        ESP_LOGE("camera_main", "BOARD_START_FAIL %s", esp_err_to_name(error));
        return;
    }
    /* 第 3 步，先在板子上试拍。摄像头型号、图像格式和第一张 JPEG 都要通过检查，
     * 还要成功创建持续取图的任务。如果卡在这一步，先查采集日志，电脑还没开始取图。 */
    error = camera_service_start();
    if (error != ESP_OK) {
        ESP_LOGE("camera_main", "CAMERA_START_FAIL %s; no UVC readiness", esp_err_to_name(error));
        return;
    }
    /* 第 4 步，确认亮度、颜色等设置能用。板上的图像处理器（ISP）负责处理像素。
     * camera_iq_start() 在 camera_isp_controls.inc 里，检查参数表并应用初始设置。
     * 失败就停在这里，避免电脑显示可调的选项，板子却执行不了。 */
    if (!camera_iq_start()) {
        ESP_LOGE("camera_main", "IQ_INIT_FAIL; no USB control advertised");
        return;
    }
    /* 第 5 步，尝试恢复上次保存的画面设置。开机仍从自动曝光开始，
     * 避免沿用上次光线下的手动快门和增益。存档异常时继续启动，状态可查 profile_flags()。 */
    profile_start();
    /* 第 6 步，启动电压、电流监测。检测板是可选配件，测不到电压也允许继续预览。 */
    power_start();
    /* 第 7 步，初始化按键引脚并创建扫描任务。USB 未就绪、升级或试运行时会屏蔽按键。
     * 失败只影响按键服务。记下警告后继续启动，电脑仍能从 UVC 请求静态图。 */
    if (!camera_keys_start()) ESP_LOGW("camera_main", "KEYS_START_FAIL");
    /* 第 8 步，启动 USB 摄像头服务。电脑打开预览后，camera_uvc.c 才会向采集任务要图。 */
    error = camera_uvc_start();
    if (error == ESP_OK) {
        /* 告诉维护任务 USB 已启动。能否处理实时命令还要看当前是否在试运行或升级。 */
        j15_usb_ready();
        /* 第 9 步，定期读取 P4 芯片自身的温度。创建测温任务失败只记警告。 */
        if (!chip_temperature_start()) ESP_LOGW("camera_main", "P4_TEMP_TASK_FAIL");
    }
    /* 第 8 步失败会跳过测温，记录 UVC_START_FAIL。
     * 看到 SERVICES_STARTED 只说明板端启动成功。电脑能否收到并打开图片，要在电脑端确认。 */
    if (error != ESP_OK) ESP_LOGE("camera_main", "UVC_START_FAIL %s", esp_err_to_name(error));
    else ESP_LOGI("camera_main", "SERVICES_STARTED board=Function_EV sensor=SC2336; PC receipt must be measured separately");
}
