/**
 * @file  usb_device_uvc.c
 * @brief 组织 USB 视频传输与状态上报。
 *
 * 【新人导读】USB 任务轮询通知，视频任务传送完整的 JPEG。按键只发事件，不持有视频缓冲。
 */
/*
 * SPDX-FileCopyrightText: 2022-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include <inttypes.h>
#include <stdatomic.h>
#include "uvc_stream_clock.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "esp_timer.h"
#include "esp_check.h"
#if CONFIG_TINYUSB_RHPORT_HS
#include "soc/hp_sys_clkrst_reg.h"
#include "soc/hp_system_reg.h"
#endif
#include "esp_private/usb_phy.h"
#include "tusb.h"
#include "usb_device_uvc.h"
#include "tusb/sc2336_vc_status.h"

static const char *TAG = "usbd_uvc";

#if CONFIG_UVC_SUPPORT_TWO_CAM
#define UVC_CAM_NUM 2
#else
#define UVC_CAM_NUM 1
#endif

#define TUSB_EVENT_EXIT         (1<<0)
#define TUSB_EVENT_EXIT_DONE    (1<<1)
#define UVC1_EVENT_EXIT         (1<<2)
#define UVC1_EVENT_EXIT_DONE    (1<<3)
#if CONFIG_UVC_SUPPORT_TWO_CAM
#define UVC2_EVENT_EXIT         (1<<4)
#define UVC2_EVENT_EXIT_DONE    (1<<5)
#endif

typedef struct {
    usb_phy_handle_t phy_hdl;
    bool uvc_init[UVC_CAM_NUM];
    uvc_format_t format[UVC_CAM_NUM];
    uvc_device_config_t user_config[UVC_CAM_NUM];
    TaskHandle_t uvc_task_hdl[UVC_CAM_NUM];
    TaskHandle_t tusb_task_hdl;
    atomic_uint interval_100ns[UVC_CAM_NUM]; /* 帧间隔以 100 纳秒计。 */
    atomic_uint session_epoch[UVC_CAM_NUM]; /* 会话号变化时丢弃上次传输的通知。 */
    atomic_uint committed_frame_index[UVC_CAM_NUM]; /* 主机选择的规格编号从 1 开始，0 表示尚未选定。 */
    atomic_bool suspended;
    atomic_bool reset_pending[UVC_CAM_NUM];
    uint32_t reset_token[UVC_CAM_NUM]; /* 每轮取消的编号。仅最新一轮的结束通知能恢复发送。 */
    atomic_uint session_resets[UVC_CAM_NUM];
    bool input_active[UVC_CAM_NUM]; /* 仅在input_lock中读写，保护start/stop回调交错。 */
    SemaphoreHandle_t input_lock;
    EventGroupHandle_t event_group;
} uvc_device_t;

static uvc_device_t s_uvc_device;

/* 申请板内 USB 物理接口。失败时原样向上返回，避免误报 UVC_READY。 */
static esp_err_t usb_phy_init(void)
{
    usb_phy_config_t phy_conf = {
        .controller = USB_PHY_CTRL_OTG,
        .otg_mode = USB_OTG_MODE_DEVICE,
        .target = USB_PHY_TARGET_INT,
#if CONFIG_TINYUSB_RHPORT_HS
        .otg_speed = USB_PHY_SPEED_HIGH,
#endif
    };
    return usb_new_phy(&phy_conf, &s_uvc_device.phy_hdl);
}

/* 同一任务处理主机命令和板端通知，避免按键任务直接操作 USB 端点。 */
static void tusb_device_task(void *arg)
{
    while (1) {
        EventBits_t uxBits = xEventGroupGetBits(s_uvc_device.event_group);
        if (uxBits & TUSB_EVENT_EXIT) {
            ESP_LOGI(TAG, "TUSB task exit");
            break;
        }
        /* 仍由 USB 事件唤醒。总线空闲时定期取出跨核发布的 VC 通知。 */
        tud_task_ext(20, false);
        sc2336_vc_status_poll();
    }
    xEventGroupSetBits(s_uvc_device.event_group, TUSB_EVENT_EXIT_DONE);
    vTaskDelete(NULL);
}

/* 电脑已选中 USB 配置。是否取视频，还要看后续的格式协商。 */
void tud_mount_cb(void)
{
    ESP_LOGI(TAG, "Mount");
}

extern void j15_detached(void);
extern void j15_frame_sent(void);

/* 断开时通知同一 USB 接口上的 J15 维护服务。 */
void tud_umount_cb(void)
{
    j15_detached();
    ESP_LOGI(TAG, "UN-Mount");
}

/* 仅记录控制请求和状态转换，不记录视频payload，供长测区分主机探测与设备停流。 */
void p4x_uvc_control_trace(unsigned ctl, unsigned stage, unsigned request, unsigned value,
                           unsigned index, unsigned length, unsigned before, unsigned after,
                           int error, unsigned frame_bytes)
{
    if (ctl >= UVC_CAM_NUM) return;
    ESP_LOGI(TAG, "UVC_CONTROL ctl=%u stage=%u request=0x%02x value=0x%04x index=%u len=%u"
             " state=%u->%u error=%d frame_bytes=%u reset_pending=%u epoch=%u",
             ctl, stage, request, value, index, length, before, after, error, frame_bytes,
             (unsigned)atomic_load(&s_uvc_device.reset_pending[ctl]),
             atomic_load(&s_uvc_device.session_epoch[ctl]));
}

/* USB reset不等于CPU重启；原USBD默认日志级别下会静默清除视频类状态。 */
void p4x_uvc_bus_event_trace(const char *name, unsigned value)
{
    ESP_LOGW(TAG, "UVC_BUS_EVENT kind=%s value=%u mounted=%u suspended=%u", name, value,
             (unsigned)tud_mounted(), (unsigned)atomic_load(&s_uvc_device.suspended));
}

/* 对照总线状态与主机选好的规格，按需调用开流或停流回调。恢复旧规格也能开流。 */
static esp_err_t uvc_sync_input(unsigned index)
{
    xSemaphoreTake(s_uvc_device.input_lock, portMAX_DELAY);
    const unsigned committed = atomic_load(&s_uvc_device.committed_frame_index[index]);
    const bool bus_streaming = tud_video_n_streaming(index, 0);
    const bool wanted = !atomic_load(&s_uvc_device.suspended) && bus_streaming &&
                        committed > 0 && committed <= UVC_FRAME_NUM;
    esp_err_t error = ESP_OK;
    if (wanted && !s_uvc_device.input_active[index]) {
        const unsigned frame_index = committed - 1;
        error = s_uvc_device.user_config[index].start_cb(s_uvc_device.format[index],
            UVC_FRAMES_INFO[index][frame_index].width, UVC_FRAMES_INFO[index][frame_index].height,
            UVC_FRAMES_INFO[index][frame_index].rate, s_uvc_device.user_config[index].cb_ctx);
        if (error == ESP_OK) s_uvc_device.input_active[index] = true;
    } else if (!wanted && s_uvc_device.input_active[index]) {
        ESP_LOGW(TAG, "UVC_INPUT_STOP cam=%u mounted=%u suspended=%u streaming=%u committed=%u"
                 " reset_pending=%u reset_token=%" PRIu32 " epoch=%u",
                 index, (unsigned)tud_mounted(), (unsigned)atomic_load(&s_uvc_device.suspended),
                 (unsigned)bus_streaming, committed, (unsigned)atomic_load(&s_uvc_device.reset_pending[index]),
                 s_uvc_device.reset_token[index], atomic_load(&s_uvc_device.session_epoch[index]));
        s_uvc_device.user_config[index].stop_cb(s_uvc_device.user_config[index].cb_ctx);
        s_uvc_device.input_active[index] = false;
    }
    xSemaphoreGive(s_uvc_device.input_lock);
    return error;
}

/* 主机挂起时清除预览快门通知，并暂停获取新帧。 */
void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    sc2336_vc_preview(false);
    /* 暂停取新帧，但TinyUSB仍可能持有旧transport，视频任务不得清busy或覆盖。 */
    atomic_store(&s_uvc_device.suspended, true);
    for (unsigned index = 0; index < UVC_CAM_NUM; ++index) uvc_sync_input(index);
    ESP_LOGI(TAG, "Suspend");
}

/* 不依赖主机第二次COMMIT；已停的流不会被自动重新打开。 */
void tud_resume_cb(void)
{
    atomic_store(&s_uvc_device.suspended, false);
    bool failed = false;
    for (unsigned index = 0; index < UVC_CAM_NUM; ++index) {
        if (uvc_sync_input(index) != ESP_OK) {
            failed = true;
            ESP_LOGE(TAG, "UVC_RESUME_FAIL cam=%u", index);
        }
    }
    if (failed) atomic_store(&s_uvc_device.suspended, true);
    ESP_LOGI(TAG, "Resume input_ready=%u", (unsigned)!failed);
}

#if (CFG_TUD_VIDEO)
//--------------------------------------------------------------------+
// USB Video
//--------------------------------------------------------------------+
#define UVC_TX_DONE_EVENT (1u << 0)
#define UVC_TX_FAIL_EVENT (1u << 1)

/* 与视频复制/提交共用同一把锁，关闭检查与实际提交之间的跨核空隙。 */
uint32_t p4x_uvc_session_reset_begin(uint_fast8_t ctl_idx)
{
    if (ctl_idx >= UVC_CAM_NUM) return 0;
    if (ctl_idx == 0) sc2336_vc_preview(false);
    xSemaphoreTake(s_uvc_device.input_lock, portMAX_DELAY);
    uint32_t token = (s_uvc_device.reset_token[ctl_idx] + 1u) & 0x7fffffffu;
    if (!token) token = 1;
    s_uvc_device.reset_token[ctl_idx] = token;
    atomic_store(&s_uvc_device.reset_pending[ctl_idx], true);
    xSemaphoreGive(s_uvc_device.input_lock);
    return token;
}

/* 由TinyUSB事件队列屏障调用；硬件已取消，旧完成已排空，才允许复用transport。 */
void p4x_uvc_session_reset_end(uint_fast8_t ctl_idx, uint32_t token)
{
    if (ctl_idx >= UVC_CAM_NUM) return;
    xSemaphoreTake(s_uvc_device.input_lock, portMAX_DELAY);
    if (s_uvc_device.reset_token[ctl_idx] == token && atomic_load(&s_uvc_device.reset_pending[ctl_idx])) {
        atomic_fetch_add(&s_uvc_device.session_epoch[ctl_idx], 1);
        atomic_fetch_add(&s_uvc_device.session_resets[ctl_idx], 1);
        atomic_store(&s_uvc_device.reset_pending[ctl_idx], false);
    }
    xSemaphoreGive(s_uvc_device.input_lock);
}

/* 调用方已持有input_lock；检查epoch与复制/提交不可分开，否则旧clock会清掉新提交的busy。 */
static bool p4x_uvc_frame_allowed_locked(unsigned index, unsigned seen_epoch)
{
    return !atomic_load(&s_uvc_device.reset_pending[index]) && !atomic_load(&s_uvc_device.suspended) &&
           seen_epoch == atomic_load(&s_uvc_device.session_epoch[index]) && tud_video_n_streaming(index, 0);
}

/* 按协商帧率取图。发出后，只有传输结束或旧会话取消完成，才能覆盖发送区。 */
static void video_task(void *arg)
{
    const unsigned index = (unsigned)(uintptr_t)arg;
    const EventBits_t exit_bit = index == 0 ? UVC1_EVENT_EXIT : (1u << 4);
    const EventBits_t exit_done_bit = index == 0 ? UVC1_EVENT_EXIT_DONE : (1u << 5);
    const uvc_device_config_t *config = &s_uvc_device.user_config[index];
    uvc_stream_clock_t clock = {0};
    unsigned seen_epoch = 0;
    uint32_t empty_frames = 0, oversize_frames = 0, stale_events = 0;
    uint32_t last_report_completed = 0;
    int64_t last_report_us = esp_timer_get_time();

    while (1) {
        if (xEventGroupGetBits(s_uvc_device.event_group) & exit_bit) break;
        uint32_t events = 0;
        xTaskNotifyWait(0, UINT32_MAX, &events, 0);
        const uint64_t now_us = (uint64_t)esp_timer_get_time();
        if (uvc_sync_input(index) != ESP_OK) {
            vTaskDelay(1);
            continue;
        }
        if (atomic_load(&s_uvc_device.suspended)) {
            if (events & UVC_TX_FAIL_EVENT) uvc_stream_clock_abort(&clock);
            else if (events & UVC_TX_DONE_EVENT) uvc_stream_clock_complete(&clock);
            vTaskDelay(1);
            continue;
        }
        if (!tud_video_n_streaming(index, 0)) {
            uvc_stream_clock_stop(&clock);
            stale_events += events != 0;
            vTaskDelay(1);
            continue;
        }
        const unsigned epoch = atomic_load(&s_uvc_device.session_epoch[index]);
        if (!clock.active || epoch != seen_epoch) {
            /* 新会话前清掉停流期间的完成通知，避免旧完成提前释放新transport。 */
            stale_events += events != 0;
            events = 0;
            uint32_t discarded = 0;
            if (xTaskNotifyWait(0, UINT32_MAX, &discarded, 0)) ++stale_events;
            seen_epoch = epoch;
            uvc_stream_clock_start(&clock, now_us, atomic_load(&s_uvc_device.interval_100ns[index]));
        }
        if (events & UVC_TX_FAIL_EVENT) uvc_stream_clock_abort(&clock);
        else if (events & UVC_TX_DONE_EVENT) uvc_stream_clock_complete(&clock);

        if (uvc_stream_clock_due(&clock, now_us)) {
            xSemaphoreTake(s_uvc_device.input_lock, portMAX_DELAY);
            if (p4x_uvc_frame_allowed_locked(index, seen_epoch)) {
                uvc_fb_t *pic = config->fb_get_cb(config->cb_ctx);
                if (!pic || !pic->buf || pic->len == 0) {
                    ++empty_frames;
                    if (pic) config->fb_return_cb(pic, config->cb_ctx);
                    uvc_stream_clock_skip(&clock, now_us);
                } else if (pic->len > config->uvc_buffer_size) {
                    ++oversize_frames;
                    config->fb_return_cb(pic, config->cb_ctx);
                    uvc_stream_clock_skip(&clock, now_us);
                } else {
                    const size_t frame_len = pic->len;
                    /* 只复制有效的 JPEG 字节。归还取帧区后，USB 独占另一块发送区。 */
                    memcpy(config->uvc_buffer, pic->buf, frame_len);
                    config->fb_return_cb(pic, config->cb_ctx);
                    const bool accepted = tud_video_n_frame_xfer(index, 0, config->uvc_buffer, frame_len);
                    uvc_stream_clock_submit(&clock, now_us, accepted);
                }
            }
            xSemaphoreGive(s_uvc_device.input_lock);
        }
        if (now_us - last_report_us >= 5000000) {
            ESP_LOGI(TAG, "UVC_STATS cam=%u dt_us=%" PRIu64 " completed_delta=%" PRIu32
                     " submitted=%" PRIu32 " completed=%" PRIu32
                     " submit_failed=%" PRIu32 " transfer_failed=%" PRIu32
                     " empty=%" PRIu32 " oversize=%" PRIu32 " stale_events=%" PRIu32 " busy=%u"
                     " reset_pending=%u session_resets=%u",
                     index, now_us - (uint64_t)last_report_us, clock.completed - last_report_completed,
                     clock.submitted, clock.completed, clock.submit_failed, clock.transfer_failed,
                     empty_frames, oversize_frames, stale_events, (unsigned)clock.busy,
                     (unsigned)atomic_load(&s_uvc_device.reset_pending[index]),
                     atomic_load(&s_uvc_device.session_resets[index]));
            last_report_us = now_us;
            last_report_completed = clock.completed;
        }
        /* 无论空帧、超限还是提交失败，都让出一个tick，避免追赶循环饿死空闲任务。 */
        vTaskDelay(1);
    }
    xEventGroupSetBits(s_uvc_device.event_group, exit_done_bit);
    vTaskDelete(NULL);
}

/* 一帧传输结束，更新预览和 J15 计数，并请视频任务回收发送区。无法据此判断电脑是否保存。 */
void tud_video_frame_xfer_complete_cb(uint_fast8_t ctl_idx, uint_fast8_t stm_idx)
{
    if (ctl_idx == 0) {
        if (!atomic_load(&s_uvc_device.suspended) && !atomic_load(&s_uvc_device.reset_pending[0]))
            sc2336_vc_preview(true);
        j15_frame_sent();
    }
    (void)stm_idx;
    if (ctl_idx < UVC_CAM_NUM && s_uvc_device.uvc_task_hdl[ctl_idx]) {
        xTaskNotify(s_uvc_device.uvc_task_hdl[ctl_idx], UVC_TX_DONE_EVENT, eSetBits);
    }
}

/* 失败意味着整帧作废；transport已由生成版TinyUSB视频类归还。 */
void tud_video_frame_xfer_failed_cb(uint_fast8_t ctl_idx, uint_fast8_t stm_idx)
{
    (void)stm_idx;
    if (ctl_idx < UVC_CAM_NUM && s_uvc_device.uvc_task_hdl[ctl_idx]) {
        xTaskNotify(s_uvc_device.uvc_task_hdl[ctl_idx], UVC_TX_FAIL_EVENT, eSetBits);
    }
}

/* 主机正式选定规格。回调成功才更新会话号，失败向主机报告参数不可用。 */
int tud_video_commit_cb(uint_fast8_t ctl_idx, uint_fast8_t stm_idx,
                        video_probe_and_commit_control_t const *parameters)
{
    (void)ctl_idx;
    (void)stm_idx;
    /* 保留主机提交的100ns单位；30fps不得截断成33ms。 */
    ESP_LOGI(TAG, "bFrameIndex: %u", parameters->bFrameIndex);
    ESP_LOGI(TAG, "dwFrameInterval: %" PRIu32 "", parameters->dwFrameInterval);
    if (ctl_idx >= UVC_CAM_NUM || parameters->bFrameIndex == 0 ||
        parameters->bFrameIndex > UVC_FRAME_NUM || parameters->dwFrameInterval == 0) {
        return VIDEO_ERROR_OUT_OF_RANGE;
    }
    atomic_store(&s_uvc_device.interval_100ns[ctl_idx], parameters->dwFrameInterval);
    int frame_index = parameters->bFrameIndex - 1;
    /* COMMIT验证与视频任务的开停回调串行，防止旧alt0停掉较新的COMMIT。 */
    xSemaphoreTake(s_uvc_device.input_lock, portMAX_DELAY);
    const uvc_device_config_t *config = &s_uvc_device.user_config[ctl_idx];
    uvc_input_start_cb_t begin = config->commit_cb ? config->commit_cb : config->start_cb;
    esp_err_t ret = begin(s_uvc_device.format[ctl_idx], UVC_FRAMES_INFO[ctl_idx][frame_index].width,
                                                               UVC_FRAMES_INFO[ctl_idx][frame_index].height, UVC_FRAMES_INFO[ctl_idx][frame_index].rate, s_uvc_device.user_config[ctl_idx].cb_ctx);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "camera init failed");
        xSemaphoreGive(s_uvc_device.input_lock);
        return VIDEO_ERROR_OUT_OF_RANGE;
    }
    s_uvc_device.input_active[ctl_idx] = true;
    atomic_store(&s_uvc_device.committed_frame_index[ctl_idx], parameters->bFrameIndex);
    atomic_store(&s_uvc_device.suspended, false);
    atomic_fetch_add(&s_uvc_device.session_epoch[ctl_idx], 1);
    xSemaphoreGive(s_uvc_device.input_lock);
    return VIDEO_ERROR_NONE;
}
#endif

/* 复制配置和回调地址，发送区仍由调用方提供，整个服务期间必须有效。 */
esp_err_t uvc_device_config(int index, uvc_device_config_t *config)
{
    ESP_RETURN_ON_FALSE(index >= 0 && index < UVC_CAM_NUM, ESP_ERR_INVALID_ARG, TAG, "index is invalid");
    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG, "config is NULL");
    ESP_RETURN_ON_FALSE(config->start_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "start_cb is NULL");
    ESP_RETURN_ON_FALSE(config->fb_get_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "fb_get_cb is NULL");
    ESP_RETURN_ON_FALSE(config->fb_return_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "fb_return_cb is NULL");
    ESP_RETURN_ON_FALSE(config->stop_cb != NULL, ESP_ERR_INVALID_ARG, TAG, "stop_cb is NULL");
    ESP_RETURN_ON_FALSE(config->uvc_buffer != NULL, ESP_ERR_INVALID_ARG, TAG, "uvc_buffer is NULL");
    ESP_RETURN_ON_FALSE(config->uvc_buffer_size > 0, ESP_ERR_INVALID_ARG, TAG, "uvc_buffer_size is 0");

    s_uvc_device.user_config[index] = *config;
    atomic_store(&s_uvc_device.interval_100ns[index], 10000000u / (index == 0 ? UVC_CAM1_FRAME_RATE : UVC_CAM2_FRAME_RATE));
    s_uvc_device.uvc_init[index] = true;
    return ESP_OK;
}

/* 在 CPU0 初始化 USB 并创建服务任务。成功仅表明板端就绪，电脑尚需枚举并请求视频。 */
esp_err_t uvc_device_init(void)
{
    ESP_RETURN_ON_FALSE(xPortGetCoreID() == 0, ESP_ERR_INVALID_STATE, TAG, "P4 USB must initialize on CPU0");
    ESP_RETURN_ON_FALSE(s_uvc_device.uvc_init[0], ESP_ERR_INVALID_STATE, TAG, "uvc device 0 not init");
#if CONFIG_UVC_SUPPORT_TWO_CAM
    ESP_RETURN_ON_FALSE(s_uvc_device.uvc_init[1], ESP_ERR_INVALID_STATE, TAG, "uvc device 1 not init, if not use, please disable CONFIG_UVC_SUPPORT_TWO_CAM");
#endif

#if CONFIG_FORMAT_MJPEG_CAM1
    s_uvc_device.format[0] = UVC_FORMAT_JPEG;
#elif CONFIG_FORMAT_H264_CAM1
    s_uvc_device.format[0] = UVC_FORMAT_H264;
#endif

#if CONFIG_UVC_SUPPORT_TWO_CAM
#if CONFIG_FORMAT_MJPEG_CAM2
    s_uvc_device.format[1] = UVC_FORMAT_JPEG;
#elif CONFIG_FORMAT_H264_CAM2
    s_uvc_device.format[1] = UVC_FORMAT_H264;
#endif
#endif

    s_uvc_device.event_group = xEventGroupCreate();
    if (s_uvc_device.event_group == NULL) {
        ESP_LOGE(TAG, "Failed to create event group");
        return ESP_FAIL;
    }

    s_uvc_device.input_lock = xSemaphoreCreateMutex();
    if (!s_uvc_device.input_lock) {
        vEventGroupDelete(s_uvc_device.event_group);
        s_uvc_device.event_group = NULL;
        return ESP_ERR_NO_MEM;
    }
    /* 先取得硬件，再启动协议栈。此时尚未创建任务，出错只清理已取得的资源。 */
    esp_err_t result = usb_phy_init();
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "USB PHY init failed rc=%d", (int)result);
    } else if (!tusb_init()) {
        ESP_LOGE(TAG, "USB Device Stack Init Fail");
        usb_del_phy(s_uvc_device.phy_hdl);
        result = ESP_FAIL;
    }
    if (result != ESP_OK) {
        s_uvc_device.phy_hdl = NULL;
        vEventGroupDelete(s_uvc_device.event_group);
        s_uvc_device.event_group = NULL;
        vSemaphoreDelete(s_uvc_device.input_lock);
        s_uvc_device.input_lock = NULL;
        return result;
    }

    BaseType_t core_id = (CONFIG_UVC_TINYUSB_TASK_CORE < 0) ? tskNO_AFFINITY : CONFIG_UVC_TINYUSB_TASK_CORE;
    if (xTaskCreatePinnedToCore(tusb_device_task, "TinyUSB", 8192, NULL, CONFIG_UVC_TINYUSB_TASK_PRIORITY,
                                &s_uvc_device.tusb_task_hdl, core_id) != pdPASS) {
        uvc_device_deinit();
        return ESP_ERR_NO_MEM;
    }
#if (CFG_TUD_VIDEO)
    core_id = (CONFIG_UVC_CAM1_TASK_CORE < 0) ? tskNO_AFFINITY : CONFIG_UVC_CAM1_TASK_CORE;
    if (xTaskCreatePinnedToCore(video_task, "UVC", 4096, NULL, CONFIG_UVC_CAM1_TASK_PRIORITY,
                                &s_uvc_device.uvc_task_hdl[0], core_id) != pdPASS) {
        uvc_device_deinit();
        return ESP_ERR_NO_MEM;
    }
#if CONFIG_UVC_SUPPORT_TWO_CAM
    core_id = (CONFIG_UVC_CAM2_TASK_CORE < 0) ? tskNO_AFFINITY : CONFIG_UVC_CAM2_TASK_CORE;
    if (xTaskCreatePinnedToCore(video_task, "UVC2", 4096, (void *)(uintptr_t)1, CONFIG_UVC_CAM2_TASK_PRIORITY,
                                &s_uvc_device.uvc_task_hdl[1], core_id) != pdPASS) {
        uvc_device_deinit();
        return ESP_ERR_NO_MEM;
    }
#endif
#endif
    ESP_LOGI(TAG, "UVC Device Start, Version: %d.%d.%d", USB_DEVICE_UVC_VER_MAJOR, USB_DEVICE_UVC_VER_MINOR, USB_DEVICE_UVC_VER_PATCH);
    return ESP_OK;
}

/* 整个 USB 服务退出或创建任务失败时使用。AMCAP 结束预览只停流，无需拆除服务。 */
esp_err_t uvc_device_deinit(void)
{
    ESP_RETURN_ON_FALSE(s_uvc_device.uvc_init[0], ESP_ERR_INVALID_STATE, TAG, "uvc device 0 not init");
#if CONFIG_UVC_SUPPORT_TWO_CAM
    ESP_RETURN_ON_FALSE(s_uvc_device.uvc_init[1], ESP_ERR_INVALID_STATE, TAG, "uvc device 1 not init, if not use, please disable CONFIG_UVC_SUPPORT_TWO_CAM");
#endif
    ESP_RETURN_ON_FALSE(s_uvc_device.event_group != NULL, ESP_ERR_INVALID_STATE, TAG, "event group is NULL");

    /* 只等待实际创建的任务；失败启动同样走此路径，等待有界，不能假报UVC_READY。 */
    for (unsigned index = 0; index < UVC_CAM_NUM; ++index) {
        if (!s_uvc_device.uvc_task_hdl[index]) continue;
        const EventBits_t exit_bit = index == 0 ? UVC1_EVENT_EXIT : (1u << 4);
        const EventBits_t done_bit = index == 0 ? UVC1_EVENT_EXIT_DONE : (1u << 5);
        xEventGroupSetBits(s_uvc_device.event_group, exit_bit);
        const EventBits_t bits = xEventGroupWaitBits(s_uvc_device.event_group, done_bit, pdTRUE, pdTRUE, pdMS_TO_TICKS(500));
        if (!(bits & done_bit)) {
            ESP_LOGW(TAG, "UVC task exit timeout cam=%u", index);
            vTaskDelete(s_uvc_device.uvc_task_hdl[index]);
        }
        s_uvc_device.uvc_task_hdl[index] = NULL;
    }
    if (s_uvc_device.tusb_task_hdl) {
        xEventGroupSetBits(s_uvc_device.event_group, TUSB_EVENT_EXIT);
        const EventBits_t bits = xEventGroupWaitBits(s_uvc_device.event_group, TUSB_EVENT_EXIT_DONE,
                                                    pdTRUE, pdTRUE, pdMS_TO_TICKS(5000));
        if (!(bits & TUSB_EVENT_EXIT_DONE)) {
            ESP_LOGW(TAG, "TinyUSB task exit timeout");
            vTaskDelete(s_uvc_device.tusb_task_hdl);
        }
        s_uvc_device.tusb_task_hdl = NULL;
    }
    /* 两类任务都结束以后再停输入，避免较新的COMMIT与收尾交错。 */
    for (unsigned index = 0; index < UVC_CAM_NUM; ++index) {
        if (s_uvc_device.user_config[index].stop_cb) {
            s_uvc_device.user_config[index].stop_cb(s_uvc_device.user_config[index].cb_ctx);
        }
        s_uvc_device.input_active[index] = false;
    }

    /* 退出通知只在任务之间传递，现在可释放事件组。 */
    vEventGroupDelete(s_uvc_device.event_group);
    s_uvc_device.event_group = NULL;

    /* 先关闭协议栈，最后归还硬件。 */
    tusb_teardown();
    if (s_uvc_device.phy_hdl) {
        usb_del_phy(s_uvc_device.phy_hdl);
        s_uvc_device.phy_hdl = NULL;
    }

    vSemaphoreDelete(s_uvc_device.input_lock);
    s_uvc_device.input_lock = NULL;
    /* 下次启动需重新登记回调。 */
    memset(s_uvc_device.uvc_init, 0, sizeof(s_uvc_device.uvc_init));

    ESP_LOGI(TAG, "UVC Device Deinit");
    return ESP_OK;
}
