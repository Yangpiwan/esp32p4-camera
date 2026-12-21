/* 驱动把 ISP 输出的 RGB565 帧交给采集任务。任务在归还帧前完成硬件 JPEG 编码。
 * 发布区只保留最新一帧，UVC 取走独立副本。慢消费者允许跳过中间帧。 */
#include "camera_service.h"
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

#define CAMERA_RAW_BUFFERS 3u /* 约 11.87MiB；JPEG 借用一帧时仍有 CSI 空闲缓冲。 */
#define JPEG_HEADER_RESERVE_BYTES 4096u /* IDF 5.5.3 DMA 输出之外另留头部 / 对齐空间。 */

static const char *TAG = "camera_service";
static int camera_fd = -1;
static const uint8_t *raw_buffer[CAMERA_RAW_BUFFERS]; /* 映射地址常驻，仅从出队到归还期间可读。 */
static jpeg_encoder_handle_t encoder;
static uint8_t *encoder_buffer; /* 编码器的工作区，下次编码可以覆盖。 */
static size_t encoder_capacity; /* 实际分配字节数，含对齐和头部余量。 */
static uint8_t *latest_jpeg; /* 以下数据、长度和帧信息由 jpeg_lock 保护，始终成组复制。 */
static size_t latest_size; /* 有效字节数，0 表示本次会话还没有可取的帧。 */
static camera_frame_info_t latest_info;
static SemaphoreHandle_t jpeg_lock;
static SemaphoreHandle_t frame_ready; /* 只提示重查，不转移帧所有权，也不累计待发送帧。 */
static atomic_bool streaming;
static atomic_bool service_ready;
static atomic_uint stream_epoch; /* 即使开关状态又变回 true，会话号也能识别跨会话的取帧。 */
static struct {
    uint32_t raw, failures, jpeg_failures, encoded, oversize, published;
    uint32_t copies, skipped, last_copy; /* UVC 已复制的张数、跨过的软件序号数和最近一次序号。 */
    uint32_t max_encode_us, max_jpeg_bytes, max_ptz_us, ptz_frames, ptz_failures;
    bool copy_seen;
} counters; /* 采集字段只由采集线程写；USB 的 copies / skipped / last_copy 受 jpeg_lock 保护。 */
static unsigned preview_quality = 72; /* r2 超限后保留降档值，重开预览也不自动升档。 */
static jpeg_encode_cfg_t jpeg_config = {
    .width = CAMERA_FRAME_WIDTH, .height = CAMERA_FRAME_HEIGHT,
    .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
    .sub_sample = JPEG_DOWN_SAMPLING_YUV420, .image_quality = 72,
};

/* 把通过检查的 JPEG 连同序号、时间一起发布，解锁后再通知消费者。 */
static void publish_frame(const uint8_t *jpeg, size_t size, const camera_frame_info_t *info,
                          uint32_t capture_epoch, bool startup)
{
    bool published = false;
    xSemaphoreTake(jpeg_lock, portMAX_DELAY);
    /* 启动自检时 USB 还没开流。正常运行时只接纳本次会话的编码结果。 */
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

/* 处理一块出队缓冲。encode 为 false 时仍取帧、检查并归还，让驱动继续采集。 */
static esp_err_t capture_frame(bool encode)
{
    /* 出队可能阻塞，提前记住会话号，防止等待或编码期间电脑停流后又重新打开。 */
    const uint32_t capture_epoch = atomic_load(&stream_epoch);
    const bool startup = !atomic_load(&service_ready);
    struct v4l2_buffer buffer = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    if (ioctl(camera_fd, VIDIOC_DQBUF, &buffer) != 0) return ESP_FAIL;
    ++counters.raw;
    const camera_frame_info_t info = {.sequence = counters.raw, .captured_us = esp_timer_get_time()};
    /* esp_video 2.5.0 的 CSI DQBUF 不填硬件 sequence / timestamp；日志明确区分来源。 */
    esp_err_t error = ESP_OK;
    uint32_t size = 0;
    /* RGB565 每像素两字节。索引、错误标记或有效长度异常时跳过编码，仍走归还路径。 */
    if (buffer.index >= CAMERA_RAW_BUFFERS || (buffer.flags & V4L2_BUF_FLAG_ERROR) ||
        buffer.bytesused != CAMERA_FRAME_WIDTH * CAMERA_FRAME_HEIGHT * 2) {
        error = ESP_ERR_INVALID_SIZE;
    } else if (encode) {
        /* 非默认取景先运行一次 PPA，所有 JPEG 降档重试共用同一帧。失败也必须走 QBUF。 */
        const uint8_t *source = NULL;
        const int64_t ptz_start = esp_timer_get_time();
        error = camera_ptz_process(raw_buffer[buffer.index], buffer.bytesused, &source);
        if (error != ESP_OK) {
            ++counters.ptz_failures;
            goto return_frame;
        }
        if (source != raw_buffer[buffer.index]) {
            const uint32_t ptz_us = (uint32_t)(esp_timer_get_time() - ptz_start);
            if (ptz_us > counters.max_ptz_us) counters.max_ptz_us = ptz_us;
            ++counters.ptz_frames;
        }
        const int64_t encode_start = esp_timer_get_time();
        /* 同一块 RGB565 最多编码六次。遇到编码器状态错误或超出 USB 预算时降档重编，
         * 其他错误直接退出。不能截短 JPEG 冒充一帧，也不能提前归还供 DMA 覆写。 */
        for (unsigned attempt = 0; attempt < 6; ++attempt) {
            jpeg_config.image_quality = preview_quality;
            size = 0;
            error = jpeg_encoder_process(encoder, &jpeg_config, source, buffer.bytesused,
                                         encoder_buffer, CAMERA_JPEG_CAPACITY, &size);
            if (error == ESP_ERR_INVALID_STATE && preview_quality > 8) {
                preview_quality = camera_jpeg_lower_quality(preview_quality);
                continue;
            }
            if (error != ESP_OK || size <= CAMERA_USB_JPEG_BUDGET || preview_quality <= 8) break;
            preview_quality = camera_jpeg_lower_quality(preview_quality);
        }
        const uint32_t elapsed = (uint32_t)(esp_timer_get_time() - encode_start);
        if (elapsed > counters.max_encode_us) counters.max_encode_us = elapsed;
        if (size > counters.max_jpeg_bytes) counters.max_jpeg_bytes = size;
        if (error != ESP_OK) ++counters.jpeg_failures;
    }
return_frame:
    /* QBUF 后原始图像可被驱动复用，下面只使用独立的编码结果。归还失败则不发布。 */
    if (ioctl(camera_fd, VIDIOC_QBUF, &buffer) != 0) return ESP_FAIL;
    if (error != ESP_OK || !encode) return error;
    /* 此检查保证长度及 JPEG 首尾完整；PC 严格解码另行验证压缩数据内容。 */
    if (!camera_jpeg_publishable(encoder_buffer, size, CAMERA_JPEG_CAPACITY, 0, CAMERA_USB_JPEG_BUDGET)) {
        if (size > CAMERA_USB_JPEG_BUDGET) ++counters.oversize;
        ESP_LOGW(TAG, "JPEG_REJECT bytes=%" PRIu32 " budget=%u quality=%u", size, CAMERA_USB_JPEG_BUDGET, preview_quality);
        return ESP_ERR_INVALID_RESPONSE;
    }
    /* 已编码且通过检查的帧仍可能因会话切换而放弃，所以 encoded 和 published 分开统计。 */
    ++counters.encoded;
    publish_frame(encoder_buffer, size, &info, capture_epoch, startup);
    return ESP_OK;
}

/* 持续处理 CSI 帧，只有 UVC 开流时才编码。单次失败后短暂让出 CPU，再尝试下一帧。 */
static void capture_task(void *argument)
{
    (void)argument;
    unsigned consecutive_failures = 0;
    int64_t last_report = esp_timer_get_time();
    uint32_t report_raw = counters.raw, report_encoded = counters.encoded, report_publish = counters.published;
    while (true) {
        /* 升级任务先要求静止，等这一帧归还后才可擦写。 */
        j15_capture_checkpoint(camera_fd);
        const esp_err_t error = capture_frame(atomic_load(&streaming));
        if (error == ESP_OK) consecutive_failures = 0;
        else {
            ++counters.failures;
            if (consecutive_failures++ % 25 == 0) ESP_LOGW(TAG, "CAPTURE_FAIL %s errno=%d", esp_err_to_name(error), errno);
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        const int64_t now = esp_timer_get_time();
        /* 每约 5 秒记录一次区间增量和累计值。copies 只到 USB 取帧这一步，实收看电脑。 */
        if (now - last_report >= 5000000) {
            uint32_t copies, skipped;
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
                     now - last_report, counters.raw, counters.raw - report_raw,
                     counters.encoded, counters.encoded - report_encoded, counters.published, counters.published - report_publish,
                     counters.failures, counters.jpeg_failures, counters.oversize, copies, skipped,
                     counters.max_encode_us, counters.max_jpeg_bytes, preview_quality,
                     heap_caps_get_free_size(MALLOC_CAP_INTERNAL), heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     counters.ptz_frames, counters.ptz_failures, counters.max_ptz_us);
            report_raw = counters.raw;
            report_encoded = counters.encoded;
            report_publish = counters.published;
            last_report = now;
        }
    }
}

/* 只在上电调用一次。失败保留日志和部分资源供诊断；复位后重试，不重复占用硬件。 */
esp_err_t camera_service_start(void)
{
    camera_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    ESP_RETURN_ON_FALSE(camera_fd >= 0, ESP_ERR_NOT_FOUND, TAG, "open CSI");
    ESP_RETURN_ON_ERROR(camera_sensor_configure_30fps(camera_fd), TAG, "verify official SC2336 30fps");
    /* 这里的 1 秒只限制 CSI 出队等待，与 UVC 消费者等新帧的预算分开。 */
    const struct timeval timeout = {.tv_sec = 1};
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_S_DQBUF_TIMEOUT, &timeout) == 0, ESP_FAIL, TAG, "set DQBUF timeout");
    struct v4l2_format mode = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .fmt.pix = {.width = CAMERA_FRAME_WIDTH, .height = CAMERA_FRAME_HEIGHT, .pixelformat = V4L2_PIX_FMT_RGB565},
    };
    /* 请求后读回驱动采用的格式，避免把其他像素布局直接交给 RGB565 编码器。 */
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_S_FMT, &mode) == 0 && ioctl(camera_fd, VIDIOC_G_FMT, &mode) == 0,
                        ESP_FAIL, TAG, "configure RGB565 errno=%d", errno);
    ESP_RETURN_ON_FALSE(mode.fmt.pix.width == CAMERA_FRAME_WIDTH && mode.fmt.pix.height == CAMERA_FRAME_HEIGHT &&
                        mode.fmt.pix.pixelformat == V4L2_PIX_FMT_RGB565,
                        ESP_ERR_NOT_SUPPORTED, TAG, "capture mode readback mismatch");
    struct v4l2_requestbuffers request = {
        .count = CAMERA_RAW_BUFFERS, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
    };
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_REQBUFS, &request) == 0 && request.count >= CAMERA_RAW_BUFFERS,
                        ESP_ERR_NO_MEM, TAG, "allocate CSI buffers errno=%d", errno);
    /* 每个槽先查容量、映射地址，再入队交给驱动。映射一直存在不代表可随时读。 */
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
    const jpeg_encode_engine_cfg_t engine_config = {.timeout_ms = 250};
    ESP_RETURN_ON_ERROR(jpeg_new_encoder_engine(&engine_config, &encoder), TAG, "JPEG encoder");
    const jpeg_encode_memory_alloc_cfg_t allocation = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    /* 编码工作区额外分配头部余量，发布区只保存有效 JPEG。两块内存分开才能边编码边取上一帧。 */
    encoder_buffer = jpeg_alloc_encoder_mem(CAMERA_JPEG_CAPACITY + JPEG_HEADER_RESERVE_BYTES, &allocation, &encoder_capacity);
    latest_jpeg = heap_caps_malloc(CAMERA_JPEG_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    jpeg_lock = xSemaphoreCreateMutex();
    frame_ready = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(encoder_buffer && encoder_capacity >= CAMERA_JPEG_CAPACITY + JPEG_HEADER_RESERVE_BYTES &&
                        latest_jpeg && jpeg_lock && frame_ready, ESP_ERR_NO_MEM, TAG, "allocate JPEG buffers and lock");
    int stream_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ESP_RETURN_ON_FALSE(ioctl(camera_fd, VIDIOC_STREAMON, &stream_type) == 0, ESP_FAIL, TAG, "start CSI errno=%d", errno);
    /* 前 15 帧让自动曝光稳定，任一次预热失败都返回错误。之后最多尝试 30 次首帧编码。 */
    for (unsigned warmup = 0; warmup < 15; ++warmup) ESP_RETURN_ON_ERROR(capture_frame(false), TAG, "CSI warmup");
    esp_err_t first_error = ESP_FAIL;
    for (unsigned attempt = 0; attempt < 30; ++attempt) {
        first_error = capture_frame(true);
        if (first_error == ESP_OK) break;
        ESP_LOGW(TAG, "FIRST_JPEG_RETRY attempt=%u error=%s", attempt + 1, esp_err_to_name(first_error));
    }
    ESP_RETURN_ON_ERROR(first_error, TAG, "first real JPEG");
    /* 先确保基本视频可用，再为数字取景准备独立输出区，USB 注册时按实际能力声明。 */
    esp_err_t ptz_status = camera_ptz_start();
    if (ptz_status != ESP_OK) ESP_LOGW(TAG, "PTZ unavailable rc=%d, full frame only", (int)ptz_status);
    /* 启动阶段同步取帧到此结束。任务创建成功后，只有 camera_frames 继续操作 CSI 和编码器。 */
    ESP_RETURN_ON_FALSE(xTaskCreate(capture_task, "camera_frames", 6144, NULL, 6, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "capture task");
    atomic_store(&service_ready, true);
    ESP_LOGI(TAG, "CAMERA_READY SC2336 %ux%u nominal_fps=30 RGB565 first_jpeg=%zu budget=%u raw_buffers=%u",
             CAMERA_FRAME_WIDTH, CAMERA_FRAME_HEIGHT, latest_size, CAMERA_USB_JPEG_BUDGET, CAMERA_RAW_BUFFERS);
    return ESP_OK;
}

/* 开停操作和 USB 复制共用锁；旧帧、旧唤醒不能越过会话边界。 */
void camera_service_set_streaming(bool active)
{
    if (!atomic_load(&service_ready)) return;
    xSemaphoreTake(jpeg_lock, portMAX_DELAY);
    counters.copy_seen = false;
    atomic_fetch_add(&stream_epoch, 1);
    /* 预热帧和上一次的末帧都不能作为新预览的首帧。停流时由 streaming 拦截读取。 */
    if (active) latest_size = 0;
    atomic_store(&streaming, active);
    xSemaphoreGive(jpeg_lock);
    xSemaphoreGive(frame_ready);
}

/* 单个消费者只复制尚未取过的最新序号。锁和通知共用等待预算，复制耗时另计。 */
size_t camera_service_copy_latest(uint8_t *buffer, size_t capacity, camera_frame_info_t *info)
{
    if (!buffer || !capacity || !info || !atomic_load(&service_ready) || !atomic_load(&streaming)) return 0;
    const uint32_t epoch = atomic_load(&stream_epoch);
    const TickType_t started = xTaskGetTickCount();
    const TickType_t budget = pdMS_TO_TICKS(CAMERA_FRAME_WAIT_MS) ? pdMS_TO_TICKS(CAMERA_FRAME_WAIT_MS) : 1;
    while (true) {
        TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= budget || xSemaphoreTake(jpeg_lock, budget - elapsed) != pdTRUE) return 0;
        if (!atomic_load(&streaming) || epoch != atomic_load(&stream_epoch)) {
            xSemaphoreGive(jpeg_lock);
            return 0;
        }
        /* 通知可能来自停流或已取过的帧，最终以锁内的长度和序号为准。 */
        const bool fresh = latest_size && (!counters.copy_seen || latest_info.sequence != counters.last_copy);
        if (fresh && latest_size > capacity) {
            xSemaphoreGive(jpeg_lock);
            return 0; /* 容量不足不消费序号，调用者可以更换缓冲。 */
        }
        if (fresh) {
            const size_t copied = latest_size;
            memcpy(buffer, latest_jpeg, copied);
            *info = latest_info;
            if (counters.copy_seen) {
                /* 无符号差允许序号回绕。只累加向前的短距离跳号，无法据此定位丢失环节。 */
                const uint32_t delta = info->sequence - counters.last_copy;
                if (delta > 1 && delta < 0x80000000u) counters.skipped += delta - 1;
            }
            counters.last_copy = info->sequence;
            counters.copy_seen = true;
            ++counters.copies;
            xSemaphoreGive(jpeg_lock);
            return copied;
        }
        xSemaphoreGive(jpeg_lock);
        elapsed = xTaskGetTickCount() - started;
        if (elapsed >= budget) return 0;
        /* 等待时不持锁，生产者才能发布。被唤醒后从循环顶部再次核对剩余时间和会话。 */
        xSemaphoreTake(frame_ready, budget - elapsed);
    }
}

/* 手动检查灰卡、取景或保存时才分配一次独立 PSRAM。取不到当前帧时不回传旧内容。
 * 仅由串行 EP0 任务持有，发布锁内只复制一次，不等待下次曝光或 PC 完成传输。 */
static uint8_t *inspection;
static uint32_t inspection_size, inspection_epoch;
static uint16_t ticket;
static int64_t inspection_time;

bool camera_sdk_snapshot(uint32_t meta[4])
{
    inspection_size = 0;
    if (!atomic_load(&service_ready) || !atomic_load(&streaming)) return false;
    if (!inspection) inspection = heap_caps_malloc(CAMERA_USB_JPEG_BUDGET, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!inspection || !xSemaphoreTake(jpeg_lock,0)) return false;
    inspection_time = esp_timer_get_time();
    inspection_epoch = atomic_load(&stream_epoch);
    const int64_t age = inspection_time - latest_info.captured_us;
    if (atomic_load(&streaming) && latest_size >= 4 && latest_size <= CAMERA_USB_JPEG_BUDGET && age >= 0 && age <= 500000) {
        inspection_size = latest_size;
        memcpy(inspection,latest_jpeg,inspection_size);
        meta[0] = latest_info.sequence;
    }
    xSemaphoreGive(jpeg_lock);
    if (!inspection_size) return false;
    if (++ticket == 0) ++ticket;
    meta[1] = inspection_size;
    meta[2] = ticket;
    meta[3] = esp_rom_crc32_le(0,inspection,inspection_size);
    return true;
}

/* PC 只请求该帧有效区，最后一块不补齐。停流、换代、超时或维护时禁止读取。 */
const uint8_t *camera_sdk_chunk(uint16_t key, uint16_t index, uint16_t length)
{
    const uint32_t offset = (uint32_t)index * 4096u;
    if (!j15_live_allowed() || !atomic_load(&streaming) || inspection_epoch != atomic_load(&stream_epoch) ||
        key != ticket || offset >= inspection_size || esp_timer_get_time()-inspection_time > 3000000) return NULL;
    const uint32_t left = inspection_size-offset;
    if (length != (left > 4096 ? 4096 : left)) return NULL;
    return inspection+offset;
}
