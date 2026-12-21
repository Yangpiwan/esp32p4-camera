/* UVC 回调把电脑的开停请求交给采集服务，并把新 JPEG 复制到 USB 传输缓冲。
 * 预览只走内存。新 COMMIT 通过图像控制接口恢复默认曝光模式。 */
#include "camera_uvc.h"
#include "j15_update.h"
#include "camera_iq.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdint.h>
#include "camera_service.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "usb_device_uvc.h"
#ifdef SC2336_NATIVE_UVC
#include "camera_ct.h"
#include "camera_profile.h"
#include "camera_ptz.h"
#include "sc2336_vc_status.h"
#endif

static const char *TAG = "camera_uvc";
static uvc_fb_t frame; /* 单路取帧回调复用，len 只描述这一次复制的有效字节。 */

#ifdef SC2336_NATIVE_UVC
/* UVC 1.1 相机终端。缩放档 100 为原画幅，0～75 为缩小居中，125～200 为裁切放大。
 * 平移/俯仰单位为角秒，旋转为有符号角度。
 * 这些控制只影响后续画面，不加入旧版 NVS 和 J15 固定长度的参数表。 */
enum { CT_SET=1, CT_CUR=0x81, CT_MIN, CT_MAX, CT_RES, CT_LEN, CT_INFO, CT_DEF };
typedef struct {
    uint8_t selector, bytes;
    int min, max, step, initial;
} ct_range_t;
static const ct_range_t ct_ranges[] = {
    {CT_PRIORITY, 1, 0, 1, 1, 0},
    {CT_ZOOM, 2, 0, 200, 25, 100},
    {CT_PAN_TILT, 8, -36000, 36000, 3600, 0},
    {CT_ROLL, 2, -180, 180, 1, 0}
};

static const ct_range_t *ct_find(uint8_t selector)
{
    for (size_t i=0; i<sizeof(ct_ranges)/sizeof(ct_ranges[0]); ++i)
        if (ct_ranges[i].selector==selector) return &ct_ranges[i];
    return NULL;
}

/* 先核对 SETUP，包括 GET_INFO 与 GET_LEN 的独立长度。 */
int camera_ct_length(uint8_t selector, uint8_t request, uint16_t length)
{
    const ct_range_t *r=ct_find(selector);
    if (!r) return IQ_SELECTOR;
    if (selector!=CT_PRIORITY && !camera_ptz_available()) return IQ_SELECTOR;
    if (request!=CT_SET && (request<CT_CUR || request>CT_DEF)) return IQ_BAD_REQUEST;
    unsigned n=request==CT_INFO ? 1 : request==CT_LEN ? 2 : r->bytes;
    return length==n ? IQ_OK : IQ_BAD_REQUEST;
}

static int32_t ct_load(const uint8_t *src, unsigned n)
{
    uint32_t value=0;
    for (unsigned i=0; i<n; ++i) value|=(uint32_t)src[i]<<(8*i);
    return (int32_t)value;
}
static void ct_store(uint8_t *dst, unsigned n, int32_t value)
{
    for (unsigned i=0; i<n; ++i) dst[i]=(uint8_t)((uint32_t)value>>(8*i));
}
static bool ct_valid(const ct_range_t *r, int32_t value)
{
    return value>=r->min && value<=r->max && (value-r->min)%r->step==0;
}

/* 平移和俯仰作为一对提交。全画幅和缩小档回中，平移引起的自动放大也要告知主机。 */
static int ct_write(const ct_range_t *r, const uint8_t *data)
{
    const bool pair=r->selector==CT_PAN_TILT;
    int32_t first=ct_load(data,pair ? 4 : r->bytes);
    int32_t second=pair ? ct_load(data+4,4) : 0;
    /* CT_ROLL_ABSOLUTE 为有符号小端 16 位，CT_ZOOM_ABSOLUTE 仍按无符号档位检查。 */
    if (r->selector==CT_ROLL) first=(int16_t)first;
    if (!ct_valid(r,first) || (pair && !ct_valid(r,second))) return IQ_RANGE;
    if (r->selector==CT_PRIORITY) {
        int rc=camera_low_light(true,&first);
        if (rc==IQ_OK) camera_uvc_ct_notify(CT_PRIORITY,first,0);
        return rc;
    }
    int z,x,y,roll;
    camera_ptz_get(&z,&x,&y,&roll);
    int next_z=z, next_x=x, next_y=y;
    if (r->selector==CT_ZOOM) {
        next_z=first;
        if (next_z<=100) next_x=next_y=0;
    } else if (pair) {
        next_x=first;
        next_y=second;
    } else roll=first;
    if (camera_ptz_set(next_z,next_x,next_y,roll)!=ESP_OK) return IQ_BUSY;
    camera_ptz_get(&next_z,&next_x,&next_y,&roll);
    if (next_z!=z) camera_uvc_ct_notify(CT_ZOOM,next_z,0);
    if (next_x!=x || next_y!=y) camera_uvc_ct_notify(CT_PAN_TILT,next_x,next_y);
    return IQ_OK;
}

/* GET_CUR 读取拍摄任务已接受的配置。USB 成功不代表下一帧已经完成编码。 */
int camera_ct_request(uint8_t selector, uint8_t request, uint8_t *data)
{
    const ct_range_t *r=ct_find(selector);
    if (!r) return IQ_SELECTOR;
    if (!data) return IQ_BAD_REQUEST;
    if (request==CT_SET) {
        if (!profile_begin_edit()) return IQ_BUSY;
        int rc=ct_write(r,data);
        profile_end_edit(false); /* 取景与低照度不持久化，仍需和升级、复位互斥。 */
        return rc;
    }
    if (request==CT_LEN) {ct_store(data,2,r->bytes); return IQ_OK;}
    if (request==CT_INFO) {
        data[0]=selector==CT_ROLL ? 3 : 11;
        return IQ_OK;
    }
    int32_t first, second=0;
    switch (request) {
    case CT_MIN: first=second=r->min; break;
    case CT_MAX: first=second=r->max; break;
    case CT_RES: first=second=r->step; break;
    case CT_DEF: first=second=r->initial; break;
    case CT_CUR:
        if (selector==CT_PRIORITY) {
            int rc=camera_low_light(false,&first);
            if (rc!=IQ_OK) return rc;
        } else {
            int z,x,y,roll;
            camera_ptz_get(&z,&x,&y,&roll);
            first=selector==CT_ZOOM ? z : selector==CT_ROLL ? roll : x;
            second=y;
        }
        break;
    default: return IQ_BAD_REQUEST;
    }
    if (selector==CT_PAN_TILT) {
        ct_store(data,4,first);
        ct_store(data+4,4,second);
    } else ct_store(data,r->bytes,first);
    return IQ_OK;
}
#endif

/* 仅接受本固件提供的 MJPEG 模式，参数不符时不改变采集状态。 */
static esp_err_t begin_stream(uvc_format_t format, int width, int height, int rate, bool new_session)
{
    if (j15_busy()) return ESP_ERR_INVALID_STATE;
    if (format != UVC_FORMAT_JPEG || width != CAMERA_FRAME_WIDTH || height != CAMERA_FRAME_HEIGHT ||
        rate != CAMERA_TARGET_FPS) return ESP_ERR_NOT_SUPPORTED;
#ifdef SC2336_NATIVE_UVC
    if (new_session) {
        if (!profile_begin_edit()) return ESP_ERR_INVALID_STATE;
        int32_t mode=IQ_DEFAULT_AE_MODE;
        int rc=camera_iq_access(IQ_AE,true,&mode);
        profile_end_edit(false); /* 开流策略本身不触发写 Flash。 */
        if (rc!=IQ_OK) return ESP_FAIL;
    }
#endif
    /* rate 来自描述符表。协商周期看 dwFrameInterval，实际帧率看 PC 计数。 */
    ESP_LOGI(TAG, "UVC_STREAM_START MJPEG %dx%d descriptor_fps=%d", width, height, rate);
    camera_service_set_streaming(true);
    return ESP_OK;
}

/* 已协商会话恢复传输时保留本次手动设置。 */
static esp_err_t start_stream(uvc_format_t format, int width, int height, int rate, void *context)
{
    (void)context;
    return begin_stream(format, width, height, rate, false);
}

/* 以主机提交视频格式为新会话边界，流中手动调节一直有效。 */
static esp_err_t commit_stream(uvc_format_t format, int width, int height, int rate, void *context)
{
    (void)context;
    return begin_stream(format, width, height, rate, true);
}

/* 停止本次 JPEG 发布并唤醒等待者。CSI 队列和已分配缓冲保留给下次开流。 */
static void stop_stream(void *context)
{
    (void)context;
    camera_service_set_streaming(false);
    ESP_LOGI(TAG, "UVC_STREAM_STOP");
}

/* 组件向采集服务取一张新图。取不到时返回 NULL，让后续请求再试，不重发旧图。 */
static uvc_fb_t *request_frame(void *context)
{
    (void)context;
    camera_frame_info_t info = {0};
    if (j15_busy()) return NULL;
    frame.len = camera_service_copy_latest(frame.buf, CAMERA_JPEG_CAPACITY, &info);
    if (!frame.len) return NULL;
    /* 保留 CSI 出队的时间，把单调微秒拆为整秒和秒内微秒。 */
    const int64_t stamp = info.captured_us;
    frame.timestamp.tv_sec = stamp / 1000000;
    frame.timestamp.tv_usec = stamp % 1000000;
    return &frame;
}

/* 组件复制或放弃本帧后归还借用。frame.buf 常驻复用，此回调也不能证明电脑已收到帧。 */
static void return_frame(uvc_fb_t *returned, void *context)
{
    (void)returned;
    (void)context;
}

/* 独立低频采样自动项，USB 任务只取通知，避免在视频复制时做传感器读回。 */
static void auto_feedback(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (!j15_busy()) camera_iq_feedback();
    }
}

/* 分配两块独立缓冲并注册回调。初始化失败向上返回，已分配资源留到复位。 */
esp_err_t camera_uvc_start(void)
{
    frame.buf = heap_caps_malloc(CAMERA_JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    frame.width = CAMERA_FRAME_WIDTH;
    frame.height = CAMERA_FRAME_HEIGHT;
    frame.format = UVC_FORMAT_JPEG;
    /* transport 交给 UVC 组件管理。USB 正在发送时，取帧回调已可复用上面的 frame.buf。 */
    uint8_t *const transport = heap_caps_malloc(CAMERA_JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(frame.buf && transport, ESP_ERR_NO_MEM, TAG, "allocate UVC buffers");
    uvc_device_config_t config = {
        .uvc_buffer = transport,
        .uvc_buffer_size = CAMERA_JPEG_CAPACITY,
        .start_cb = start_stream,
        .commit_cb = commit_stream,
        .stop_cb = stop_stream,
        .fb_get_cb = request_frame,
        .fb_return_cb = return_frame,
    };
    ESP_RETURN_ON_ERROR(uvc_device_config(0, &config), TAG, "register UVC stream");
    /* 先预留反馈任务的内部 RAM。未能建立反馈时不枚举带自动更新能力的接口。 */
    static StaticTask_t status_task;
    static StackType_t status_stack[4096 / sizeof(StackType_t)] __attribute__((aligned(16)));
    TaskHandle_t feedback=xTaskCreateStatic(auto_feedback,"uvc_status",sizeof(status_stack),
                                           NULL,3,status_stack,&status_task);
    ESP_RETURN_ON_FALSE(feedback,ESP_ERR_NO_MEM,TAG,"create UVC feedback task");
    esp_err_t err=uvc_device_init();
    if (err!=ESP_OK) {
        vTaskDelete(feedback);
        ESP_RETURN_ON_ERROR(err,TAG,"start UVC device");
    }
    ESP_LOGI(TAG, "UVC_READY MJPEG %ux%u @%d", CAMERA_FRAME_WIDTH, CAMERA_FRAME_HEIGHT, CONFIG_UVC_CAM1_FRAMERATE);
    return ESP_OK;
}
