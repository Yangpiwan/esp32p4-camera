/**
 * @file camera_shot.c
 * @brief 响应 J15 的显式 SHOT 命令。采集任务提供 JPEG，电脑按票号分块读取。
 *
 * EMPTY 空闲 → WAITING 等新帧 → COPYING 复制中 → READY 等电脑确认。
 * 只有等待新帧会超时。普通 SW2 和 F3 沿用 UVC，完全不需要这里的照片槽。
 */
#include "camera_keys.h"
#include "camera_shot_private.h"
#include "camera_service.h"
#include "j15_update.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include <stdatomic.h>
#include <string.h>

/* 仅用于显式的 SHOT 台架诊断。按键和 UVC 不使用该缓冲。 */
enum { EMPTY, WAITING, COPYING, READY };
enum { DIAGNOSTIC_CHUNK_BYTES = 4096 };
typedef struct {
    uint8_t *jpeg;                 /* 首次诊断才分配。READY 期间有效区为 [0,size)。 */
    uint32_t sequence, size, crc; /* 出队序号、有效字节数和整张诊断图的 CRC32。 */
    uint16_t ticket; /* 每张有效诊断图换一个非零票号，防止误读旧图。 */
} photo_t;

enum { SHOT_TIMEOUT_US = 2500000 }; /* 仅 WAITING 等新图有 2.5 秒期限。READY 要等电脑按票号确认后才可复用。 */
static atomic_bool need_frame; /* 采集任务先快速判断，取得锁后再核对状态。 */
static struct {
    photo_t diagnostic;
    int64_t requested_us;
    uint8_t phase;
    uint32_t tests, captures, refused, expired, acknowledged;
} slot;

/* 只有 J15 的命令处理任务提交请求。已分配的缓冲跨多次诊断复用。 */
bool camera_shot_request(void)
{
    /* 分配在锁外进行，失败可重试，不影响按键或视频。 */
    uint8_t *buffer = slot.diagnostic.jpeg;
    if (!buffer) buffer = heap_caps_malloc(CAMERA_USB_JPEG_BUDGET, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&camera_keys_guard);
    bool ok = buffer != NULL && slot.phase == EMPTY;
    if (ok) {
        slot.diagnostic.jpeg = buffer;
        slot.requested_us = now;
        slot.phase = WAITING;
        ++slot.tests;
        atomic_store(&need_frame, true);
    } else {
        ++slot.refused;
    }
    portEXIT_CRITICAL(&camera_keys_guard);
    return ok;
}

/* 复制中和已返回票号的图都要保留，不能被扫描任务回收。 */
void camera_shot_expire_locked(int64_t now_us)
{
    if (slot.phase != WAITING || now_us - slot.requested_us < SHOT_TIMEOUT_US) return;
    slot.phase = EMPTY;
    ++slot.expired;
    atomic_store(&need_frame, false);
}

/**
 * @brief 让采集任务判断是否有台架诊断在等一张新图。
 * @return true 表示有 SHOT 请求，即使电脑未开预览也需要编码。
 */
bool camera_keys_waiting(void) { return atomic_load(&need_frame); }

/**
 * @brief 让采集任务把符合时间条件的一帧交给 SHOT 诊断。
 * @param jpeg 编码器持有的完整 JPEG，调用结束后可以复用。
 * @param bytes 本帧的有效字节数，上限为 CAMERA_USB_JPEG_BUDGET。
 * @param sequence 原始图像从驱动出队时分配的序号。
 * @param dequeued_us 原帧出队时刻，单位为上电后的微秒。
 * @return 无返回值。请求前出队的帧会被跳过，继续等新帧或超时。
 */
void camera_keys_offer(const uint8_t *jpeg, size_t bytes, uint32_t sequence, int64_t dequeued_us)
{
    if (!camera_keys_waiting() || !jpeg || bytes < 4 || bytes > CAMERA_USB_JPEG_BUDGET) return;
    portENTER_CRITICAL(&camera_keys_guard);
    if (slot.phase != WAITING || dequeued_us < slot.requested_us) {
        portEXIT_CRITICAL(&camera_keys_guard);
        return;
    }
    slot.phase = COPYING;
    atomic_store(&need_frame, false);
    photo_t *dest = &slot.diagnostic;
    portEXIT_CRITICAL(&camera_keys_guard);

    /* COPYING 期间由采集任务独占诊断槽。复制和校验放在锁外，避免阻塞按键与状态查询。 */
    memcpy(dest->jpeg, jpeg, bytes);
    uint32_t crc = esp_rom_crc32_le(0, dest->jpeg, bytes);
    portENTER_CRITICAL(&camera_keys_guard);
    dest->crc = crc;
    dest->sequence = sequence;
    dest->size = bytes;
    if (++dest->ticket == 0) ++dest->ticket;
    ++slot.captures;
    /* 最后发布就绪标志。此后 USB 可以读图，直到有效确认后才允许复用。 */
    slot.phase = READY;
    portEXIT_CRITICAL(&camera_keys_guard);
}

/**
 * @brief 填写 KEY2 中的诊断统计，查看统计不会取走照片。
 * @param[out] out 依次写入已分配槽数、待确认张数、已完成张数和保留的零值。
 * @return 无返回值。正常使用 SW2 或 F3 时，这四项都不会增加。
 */
void camera_keys_queue(uint32_t out[4])
{
    portENTER_CRITICAL(&camera_keys_guard);
    out[0] = slot.diagnostic.jpeg != NULL;
    out[1] = slot.phase == READY;
    out[2] = slot.captures;
    out[3] = 0;
    portEXIT_CRITICAL(&camera_keys_guard);
}

/* 保留 KEY1 既有布局。只有 READY 状态的帧号、长度、票号和 CRC 可供电脑读取。 */
void camera_shot_fill_key1_locked(uint32_t data[16])
{
    enum { SHOT_WAITING = 1u << 3, SHOT_READY = 1u << 4, SHOT_COPYING = 1u << 6 };
    const bool ready = slot.phase == READY;
    const photo_t *diag = &slot.diagnostic;
    if (slot.phase == WAITING) data[1] |= SHOT_WAITING;
    if (ready) data[1] |= SHOT_READY;
    if (slot.phase == COPYING) data[1] |= SHOT_COPYING;
    data[4] = slot.refused;
    data[5] = ready ? diag->sequence : 0;
    data[6] = ready ? diag->size : 0;
    data[7] = ready ? diag->ticket : 0;
    data[8] = ready ? diag->crc : 0;
    data[10] = slot.expired;
    data[11] = slot.acknowledged;
    data[12] = slot.tests;
    data[13] = slot.phase != EMPTY;
}

/**
 * @brief 从已就绪的诊断图定位一段数据，由 USB 控制端点顺序读取。
 * @param ticket 本张诊断图的票号。
 * @param index 从 0 开始的分片编号，每片最多 4096 字节。
 * @param length 请求的字节数，末片只允许读取剩余长度。
 * @return 成功时借出诊断槽中的地址，确认前有效。票号、长度或状态不符时返回 NULL。
 */
const uint8_t *camera_keys_chunk(uint16_t ticket, uint16_t index, uint16_t length)
{
    if (!j15_live_allowed() || !length || length > DIAGNOSTIC_CHUNK_BYTES) return NULL;
    uint32_t offset = index * DIAGNOSTIC_CHUNK_BYTES;
    const uint8_t *part = NULL;
    portENTER_CRITICAL(&camera_keys_guard);
    const photo_t *diag = &slot.diagnostic;
    if (slot.phase == READY && diag->ticket == ticket && offset < diag->size) {
        uint32_t left = diag->size - offset;
        const uint32_t expected = left < DIAGNOSTIC_CHUNK_BYTES ? left : DIAGNOSTIC_CHUNK_BYTES;
        if (length == expected) part = diag->jpeg + offset;
    }
    portEXIT_CRITICAL(&camera_keys_guard);
    return part;
}

/* 错误或重复的确认都不能使下一张图覆盖仍在读取的诊断图。 */
bool camera_shot_release_locked(uint32_t ticket, uint32_t crc)
{
    const photo_t *diag = &slot.diagnostic;
    if (slot.phase != READY || ticket != diag->ticket || crc != diag->crc) return false;
    ++slot.acknowledged;
    slot.phase = EMPTY; /* 保留已分配的 PSRAM，下一次诊断可直接复用。 */
    return true;
}
