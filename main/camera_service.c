/**
 * @file  camera_service.c
 * @brief 从 CSI 驱动借一帧经 ISP 处理的 RGB565 彩色图，按需压成 JPEG，归还原图后再发布给 USB。
 *
 * 从 camera_service_start() 看试拍，再跟 capture_task() 进入 capture_frame()。
 * raw_buffer 由驱动和采集任务轮流使用。encoder_buffer 只供本次编码，下一帧会覆盖。
 * latest_jpeg 只留最新一张合格图片，USB 取副本。若第 10 帧还没取就发布了第 11 帧，
 * 下次直接取第 11 帧，避免积压。电脑是否收到、显示和存盘要在电脑端分别确认。
 *
 * SW2 和 F3 共用 UVC 视频帧，静态图标记由 USB 发送端添加。
 * J15 另有两种诊断取图方式。0x64 复制现有预览图，SHOT 等请求后出队的新图。
 */
#include "camera_service.h"
#include "camera_keys.h"
#include "camera_af.h"
#include "camera_detail.h"
#include "j15_update.h"
#include "camera_frame_policy.h"
#include "camera_sensor_mode.h"
#include "camera_ptz.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "driver/jpeg_encode.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linux/videodev2.h"

#define CAMERA_RAW_BUFFERS 3u /* 轮流使用 3 块内存，处理一张时驱动还能填别的块。按每像素 2 字节共约 11.87 MiB。 */
#define JPEG_HEADER_RESERVE_BYTES 4096u /* 给图片头和内存对齐多分配 4 KiB，不计入可发送的图片长度。 */

/* 启动重试按取帧次数算，编码重试针对同一帧。两种上限分开维护。 */
enum {
    SENSOR_WARMUP_FRAMES = 15,
    FIRST_JPEG_FRAME_LIMIT = 30,
    JPEG_ATTEMPTS_PER_FRAME = 6,
    JPEG_START_QUALITY = 72,
    JPEG_MIN_QUALITY = 8,
    JPEG_TIMEOUT_MS = 250,
};

enum {
    CAPTURE_REPORT_INTERVAL_US = 5000000, /* 约每 5 秒输出一次统计 */
    CAPTURE_ERROR_LOG_PERIOD = 25,         /* 连续失败时每 25 次记录一次 */
    CAPTURE_RETRY_DELAY_MS = 10,
    CAPTURE_STACK_BYTES = 6144,
    CAPTURE_TASK_PRIORITY = 6,
};

static const char *TAG = "camera_service"; /* 日志标签，串口里按它过滤本模块消息 */
static int camera_fd = -1; /* 用来操作摄像头接收接口（CSI）的设备编号，打开 /dev/video0 前为 -1 */
static const uint8_t *raw_buffer[CAMERA_RAW_BUFFERS]; /* 3 块 CSI 帧的映射地址。映射常驻，仅从出队到归还期间可读。 */
static jpeg_encoder_handle_t encoder; /* 创建硬件 JPEG 编码器后，用这个句柄指定由哪个编码器压缩图片 */
static uint8_t *encoder_buffer; /* 编码器的工作区（编出的 JPEG 先落这里），下次编码可以覆盖。 */
static size_t encoder_capacity; /* 工作区实际分配字节数，含对齐和头部余量。 */
static uint8_t *latest_jpeg; /* PSRAM 中的最新帧。图片内容、长度和帧信息都由 jpeg_lock 保护。 */
static size_t latest_size; /* 发布区的有效字节数。开流时清零，停流后可能非零，取图还要检查 streaming。 */
static camera_frame_info_t latest_info; /* 发布区对应帧的序号和采集时刻 */
static SemaphoreHandle_t jpeg_lock; /* 互斥锁，确保写新图和复制图片不会同时操作同一块内存，也保护 USB 的统计值 */
static SemaphoreHandle_t frame_ready; /* 用来叫醒等图的任务。多次通知可以合成一次，醒来还得检查有没有新图。 */
static atomic_bool streaming; /* 电脑是否已开启 USB 视频预览（UVC）。上电试拍不受这个开关限制。 */
static atomic_bool service_ready; /* 首张图通过检查且后台任务已创建后才置为 true */
static atomic_uint stream_epoch; /* 会话号：每次开/停流加一。即使开关状态又变回 true，会话号也能识别跨会话的取帧。 */
/* 每隔约 5 秒打印 CAMERA_STATS。采集任务负责写拍摄和编码统计。
 * USB 任务复制图片时会更新 copies、skipped、last_copy 和 copy_seen，这几项由 jpeg_lock 保护。 */
static struct {
    /* raw 是从驱动取出的张数，包含预热时丢弃的图。failures 统计后台取图流程返回的错误，
     * jpeg_failures 统计编码最终报错。encoded 是通过检查的张数，oversize 是最后仍超限的张数，
     * published 才是实际放入 latest_jpeg 的张数。 */
    uint32_t raw, failures, jpeg_failures, encoded, oversize, published;
    uint32_t copies, skipped, last_copy; /* UVC 已复制的张数、跨过的软件序号数和最近一次序号。 */
    /* 依次记录最长编码时间（含重试，微秒）、最大图片字节数、最长取景时间（微秒）、实际变换的帧数和取景失败次数。 */
    uint32_t max_encode_us, max_jpeg_bytes, max_ptz_us, ptz_frames, ptz_failures;
    bool copy_seen; /* 这次预览是否已经取过图。第一张不用和上次预览的序号比较。 */
} counters;
static unsigned preview_quality = JPEG_START_QUALITY; /* 开机首试质量为 72。图太大时立即降档，同一预览中有持续余量才试升。 */
/* 只由采集端维护。quality_stable 记录连续符合升档条件的帧数，quality_epoch 记录这段统计所属的会话号。 */
static unsigned quality_stable, quality_epoch;
/* 输入的 RGB565 每像素占两个字节。编码时采用 YUV420，相邻 2×2 像素共享一组色度信息以减少数据量。 */
static jpeg_encode_cfg_t jpeg_config = {
    .width = CAMERA_FRAME_WIDTH, .height = CAMERA_FRAME_HEIGHT,
    .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
    .sub_sample = JPEG_DOWN_SAMPLING_YUV420, .image_quality = JPEG_START_QUALITY,
};

/**
 * @brief 把检查合格的 JPEG 放到共享内存里，复制完成后再通知等图的任务。
 *
 * 假如在压缩图片的几毫秒内，电脑先关闭预览又重新打开，只查 streaming 仍会看到 true。
 * 所以还要比较这次预览的编号，避免上一轮拍的图混进新画面。
 *
 * @param jpeg 编码器工作区的地址。只复制有效数据，复制后采集任务可以继续使用这个工作区。
 * @param size 图片实际占用的字节数
 * @param info 与这张图配套的序号和取出时刻
 * @param capture_epoch 等待驱动交图前记下的预览编号
 * @param startup 上电试拍时为 true，允许在电脑尚未打开预览时保存首张图
 * @return 无返回值。正常预览中若编号变了或已经停流，就放弃这张图，不发通知。
 */
__attribute__((noinline)) static void publish_frame(const uint8_t *jpeg, size_t size, const camera_frame_info_t *info,
                          uint32_t capture_epoch, bool startup)
{
    bool published = false; /* 只在确实换了新图时才通知 USB。 */
    xSemaphoreTake(jpeg_lock, portMAX_DELAY);
    /* 在锁内一次更新图像、长度和序号。否则 USB 可能拿到新图配上旧长度，导致画面被截断。 */
    if (startup || (atomic_load(&streaming) && capture_epoch == atomic_load(&stream_epoch))) {
        memcpy(latest_jpeg, jpeg, size);
        latest_size = size;
        latest_info = *info;
        ++counters.published;
        published = true;
    }
    xSemaphoreGive(jpeg_lock);
    if (published) xSemaphoreGive(frame_ready);
}

/**
 * @brief 在同一帧上尝试压出符合 USB 预算的 JPEG，耗时统计包括全部重试。
 *
 * source 借自驱动或取景模块，在本函数返回前必须保持有效。输出写到 encoder_buffer。
 * 即使返回 ESP_OK，最低档也有可能超限。调用方先归还彩色图，再检查长度和 JPEG 标记。
 */
static esp_err_t encode_frame_jpeg(const uint8_t *source, uint32_t source_bytes, uint32_t *encoded_bytes)
{
    esp_err_t error = ESP_FAIL;
    uint32_t size = 0;
    const int64_t encode_start = esp_timer_get_time();
    /* 同一张图最多压缩 6 次（第一次加最多 5 次重试）。
     * 从默认的 72 档开始，依次能降到 56、40、24、16、8。起始档已经较低时，可能更早结束。 */
    for (unsigned attempt = 0; attempt < JPEG_ATTEMPTS_PER_FRAME; ++attempt) {
        jpeg_config.image_quality = preview_quality;
        size = 0;
        /* source 可能直接指向驱动的原图，所以重试结束前都不能归还。
         * 1 MiB 是允许编码器写入的容量，能否发给电脑还要另查 220 KiB 上限。 */
        error = jpeg_encoder_process(encoder, &jpeg_config, source, source_bytes,
                                     encoder_buffer, CAMERA_JPEG_CAPACITY, &size);
        /* 只有这种编码器状态错误允许降档重试。其他错误交给后面处理。 */
        if (error == ESP_ERR_INVALID_STATE && preview_quality > JPEG_MIN_QUALITY) {
            quality_stable = 0;
            preview_quality = camera_jpeg_lower_quality(preview_quality);
            continue;
        }
        /* 成功且没超过 220 KiB 就可以结束。超过上限且还有更低档时，才继续压缩这张图。 */
        if (error != ESP_OK || size <= CAMERA_USB_JPEG_BUDGET || preview_quality <= JPEG_MIN_QUALITY) break;
        /* 同一幅图降档后重新编码，不能把较高档积累的帧数带到这一档。 */
        quality_stable = 0;
        preview_quality = camera_jpeg_lower_quality(preview_quality);
    }
    const uint32_t elapsed = (uint32_t)(esp_timer_get_time() - encode_start);
    if (elapsed > counters.max_encode_us) counters.max_encode_us = elapsed;
    if (size > counters.max_jpeg_bytes) counters.max_jpeg_bytes = size;
    if (error != ESP_OK) ++counters.jpeg_failures;
    *encoded_bytes = size;
    return error;
}

/**
 * @brief 从驱动取一张彩色图，按需压缩。只要取图成功，离开前就要把那块内存还给驱动。
 *
 * 第一次阅读可先看下面的 VIDIOC_DQBUF（取图）和 VIDIOC_QBUF（归还内存）。
 * 出队成功后即使这张图无效，也要走到 return_frame 尝试归还一次。
 * 归还成功后驱动可以立刻覆盖原图，下面的发布和诊断只使用独立的 JPEG 工作区。
 *
 * @param encode 上电试拍、电脑预览或等待 SHOT 诊断取图时传 true。预热和空闲时传 false，
 *               跳过数字取景与 JPEG 编码，仍检查原图并按需采样。
 * @return ESP_OK 表示本次处理完成，可能没有发布新图，例如电脑刚关闭了预览。
 *         取图或归还失败返回 ESP_FAIL，图像长度、取景、编码或格式检查失败返回对应错误。
 */
static esp_err_t capture_frame(bool encode)
{
    /* 出队可能阻塞，提前记住会话号，防止等待或编码期间电脑停流后又重新打开。 */
    const uint32_t capture_epoch = atomic_load(&stream_epoch);
    const bool startup = !atomic_load(&service_ready);
    /* 试拍图、空闲期和上一轮预览不能累计到新会话的 90 帧里。清零计数仍沿用当前压缩档位。 */
    if (!encode || startup || quality_epoch != capture_epoch) {
        quality_stable = 0;
    }
    quality_epoch = capture_epoch;
    /* V4L2 是这里使用的视频设备接口。选择内存映射（MMAP）后，驱动只需告诉我们图在哪一块，无需再复制整张图。 */
    struct v4l2_buffer buffer = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    /* 让驱动交出一块写好图像的缓冲区。失败时没有拿到内存，可以直接返回。 */
    if (ioctl(camera_fd, VIDIOC_DQBUF, &buffer) != 0) {
        quality_stable = 0;
        return ESP_FAIL;
    }
    ++counters.raw;
    const camera_frame_info_t info = {.sequence = counters.raw, .captured_us = esp_timer_get_time()};
    /* 驱动没有给出硬件帧号和曝光时刻。上面用软件取图次数编号，并记下取到图时的板上时间。 */
    esp_err_t error = ESP_OK;
    uint32_t size = 0; /* 编码器本次实际写出的字节数，失败时不能沿用上一张图的长度。 */
    /* RGB565 每像素两字节。索引、错误标记或有效长度异常时跳过编码，仍走归还路径。 */
    if (buffer.index >= CAMERA_RAW_BUFFERS || (buffer.flags & V4L2_BUF_FLAG_ERROR) ||
        buffer.bytesused != CAMERA_FRAME_WIDTH * CAMERA_FRAME_HEIGHT * 2) {
        error = ESP_ERR_INVALID_SIZE;
    } else {
        /* 可调镜头的搜索要比较同一位置的细节，所以先让 camera_af.c 看到取景变换前的图。
         * 只有搜索任务正在等样本时才会计算分数，当前固定镜头无需驱动镜片。 */
        camera_af_sample(raw_buffer[buffer.index], buffer.bytesused, info.captured_us);
        if (!encode) {
            /* 没有要输出的预览图，清除旧的纹理读数。跳到统一归还位置，不能直接返回。 */
            camera_preview_detail_sample(NULL, 0, info.captured_us);
            goto return_frame;
        }
        /* 先确定压缩哪张图。取景只做一次，多次尝试压缩都使用同一份像素数据。 */
        const uint8_t *source = NULL;
        const int64_t ptz_start = esp_timer_get_time();
        /* 默认取景直接用原图。需要缩放、平移或旋转时，camera_ptz.c 把结果放进另一块内存。 */
        error = camera_ptz_process(raw_buffer[buffer.index], buffer.bytesused, &source);
        if (error != ESP_OK) {
            ++counters.ptz_failures;
            goto return_frame; /* 本帧无法继续编码，但刚借到的内存仍要归还。 */
        }
        /* 地址变了说明确实做过图像变换，默认直接使用原图的帧不计入取景耗时。 */
        if (source != raw_buffer[buffer.index]) {
            const uint32_t ptz_us = (uint32_t)(esp_timer_get_time() - ptz_start);
            if (ptz_us > counters.max_ptz_us) counters.max_ptz_us = ptz_us;
            ++counters.ptz_frames;
        }
        /* 电脑查看的纹理读数以缩放、旋转后的画面中心为准，最多每秒采样 10 次。
         * 这里只读 RGB565，不在图片上写分数，也不会改变镜头位置。 */
        if (atomic_load(&streaming)) {
            camera_preview_detail_sample(source, buffer.bytesused, info.captured_us);
        }
        error = encode_frame_jpeg(source, buffer.bytesused, &size);
    }
return_frame:
    /* 每次成功出队都在这里还给驱动，避免耗尽三块采集缓冲。
     * 如果归还失败，本次即使已压出 JPEG 也不能发布。调用方会收到 ESP_FAIL。 */
    if (ioctl(camera_fd, VIDIOC_QBUF, &buffer) != 0) {
        quality_stable = 0;
        return ESP_FAIL;
    }
    if (error != ESP_OK) quality_stable = 0;
    if (error != ESP_OK || !encode) return error;
    /* 即使编码器报告成功，最低档仍可能超出发送上限。这里只查长度和首尾标记，电脑能否解码还要另查。 */
    if (!camera_jpeg_publishable(encoder_buffer, size, CAMERA_JPEG_CAPACITY, 0, CAMERA_USB_JPEG_BUDGET)) {
        quality_stable = 0;
        if (size > CAMERA_USB_JPEG_BUDGET) ++counters.oversize;
        ESP_LOGW(TAG, "JPEG_REJECT bytes=%" PRIu32 " budget=%u quality=%u", size, CAMERA_USB_JPEG_BUDGET, preview_quality);
        return ESP_ERR_INVALID_RESPONSE;
    }
    /* 已编码且通过检查的帧仍可能因会话切换而放弃，所以 encoded 和 published 分开统计。 */
    ++counters.encoded;
    /* SHOT 有符合条件的待处理请求才复制一份诊断图。SW2 和 F3 不占用这个槽。
     * 两个函数只在调用期间读 encoder_buffer，返回后下一帧就能复用它。 */
    camera_keys_offer(encoder_buffer, size, info.sequence, info.captured_us);
    publish_frame(encoder_buffer, size, &info, capture_epoch, startup);
    /* 本帧已处理完，只为下一帧选择首试质量。连续 90 帧各不超过 143 KiB 时试升一档。
     * 如遇场景变化，新档编码超出 220 KiB，就在 encode_frame_jpeg() 中降档重编。 */
    if (!startup && atomic_load(&streaming) && capture_epoch == atomic_load(&stream_epoch)) {
        preview_quality = camera_jpeg_recover(preview_quality, size, CAMERA_USB_JPEG_BUDGET, &quality_stable);
    } else {
        quality_stable = 0;
    }
    return ESP_OK;
}

/* 采集任务独占。保存上一次统计时刻及累计值，用于计算下个周期的新增量。 */
typedef struct {
    int64_t time_us;
    uint32_t raw;
    uint32_t encoded;
    uint32_t published;
} capture_report_t;

/* 输出原有 CAMERA_STATS 字段，日志完成后再推进统计起点。 */
static void report_capture_stats(capture_report_t *previous, int64_t now)
{
    /* 比较本次新增的取帧数、合格 JPEG 数、实际发布数，就知道处理停在哪一步。
     * 例如停流时单独诊断可能有 encode_delta，但 publish_delta 仍为零。
     * copies 只统计板端复制，电脑是否收到要看主机记录。 */
    uint32_t copies, skipped;
    /* copies/skipped 由 USB 侧写，读取时也要拿锁 */
    xSemaphoreTake(jpeg_lock, portMAX_DELAY);
    copies = counters.copies;
    skipped = counters.skipped;
    xSemaphoreGive(jpeg_lock);
    ESP_LOGI(TAG, "CAMERA_STATS dt_us=%" PRId64 " raw=%" PRIu32 " raw_delta=%" PRIu32
             " encoded=%" PRIu32 " encode_delta=%" PRIu32 " published=%" PRIu32 " publish_delta=%" PRIu32
             " source_sequence_available=0 errors=%" PRIu32 " jpeg_errors=%" PRIu32 " oversize=%" PRIu32
             " copies=%" PRIu32 " skipped=%" PRIu32 " max_encode_us=%" PRIu32
             " max_jpeg=%" PRIu32 " quality=%u heap=%zu psram=%zu"
             " ptz_frames=%" PRIu32 " ptz_errors=%" PRIu32 " max_ptz_us=%" PRIu32,
             now - previous->time_us, counters.raw, counters.raw - previous->raw,
             counters.encoded, counters.encoded - previous->encoded,
             counters.published, counters.published - previous->published,
             counters.failures, counters.jpeg_failures, counters.oversize, copies, skipped,
             counters.max_encode_us, counters.max_jpeg_bytes, preview_quality,
             heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             counters.ptz_frames, counters.ptz_failures, counters.max_ptz_us);
    previous->raw = counters.raw;
    previous->encoded = counters.encoded;
    previous->published = counters.published;
    previous->time_us = now;
}

/**
 * @brief 上电试拍通过后，系统反复执行这里的取图循环。
 *
 * 电脑关掉预览时，仍然从驱动取图并归还。只有显式 SHOT 诊断请求可以在停流时单独触发编码。
 * 如果某一帧处理失败，记录错误并等待 10 毫秒再试。正常运行没有固定的结束次数。
 *
 * @param argument 系统创建任务时传入的参数，这里没有用到
 */
static void capture_task(void *argument)
{
    (void)argument;
    unsigned consecutive_failures = 0; /* 连续失败的第 1、26、51…次才打印警告。成功一次就从头计数。 */
    capture_report_t report = {
        .time_us = esp_timer_get_time(),
        .raw = counters.raw,
        .encoded = counters.encoded,
        .published = counters.published,
    };
    while (true) {
        /* 在两张图之间检查升级请求。若进入升级，j15_device.c 会尝试停掉采集并等待设备重启。 */
        j15_capture_checkpoint(camera_fd);
        /* 即使两种需求同时存在，也只取一帧。正常拍照依靠 UVC 预览，不额外唤起编码。 */
        const esp_err_t error = capture_frame(atomic_load(&streaming) || camera_keys_waiting());
        if (error == ESP_OK) consecutive_failures = 0;
        else {
            ++counters.failures;
            if (consecutive_failures++ % CAPTURE_ERROR_LOG_PERIOD == 0) {
                ESP_LOGW(TAG, "CAPTURE_FAIL %s errno=%d", esp_err_to_name(error), errno);
            }
            vTaskDelay(pdMS_TO_TICKS(CAPTURE_RETRY_DELAY_MS)); /* 短暂让出 CPU，避免错误时死循环刷 ioctl */
        }
        const int64_t now = esp_timer_get_time();
        if (now - report.time_us >= CAPTURE_REPORT_INTERVAL_US) {
            report_capture_stats(&report, now);
        }
    }
}

/**
 * @brief 上电时准备好取图所需的设备和内存，在板上试拍成功后再交给后台任务。
 *
 * 先分清两个开关。这里的 STREAMON 让摄像头开始往内存里写图。
 * 电脑打开预览时才会调用 camera_service_set_streaming(true)，让后台继续压缩新图。
 *
 * 下面的 ESP_RETURN_ON_FALSE 和 ESP_RETURN_ON_ERROR 遇到失败会记日志并立即返回。
 * 已申请的资源不会在这里逐个释放。排查时先看失败位置，复位后重新启动。
 *
 * @return ESP_OK 表示首张 JPEG 通过检查，采集任务已经创建。
 *         只有数字取景初始化失败时仍可看原图。其余启动检查失败时返回对应错误码。
 */
esp_err_t camera_service_start(void)
{
    /* 第 1 步，打开 camera_board.c 注册的视频设备。成功后用 camera_fd 让驱动执行后面的操作。 */
    camera_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    ESP_RETURN_ON_FALSE(camera_fd >= 0, ESP_ERR_NOT_FOUND, TAG, "open CSI");
    /* 传感器体检：模式必须是官方 SC2336 RAW10 1080p30 双通道，PID 必须 0xCB3A。 */
    ESP_RETURN_ON_ERROR(camera_sensor_configure_30fps(camera_fd), TAG, "verify official SC2336 30fps");
    /* 每次等驱动交图最多等 1 秒。后面 USB 模块等 JPEG 有自己的时间限制。 */
    const struct timeval timeout = {.tv_sec = 1};
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_S_DQBUF_TIMEOUT, &timeout) == 0, ESP_FAIL, TAG, "set DQBUF timeout");
    /* 第 2 步，指定图像大小和每个像素的存法。红、绿、蓝分别占 5、6、5 位，合计 16 位。 */
    struct v4l2_format mode = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .fmt.pix = {.width = CAMERA_FRAME_WIDTH, .height = CAMERA_FRAME_HEIGHT, .pixelformat = V4L2_PIX_FMT_RGB565},
    };
    /* S_FMT 提出要求，G_FMT 再读回来核对。实际格式不符时继续编码，可能出现颜色或尺寸错误。 */
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_S_FMT, &mode) == 0 && ioctl(camera_fd, VIDIOC_G_FMT, &mode) == 0,
                        ESP_FAIL, TAG, "configure RGB565 errno=%d", errno);
    ESP_RETURN_ON_FALSE(mode.fmt.pix.width == CAMERA_FRAME_WIDTH && mode.fmt.pix.height == CAMERA_FRAME_HEIGHT &&
                        mode.fmt.pix.pixelformat == V4L2_PIX_FMT_RGB565,
                        ESP_ERR_NOT_SUPPORTED, TAG, "capture mode readback mismatch");
    /* 第 3 步，为连续拍摄准备三块内存。驱动返回的 count 是实际给出的块数，少于三块就停止启动。 */
    struct v4l2_requestbuffers request = {
        .count = CAMERA_RAW_BUFFERS, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
    };
    /* REQBUFS：向驱动申请 3 块采集缓冲（内存映射方式）。 */
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_REQBUFS, &request) == 0 && request.count >= CAMERA_RAW_BUFFERS,
                        ESP_ERR_NO_MEM, TAG, "allocate CSI buffers errno=%d", errno);
    /* 每块都先检查能否装下 1920 × 1080 × 2 字节，再用 mmap 取得程序能访问的地址。
     * QBUF 把这块内存交给驱动。虽然地址记在 raw_buffer 里，也要等它拍好并交回来才能读。 */
    for (unsigned i = 0; i < CAMERA_RAW_BUFFERS; ++i) {
        struct v4l2_buffer buffer = {.type = request.type, .memory = request.memory, .index = i};
        ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_QUERYBUF, &buffer) == 0 &&
                            buffer.length >= CAMERA_FRAME_WIDTH * CAMERA_FRAME_HEIGHT * 2,
                            ESP_ERR_INVALID_SIZE, TAG, "query CSI buffer %u", i);
        void *const address = mmap(NULL, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, camera_fd, buffer.m.offset);
        ESP_RETURN_ON_FALSE(address && address != MAP_FAILED, ESP_FAIL, TAG, "map CSI buffer %u", i);
        raw_buffer[i] = address;
        ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_QBUF, &buffer) == 0, ESP_FAIL, TAG, "queue CSI buffer %u", i);
    }
    /* 第 4 步，创建硬件 JPEG 编码器。单次操作的超时配置为 250 毫秒。 */
    const jpeg_encode_engine_cfg_t engine_config = {.timeout_ms = JPEG_TIMEOUT_MS};
    ESP_RETURN_ON_ERROR(jpeg_new_encoder_engine(&engine_config, &encoder), TAG, "JPEG encoder");
    const jpeg_encode_memory_alloc_cfg_t allocation = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    /* 编码工作区额外分配头部余量，发布区只保存有效 JPEG。两块内存分开才能边编码边取上一帧。 */
    encoder_buffer = jpeg_alloc_encoder_mem(CAMERA_JPEG_CAPACITY + JPEG_HEADER_RESERVE_BYTES, &allocation, &encoder_capacity);
    /* PSRAM 里的发布区随采集服务常驻。开关预览只改变有效长度和会话状态，
     * 不反复申请或释放这块内存，也不因 SW2 或 F3 再留一张照片。 */
    latest_jpeg = heap_caps_malloc(CAMERA_JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    jpeg_lock = xSemaphoreCreateMutex();
    frame_ready = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(encoder_buffer && encoder_capacity >= CAMERA_JPEG_CAPACITY + JPEG_HEADER_RESERVE_BYTES &&
                        latest_jpeg && jpeg_lock && frame_ready, ESP_ERR_NO_MEM, TAG, "allocate JPEG buffers and lock");
    int stream_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    /* 第 5 步，让摄像头开始拍摄。此时 USB 还没有向电脑提供画面。 */
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_STREAMON, &stream_type) == 0, ESP_FAIL, TAG, "start CSI errno=%d", errno);
    /* 先取 15 张给自动曝光留出调整时间。每张都检查并归还，不压缩，其中任何一次失败就停止启动。 */
    for (unsigned warmup = 0; warmup < SENSOR_WARMUP_FRAMES; ++warmup) {
        ESP_RETURN_ON_ERROR(capture_frame(false), TAG, "CSI warmup");
    }
    /* 最多再取 30 张不同的图，第一张合格就退出。这里数的是取图次数，单张图内部另有最多 6 次压缩机会。 */
    esp_err_t first_error = ESP_FAIL;
    for (unsigned attempt = 0; attempt < FIRST_JPEG_FRAME_LIMIT; ++attempt) {
        first_error = capture_frame(true);
        if (first_error == ESP_OK) break;
        ESP_LOGW(TAG, "FIRST_JPEG_RETRY attempt=%u error=%s", attempt + 1, esp_err_to_name(first_error));
    }
    ESP_RETURN_ON_ERROR(first_error, TAG, "first real JPEG");
    /* 先确保基本视频可用，再为数字取景准备独立输出区，USB 注册时按实际能力声明。 */
    esp_err_t ptz_status = camera_ptz_start();
    if (ptz_status != ESP_OK) ESP_LOGW(TAG, "PTZ unavailable rc=%d, full frame only", (int)ptz_status);
    /* 第 6 步，创建名为 camera_frames 的任务，接下来由它反复调用 capture_frame()。
     * 6144 是任务栈大小（字节），6 是调度优先级。任务创建失败时，即使试拍成功也不能持续供图。 */
    ESP_RETURN_ON_FALSE(xTaskCreate(capture_task, "camera_frames", CAPTURE_STACK_BYTES,
                                    NULL, CAPTURE_TASK_PRIORITY, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "capture task");
    atomic_store(&service_ready, true);
    ESP_LOGI(TAG, "CAMERA_READY SC2336 %ux%u nominal_fps=30 RGB565 first_jpeg=%zu budget=%u raw_buffers=%u",
             CAMERA_FRAME_WIDTH, CAMERA_FRAME_HEIGHT, latest_size, CAMERA_USB_JPEG_BUDGET, CAMERA_RAW_BUFFERS);
    return ESP_OK;
}

/**
 * @brief 收到 USB 视频的开启或停止请求时，换一个预览编号，并叫醒仍在等图的任务。
 *
 * @param active true 开始新一轮预览，清空上一张图的有效长度。false 结束预览，停止向 USB 供图。
 * @return 无返回值。采集服务未就绪时忽略请求。
 */
void camera_service_set_streaming(bool active)
{
    if (!atomic_load(&service_ready)) return;
    xSemaphoreTake(jpeg_lock, portMAX_DELAY);
    counters.copy_seen = false;
    atomic_fetch_add(&stream_epoch, 1); /* 每次调用都换编号。正在等旧图的请求醒来后会发现编号不同。 */
    /* 开始预览时不能拿试拍图或上次的末帧充当首张图。把长度清零就够了，无须逐字节擦掉内存。 */
    if (active) latest_size = 0;
    atomic_store(&streaming, active);
    xSemaphoreGive(jpeg_lock);
    xSemaphoreGive(frame_ready); /* 唤醒等待中的消费者，让它重新检查状态 */
}

/**
 * @brief camera_uvc.c 的 request_frame() 调用这里，把这次预览还没取过的最新 JPEG 复制出去。
 *
 * 没有新图时先解锁，再等通知。通知也可能来自停止预览，所以醒来后仍要检查。
 * 等待锁和等新图合计最多用 45 毫秒，实际复制图片另计。返回后 USB 可以独立使用这份副本。
 *
 * @param buffer USB 模块准备的接收内存，成功时从这里开始写
 * @param capacity 接收区能容纳的字节数
 * @param info 成功时填入这张图的序号和取出时刻
 * @return 大于 0 是复制的字节数。0 表示这次没有取到图，不能重复发送缓冲区里原来的内容。
 */
size_t camera_service_copy_latest(uint8_t *buffer, size_t capacity, camera_frame_info_t *info)
{
    if (!buffer || !capacity || !info || !atomic_load(&service_ready)) return 0;
    /* 先记会话号再查预览开关。若两次读取之间停流又重开，锁内核对编号时便会放弃旧请求，
     * 把新会话的首张图留给下一次取图。 */
    const uint32_t epoch = atomic_load(&stream_epoch);
    if (!atomic_load(&streaming)) return 0;
    /* 用系统计时单位（tick）计算剩余等待时间。即使换算后不足一格，也至少等一格。 */
    const TickType_t started = xTaskGetTickCount();
    const TickType_t wait_ticks = pdMS_TO_TICKS(CAMERA_FRAME_WAIT_MS);
    const TickType_t budget = wait_ticks ? wait_ticks : 1;
    while (true) {
        TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= budget || xSemaphoreTake(jpeg_lock, budget - elapsed) != pdTRUE) return 0;
        /* 等锁期间可能关过预览。即使重新打开了，也要放弃上一轮的请求。 */
        if (!atomic_load(&streaming) || epoch != atomic_load(&stream_epoch)) {
            xSemaphoreGive(jpeg_lock);
            return 0;
        }
        /* 通知可能来自停流或已取过的帧，最终以锁内的长度和序号为准。 */
        const bool fresh = latest_size &&
                           (!counters.copy_seen || latest_info.sequence != counters.last_copy);
        const size_t bytes = latest_size;
        if (fresh && bytes > capacity) {
            xSemaphoreGive(jpeg_lock);
            return 0; /* 容量不足不消费序号，调用者可以更换缓冲。 */
        }
        if (fresh) {
            memcpy(buffer, latest_jpeg, bytes);
            *info = latest_info;
            if (counters.copy_seen) {
                /* 例如上次复制第 10 张，这次是第 13 张，中间跳过 2 张。
                 * 序号达到最大值后会从 0 重新计数。只统计向前不足半圈的间隔，不能把它当作 USB 丢包数。 */
                const uint32_t delta = info->sequence - counters.last_copy;
                if (delta > 1 && delta < 0x80000000u) counters.skipped += delta - 1;
            }
            counters.last_copy = info->sequence;
            counters.copy_seen = true;
            ++counters.copies;
            xSemaphoreGive(jpeg_lock);
            return bytes;
        }
        xSemaphoreGive(jpeg_lock);
        elapsed = xTaskGetTickCount() - started;
        if (elapsed >= budget) return 0;
        /* 先解锁，采集任务才能放进新图。醒来后重新核对剩余时间、预览编号和帧序号。 */
        xSemaphoreTake(frame_ready, budget - elapsed);
    }
}

/* 保留旧版查询协议。需要排查 KEY3 或 J15 分块取图时再进入这个文件。 */
#include "camera_service_diagnostics.inc"
