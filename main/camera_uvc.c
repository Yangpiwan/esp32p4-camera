/**
 * @file  camera_uvc.c
 * @brief 接收电脑的预览请求，把采集服务发布的新图交给 USB 组件。
 *
 * 【新人导读】电脑通过 UVC（USB 摄像头的标准协议）向板子要视频。
 * 本机传 MJPEG，也就是把一张张独立压缩的 JPEG 图片连续发给电脑。
 * 从文件末尾的 camera_uvc_start() 开始看。它把 5 个函数登记给 USB 组件，
 * 等对应事件发生，由组件回来调用这些函数，所以叫“回调”。
 *   1) commit_stream  电脑提交格式，开始新一轮预览，恢复自动曝光。
 *   2) start_stream   已选好格式，只恢复传输，保留此前的手动曝光。
 *   3) request_frame  从 camera_service.c 复制一张新图，取不到就跳过。
 *   4) return_frame   组件用完取帧区，下一次可以覆盖它。
 *   5) stop_stream    停止供应预览图，摄像头仍继续采集。
 * 在 AMCAP 按 F3，电脑直接请求静态图。短按 SW2 时，先由 P4 通知电脑，再由电脑发同一请求。
 * 视频任务沿用上面的取帧流程。TinyUSB 给一整帧加上静态图标记，下一帧继续预览。
 * 追踪快门看 USB 组件的 compat/sc2336_vc_status.inc，追踪静态图请求看 compat/sc2336_still.inc。
 * 调缩放时看 ct_write()。电脑上自动曝光和白平衡的读数更新则看 auto_feedback()。
 */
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

static const char *TAG = "camera_uvc"; /* 按这个标签查 USB 视频模块的日志 */
static uvc_fb_t frame; /* 单路预览共用这一份图像信息。buf 指向取帧区，len 是本次有效字节数。 */

#ifdef SC2336_NATIVE_UVC
/* CT 是 UVC 的相机终端，负责下列控件。数字取景（PTZ）只改图像上选取的区域和方向。
 * 缩放档 100 为原画幅，0～75 为缩小居中，125～200 为裁切放大。
 * 平移/俯仰单位为角秒(1/3600 度)，旋转为有符号角度(度)。
 * 这些设置只在本次通电时使用，不写入掉电保存区（NVS）或 J15 的固定参数表。 */
/* 电脑用 SET 写当前值。GET 依次能查当前值、最小值、最大值、步长、字节数、读写权限和默认值。 */
enum { CT_SET = 1, CT_CUR = 0x81, CT_MIN, CT_MAX, CT_RES, CT_LEN, CT_INFO, CT_DEF };

/**
 * @brief 一个控件占几个字节，允许设置哪些值。电脑查询范围和实际写入用同一张表。
 */
typedef struct {
    uint8_t selector, bytes; /* 控件编号和当前值占用的总字节数。 */
    int min, max, step, initial; /* 最小值/最大值/步长/默认值 */
} ct_range_t;

/* 各行对应设备向电脑声明的控件。平移和俯仰各占 4 字节，共用一组范围和步长。 */
static const ct_range_t ct_ranges[] = {
    {CT_PRIORITY, 1, 0, 1, 1, 0},
    {CT_ZOOM, 2, 0, 200, 25, 100},
    {CT_PAN_TILT, 8, -36000, 36000, 3600, 0},
    {CT_ROLL, 2, -180, 180, 1, 0}
};

/**
 * @brief 按选择器查规格表。
 * @param selector UVC 控件选择器
 * @return 指向只读规格的指针。设备不支持该控件时返回 NULL。
 */
static const ct_range_t *ct_find(uint8_t selector)
{
    for (size_t i = 0; i < sizeof(ct_ranges) / sizeof(ct_ranges[0]); ++i)
        if (ct_ranges[i].selector == selector)
            return &ct_ranges[i];
    return NULL;
}

/**
 * @brief 在读写控件前，先确认板上支持这项功能，并检查电脑准备收发的字节数。
 * 例如平移和俯仰共用 8 字节。只发 4 字节缺少一个方向，整次请求都要拒绝。
 * @param selector 控件编号，见 camera_ct.h。
 * @param request  写当前值或查询数据的命令编号。
 * @param length   电脑声明的字节数。问权限固定 1 字节，问长度固定 2 字节。
 * @return IQ_OK 表示可继续。未知或暂不可用的控件返回 IQ_SELECTOR，命令或长度有误返回 IQ_BAD_REQUEST。
 */
int camera_ct_length(uint8_t selector, uint8_t request, uint16_t length)
{
    const ct_range_t *r = ct_find(selector);
    if (!r)
        return IQ_SELECTOR;
    if (selector != CT_PRIORITY && !camera_ptz_available())
        return IQ_SELECTOR; /* 取景硬件不可用时仍能调低照度，二者使用不同模块 */
    if (request != CT_SET && (request < CT_CUR || request > CT_DEF))
        return IQ_BAD_REQUEST;
    unsigned n = request == CT_INFO ? 1 : request == CT_LEN ? 2 : r->bytes;
    return length == n ? IQ_OK : IQ_BAD_REQUEST;
}

/**
 * @brief 从 USB 小端字节流读出一个最多 4 字节的数值（低位在前）。
 * @param src 数据源
 * @param n   字节数（1～4）
 * @return 拼出的数值（按有符号解释由调用者决定）
 */
static int32_t ct_load(const uint8_t *src, unsigned n)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < n; ++i)
        value |= (uint32_t)src[i] << (8 * i);
    return (int32_t)value;
}

/**
 * @brief 把数值按 USB 小端序写回字节流。
 * @param dst   目标缓冲
 * @param n     字节数
 * @param value 待写数值
 */
static void ct_store(uint8_t *dst, unsigned n, int32_t value)
{
    for (unsigned i = 0; i < n; ++i)
        dst[i] = (uint8_t)((uint32_t)value >> (8 * i));
}

/**
 * @brief 既要检查上下限，也要检查步长。例如缩放档位以 25 为步长，125 合法，120 会被拒绝。
 * @param r     规格表
 * @param value 待校验值
 * @return 数值在范围内且符合步长时返回 true。
 */
static bool ct_valid(const ct_range_t *r, int32_t value)
{
    return value >= r->min && value <= r->max && (value - r->min) % r->step == 0;
}

/**
 * @brief 把电脑送来的设置交给低照度模块或数字取景模块。
 * 平移和俯仰必须一起检查，任意一项不合法都不能修改另一项。
 * 只改缩放时也要看原来的平移位置。如果缩回全图，先把选区放回中央。
 * @param r    从 ct_ranges 查到的规格。
 * @param data 电脑传来的字节，低位在前。平移和俯仰各占 4 字节，平移在前。
 * @return IQ_OK 表示设置已被接受。IQ_RANGE 表示超出范围或步长不对，IQ_BUSY 表示取景请求未能应用。
 *         低照度开关直接返回 camera_low_light() 的处理结果。
 */
static int ct_write(const ct_range_t *r, const uint8_t *data)
{
    const bool pair = r->selector == CT_PAN_TILT; /* 平移+俯仰是 8 字节成对提交 */
    int32_t first = ct_load(data, pair ? 4 : r->bytes);
    int32_t second = pair ? ct_load(data + 4, 4) : 0;
    /* 旋转和缩放各占两字节。只有旋转带正负号，例如 FF FF 表示旋转 −1°。 */
    if (r->selector == CT_ROLL)
        first = (int16_t)first;
    if (!ct_valid(r, first) || (pair && !ct_valid(r, second)))
        return IQ_RANGE;
    if (r->selector == CT_PRIORITY) {
        /* 低照度由图像处理模块负责。只有设置成功，才通知电脑更新开关状态。 */
        int rc = camera_low_light(true, &first);
        if (rc == IQ_OK)
            camera_uvc_ct_notify(CT_PRIORITY, first, 0);
        return rc;
    }
    /* 先读整组取景值。例如这次只转角度，就把上次的缩放和位置一起交回去。 */
    int z, x, y, roll;
    camera_ptz_get(&z, &x, &y, &roll);
    int next_z = z, next_x = x, next_y = y;
    if (r->selector == CT_ZOOM) {
        next_z = first;
        if (next_z <= 100)
            next_x = next_y = 0; /* 缩小/原幅档不支持平移，回中 */
    } else if (pair) {
        next_x = first;
        next_y = second;
    } else
        roll = first;
    if (camera_ptz_set(next_z, next_x, next_y, roll) != ESP_OK)
        return IQ_BUSY;
    /* 按刚接受的设置刷新电脑控件。比如看全图时请求平移，底层会自动放大到 125 档。 */
    camera_ptz_get(&next_z, &next_x, &next_y, &roll);
    if (next_z != z)
        camera_uvc_ct_notify(CT_ZOOM, next_z, 0);
    if (next_x != x || next_y != y)
        camera_uvc_ct_notify(CT_PAN_TILT, next_x, next_y);
    return IQ_OK;
}

/**
 * @brief camera_iq.c 在核对请求长度后，把相机终端的这几项读写转到这里。
 * 写入先取得编辑权，用完必须交还。只读时，范围、步长和默认值直接查表。
 * 查询当前位置返回最近接受的请求，采集任务可能还没处理到下一帧。
 * @param selector 控件编号。
 * @param request  电脑发来的读写命令。
 * @param data     写入时从中取值，读取时把答复填在这里。缓冲区归 USB 组件管理。
 * @return IQ_OK 表示本次读写完成。控件未知、数据有误或无法取得编辑权时返回相应错误码。
 */
int camera_ct_request(uint8_t selector, uint8_t request, uint8_t *data)
{
    const ct_range_t *r = ct_find(selector);
    if (!r)
        return IQ_SELECTOR;
    if (!data)
        return IQ_BAD_REQUEST;
    if (request == CT_SET) {
        /* 如果编辑锁还没准备好、等待超时，或升级已冻结参数，直接返回忙。 */
        if (!profile_begin_edit())
            return IQ_BUSY;
        int rc = ct_write(r, data);
        profile_end_edit(false); /* false 表示只交还编辑权，不安排写入存储器。成功和失败都要走这一步。 */
        return rc;
    }
    if (request == CT_LEN) {
        ct_store(data, 2, r->bytes);
        return IQ_OK;
    }
    if (request == CT_INFO) {
        /* 3 表示可读可写。其余控件返回 11，多出的第 3 位告诉电脑，设备还可主动通知变化。 */
        data[0] = selector == CT_ROLL ? 3 : 11;
        return IQ_OK;
    }
    int32_t first, second = 0;
    switch (request) {
    case CT_MIN:
        first = second = r->min;
        break;
    case CT_MAX:
        first = second = r->max;
        break;
    case CT_RES:
        first = second = r->step;
        break;
    case CT_DEF:
        first = second = r->initial;
        break;
    case CT_CUR:
        if (selector == CT_PRIORITY) {
            int rc = camera_low_light(false, &first);
            if (rc != IQ_OK)
                return rc;
        } else {
            int z, x, y, roll;
            camera_ptz_get(&z, &x, &y, &roll);
            first = selector == CT_ZOOM ? z : selector == CT_ROLL ? roll : x;
            second = y;
        }
        break;
    default:
        return IQ_BAD_REQUEST;
    }
    if (selector == CT_PAN_TILT) {
        /* 按电脑约定，前 4 字节填平移，后 4 字节填俯仰。 */
        ct_store(data, 4, first);
        ct_store(data + 4, 4, second);
    } else
        ct_store(data, r->bytes, first);
    return IQ_OK;
}
#endif

/**
 * @brief 新开预览或恢复传输时，先检查视频格式，再让采集服务开始提供 JPEG。
 * 电脑重新提交格式时恢复自动曝光，避免沿用上次预览的手动快门。
 * 同一轮预览暂停后直接恢复时，用户调过的曝光设置继续保留。
 * @param format      电脑选定的视频格式，本工程只接收逐帧 JPEG。
 * @param width       图像宽度，必须为 1920 像素。
 * @param height      图像高度，必须为 1080 像素。
 * @param rate        设备声明的帧率，必须为每秒 30 帧。
 * @param new_session 电脑重新提交格式传 true，只恢复已有传输传 false。
 * @return ESP_OK 表示已通知采集服务。升级冻结或拿不到编辑权返回 ESP_ERR_INVALID_STATE，
 *         格式不符返回 ESP_ERR_NOT_SUPPORTED，恢复曝光失败返回 ESP_FAIL。失败时不执行开流。
 */
static esp_err_t begin_stream(uvc_format_t format, int width, int height, int rate, bool new_session)
{
    if (j15_busy())
        return ESP_ERR_INVALID_STATE;
    if (format != UVC_FORMAT_JPEG || width != CAMERA_FRAME_WIDTH || height != CAMERA_FRAME_HEIGHT ||
        rate != CAMERA_TARGET_FPS)
        return ESP_ERR_NOT_SUPPORTED;
#ifdef SC2336_NATIVE_UVC
    if (new_session) {
        if (!profile_begin_edit())
            return ESP_ERR_INVALID_STATE;
        int32_t mode = IQ_DEFAULT_AE_MODE;
        int rc = camera_iq_access(IQ_AE, true, &mode);
        profile_end_edit(false); /* 开流策略本身不触发写 Flash。 */
        if (rc != IQ_OK)
            return ESP_FAIL;
    }
#endif
    /* 日志中的 30 是设备声明的帧率。协商间隔看 dwFrameInterval，实收帧率要在电脑上计数。 */
    ESP_LOGI(TAG, "UVC_STREAM_START MJPEG %dx%d descriptor_fps=%d", width, height, rate);
    camera_service_set_streaming(true);
    return ESP_OK;
}

/**
 * @brief USB 组件请求恢复传输，沿用上次提交的格式。参数和返回值见 begin_stream()。
 */
static esp_err_t start_stream(uvc_format_t format, int width, int height, int rate, void *context)
{
    (void)context;
    return begin_stream(format, width, height, rate, false);
}

/**
 * @brief 电脑正式提交格式（COMMIT），按新一轮预览处理。参数和返回值见 begin_stream()。
 */
static esp_err_t commit_stream(uvc_format_t format, int width, int height, int rate, void *context)
{
    (void)context;
    return begin_stream(format, width, height, rate, true);
}

/**
 * @brief 电脑停预览时，让正在等图的任务醒来检查状态，后续不再提供本轮 JPEG。
 * 摄像头与芯片间的采集通道（CSI）仍在运行，下次预览可直接使用原有缓冲。
 */
static void stop_stream(void *context)
{
    (void)context;
    camera_service_set_streaming(false);
    ESP_LOGI(TAG, "UVC_STREAM_STOP");
}

/**
 * @brief USB 组件每次准备发图时来这里要一帧。
 * @return 成功时借出 frame，组件须在用完后归还。升级冻结、停流或没等到新图时返回 NULL，跳过本次发送。
 */
static uvc_fb_t *request_frame(void *context)
{
    (void)context;
    camera_frame_info_t info = {0};
    if (j15_busy())
        return NULL;
    /* 等锁和等新图共用 45 毫秒。采集服务持锁复制最新 JPEG，源图稍后可被下一帧替换。
     * 只把实际复制的字节数交给 USB。长度为零时跳过，不能误发缓冲里残留的旧图。 */
    frame.len = camera_service_copy_latest(frame.buf, CAMERA_JPEG_CAPACITY, &info);
    if (!frame.len)
        return NULL;
    /* 时间取自采集任务拿到原帧的时刻。每秒有 100 万微秒，商填整秒，余数填秒内微秒。 */
    const int64_t stamp = info.captured_us;
    frame.timestamp.tv_sec = stamp / 1000000;
    frame.timestamp.tv_usec = stamp % 1000000;
    return &frame;
}

/**
 * @brief 组件已复制或放弃这张图，取帧区又能复用。它只分配一次，这里无需释放。
 * 正常发送时，组件先归还取帧区，再向 USB 提交发送请求。电脑实收数量需在电脑端统计。
 */
static void return_frame(uvc_fb_t *returned, void *context)
{
    (void)returned;
    (void)context;
}

/**
 * @brief 在独立的后台任务中检查自动曝光、增益和自动白平衡，避免取图时等待传感器读数。
 * 每轮先等 100 毫秒。升级冻结时跳过本轮，其余时间由 camera_iq_feedback() 检查哪些自动项需要通知。
 */
static void auto_feedback(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (!j15_busy())
            camera_iq_feedback();
    }
}

/**
 * @brief 上电时分配两块图像内存，登记回调，准备好参数反馈任务，最后启动 USB 设备。
 * video_task() 把 frame.buf 里有效的 JPEG 复制到 transport，归还 frame 后才提交传输。
 * 归还仅表示取帧区可复用。USB 还在使用 transport 时，视频任务不会覆盖该发送区。
 * 启动 USB 失败会删除反馈任务。已经分配的图像内存留到复位，不在这里重复尝试初始化。
 * @return ESP_OK 表示板端服务已启动。内存或反馈任务申请失败返回 ESP_ERR_NO_MEM，
 *         USB 配置或启动失败则把组件返回的错误交给 app_main()。
 */
esp_err_t camera_uvc_start(void)
{
    /* 两块缓冲都在片外内存（PSRAM）中，每块容量为 1 MiB。采集端另有限制，
     * 只发布不超过 CAMERA_USB_JPEG_BUDGET（220 KiB）的 JPEG。 */
    frame.buf = heap_caps_malloc(CAMERA_JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    frame.width = CAMERA_FRAME_WIDTH;
    frame.height = CAMERA_FRAME_HEIGHT;
    frame.format = UVC_FORMAT_JPEG;
    /* transport 只给 USB 组件用。组件先从 frame.buf 复制有效字节，再用这块内存发送。 */
    uint8_t *const transport =
        heap_caps_malloc(CAMERA_JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(frame.buf && transport, ESP_ERR_NO_MEM, TAG, "allocate UVC buffers");
    /* 唯一的视频通道编号为 0。这里只登记函数。本机没有额外上下文数据，回调收到的 context 都不用。 */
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
    /* 设备会告诉电脑它能主动报告参数变化，所以先为后台任务准备管理结构和 4096 字节的栈。
     * 这两项用 static 保留下来，函数返回后后台任务还要用。建任务失败就不启动 USB。 */
    static StaticTask_t status_task;
    static StackType_t status_stack[4096 / sizeof(StackType_t)] __attribute__((aligned(16)));
    TaskHandle_t feedback = xTaskCreateStatic(auto_feedback, "uvc_status", sizeof(status_stack), NULL, 3,
                                              status_stack, &status_task);
    ESP_RETURN_ON_FALSE(feedback, ESP_ERR_NO_MEM, TAG, "create UVC feedback task");
    esp_err_t err = uvc_device_init();
    if (err != ESP_OK) {
        vTaskDelete(feedback);
        ESP_RETURN_ON_ERROR(err, TAG, "start UVC device");
    }
    ESP_LOGI(TAG, "UVC_READY MJPEG %ux%u @%d", CAMERA_FRAME_WIDTH, CAMERA_FRAME_HEIGHT,
             CONFIG_UVC_CAM1_FRAMERATE);
    return ESP_OK;
}
