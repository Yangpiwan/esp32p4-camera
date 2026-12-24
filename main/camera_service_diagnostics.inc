/**
 * @file camera_service_diagnostics.inc
 * @brief 处理 J15 的 KEY3 状态查询和分块快照。只由 camera_service.c 包含。
 *
 * 这里和 UVC 在同一把 jpeg_lock 下读最新帧。快照另有副本，分块期间不用阻塞预览。
 * 普通 SW2/F3 拍照不调用这些接口。显式 SHOT 诊断另走 camera_keys_offer()。
 */
/* J15 诊断协议的块大小以字节计，两个时间都按板上微秒计。 */
#define KEY3_STATUS_ID 0x3359454bu
#define SNAPSHOT_CHUNK_BYTES 4096u
#define SNAPSHOT_MAX_FRAME_AGE_US 500000
#define SNAPSHOT_VALID_US 3000000

/**
 * @brief 给旧版 J15 查询工具返回 KEY3 状态页，可连续读取末帧序号判断 UVC 是否仍在取图。
 *
 * @param out 由调用者提供 16 个 32 位整数。下标 0 是 KEY3 标识，下标 1 到 13 保留为零。
 *            采集服务就绪后，下标 14 是最近复制给 UVC 的帧序号，下标 15 是当前会话号。
 * @return 无返回值。只提供板端取帧信息，电脑是否显示或保存需在电脑端确认。
 */
void camera_review_timing(uint32_t out[16])
{
    memset(out, 0, 16 * sizeof(*out));
    out[0] = KEY3_STATUS_ID;
    if (!atomic_load(&service_ready)) return;
    /* 复制图片和开停流都用这把锁，避免读到更新一半的数据。
     * 切换会话不会清掉 last_copy。在新会话第一次成功取图前，它仍可能指向上一轮。 */
    xSemaphoreTake(jpeg_lock, portMAX_DELAY);
    out[14] = counters.last_copy;
    out[15] = atomic_load(&stream_epoch);
    xSemaphoreGive(jpeg_lock);
}

/* 下面是 J15 独立快照接口（0x64 和 0x65），供电脑调试时分多次读回一张图。
 * 如果一直读 latest_jpeg，读到一半时预览可能已换图。因此先另外复制一份，再从这份副本分块读取。
 * 这些请求由 USB 控制端点（EP0）的任务依次处理，避免两个请求同时改同一份快照。 */
static uint8_t *inspection; /* 首次分配成功后常驻，换票或超时使旧快照失效，内存留给下次复用。 */
static uint32_t inspection_size, inspection_epoch; /* 快照长度与所属会话号 */
static uint16_t ticket; /* 快照取票号（每快照一次，跳过 0） */
static int64_t inspection_time; /* 快照时刻（微秒），3 秒后过期 */

/**
 * @brief 电脑通过 J15 请求单张图片时，复制当前预览的最新一张，不会再拍一次。
 *
 * @param meta 调用方提供 4 个 32 位整数的位置。依次返回帧序号、图片字节数、取图票号、
 *             整张图的 CRC32 校验值（电脑拼完图片后可据此检查数据是否一致）。
 * @return true 表示副本已备好，可按票号读图。false 表示本次没有可读的快照。
 */
bool camera_sdk_snapshot(uint32_t meta[4])
{
    /* 新请求一来就让上一份快照失效。即使这次失败，也不能把旧图交给电脑。 */
    inspection_size = 0;
    if (!atomic_load(&service_ready) || !atomic_load(&streaming)) return false;
    if (!inspection) inspection = heap_caps_malloc(CAMERA_USB_JPEG_BUDGET, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    /* 这里不等待锁。采集任务正在更新图片时直接返回失败，电脑可重新请求。 */
    if (!inspection || !xSemaphoreTake(jpeg_lock, 0)) return false;
    inspection_time = esp_timer_get_time();
    inspection_epoch = atomic_load(&stream_epoch);
    const int64_t frame_age_us = inspection_time - latest_info.captured_us;
    /* frame_age_us 是从驱动交图到此刻经过的微秒数。只收 0 到 500000 微秒之间的图，且预览仍在进行。 */
    if (atomic_load(&streaming) &&
        latest_size >= 4 && latest_size <= CAMERA_USB_JPEG_BUDGET &&
        frame_age_us >= 0 && frame_age_us <= SNAPSHOT_MAX_FRAME_AGE_US) {
        inspection_size = latest_size;
        memcpy(inspection, latest_jpeg, inspection_size);
        meta[0] = latest_info.sequence;
    }
    xSemaphoreGive(jpeg_lock);
    if (!inspection_size) return false;
    if (++ticket == 0) ++ticket; /* 票号自增，跳过 0（0 表示无效） */
    meta[1] = inspection_size;
    meta[2] = ticket;
    meta[3] = esp_rom_crc32_le(0, inspection, inspection_size);
    return true;
}

/**
 * @brief 电脑分块读取快照时，先确认每一块都属于刚才那张图。
 *
 * 例如 5000 字节的图，先读第 0 块 4096 字节，再读第 1 块 904 字节。
 * 票号防止读到另一张快照，预览编号防止关掉再打开预览后继续取旧图。
 *
 * @param key camera_sdk_snapshot() 给出的票号
 * @param index 从 0 开始的块号
 * @param length 本次请求的字节数，必须刚好等于该块的有效长度
 * @return 成功时借用快照内存中的一段，调用者不能释放，也不要跨下次快照请求保留。
 *         状态不允许、票号不符、快照超过 3 秒、块号或长度错误时返回 NULL。
 */
const uint8_t *camera_sdk_chunk(uint16_t key, uint16_t index, uint16_t length)
{
    const uint32_t offset = (uint32_t)index * SNAPSHOT_CHUNK_BYTES;
    if (!j15_live_allowed() || !atomic_load(&streaming) || inspection_epoch != atomic_load(&stream_epoch) ||
        key != ticket || offset >= inspection_size || esp_timer_get_time() - inspection_time > SNAPSHOT_VALID_US) return NULL;
    const uint32_t remaining = inspection_size - offset;
    const uint32_t chunk_bytes = remaining > SNAPSHOT_CHUNK_BYTES ? SNAPSHOT_CHUNK_BYTES : remaining;
    if (length != chunk_bytes) return NULL;
    return inspection + offset;
}
