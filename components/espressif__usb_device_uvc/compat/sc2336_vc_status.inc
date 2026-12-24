/**
 * @file  sc2336_vc_status.inc
 * @brief 把快门事件和相机参数变化送给电脑。
 *
 * 【新人导读】先读 camera_uvc_shutter_notify()，再看 sc2336_vc_status_poll()。
 * SW2 松手确认短按后，按键任务只登记一次事件。USB 任务通过状态端点 0x83 通知电脑按下和松开。
 * 电脑收到后可按 F3 使用的流程请求静态图，见 sc2336_still.inc。F3 本身不经过这里的快门队列。
 */
/* 由 TinyUSB 视频类包含。ISP 和控制请求只投递数据，USB 任务独占端点和发送缓存。
 * UVC 1.1 表 2-1/2-2。每个属性保留最新一次变化，主机停读不会阻塞视频。 */
#include "sc2336_vc_status.h"
#include <stdatomic.h>

enum {
    STATUS_EXPOSURE,
    STATUS_GAIN,
    STATUS_WB,
    STATUS_AE,
    STATUS_PRIORITY,
    STATUS_ZOOM,
    STATUS_PAN_TILT,
    STATUS_SHARP,
    STATUS_COUNT
};

static const struct {
    uint8_t entity, selector, bytes;
} vc_fields[STATUS_COUNT] = {
    {1, 0x04, 4}, {3, 0x04, 2}, {3, 0x0a, 2}, {1, 0x02, 1}, {1, 0x03, 1},
    {1, 0x0b, 2}, {1, 0x0d, 8}, {3, 0x08, 2}
};

_Static_assert(2 * STATUS_COUNT <= 16 && SC2336_VC_STATUS_MAX >= 13, "VC status capacity");
/* 前半区为 GET_INFO，后半区为 GET_CUR，优先报告手动可写状态。 */
static portMUX_TYPE vc_lock = portMUX_INITIALIZER_UNLOCKED;

static struct {
    uint64_t value[2 * STATUS_COUNT];
    uint16_t dirty, known;
    bool open;
} vc_latest;

static atomic_bool vc_pending;

/* 最多排队 4 次快门通知，只记录入队时间。提交视频格式后，电脑仍可能没有在取图。
 * 因此入队前要有近期传完的帧，入队后还要等新的一帧传完。所有成员均由 vc_lock 保护。 */
enum { SHUTTER_DEPTH = 4, SHUTTER_PRESS = 2 * STATUS_COUNT, SHUTTER_RELEASE };

static struct {
    uint32_t sent, lost, last_frame, queued_at[SHUTTER_DEPTH]; /* 前两项统计通知次数，后两项用系统 tick 计时。 */
    /* count 是全部排队数，ready 是从队首算起已等到新帧的数量。 */
    uint8_t head, count, ready, release_tries;
    bool active, release, press_ok;
} shutter;

/* 只在锁内移走一项。提交成功时，按下包的所有权转入 vc_tx。 */
static void shutter_pop(void)
{
    shutter.head = (shutter.head + 1u) % SHUTTER_DEPTH;
    --shutter.count;
    if (shutter.ready)
        --shutter.ready;
}

/* 超过 250 毫秒没有新帧，或单次排队超过 250 毫秒，就丢弃相应的待发通知。
 * 停流也清掉排队项，避免下次开预览时误拍。已经提交的按下包仍需配对发送松开包。 */
static void shutter_expire(uint32_t now)
{
    if (now - shutter.last_frame > pdMS_TO_TICKS(250))
        shutter.active = false;
    while (shutter.count &&
           (!shutter.active || now - shutter.queued_at[shutter.head] > pdMS_TO_TICKS(250))) {
        ++shutter.lost;
        shutter_pop();
    }
}

/* 由 TinyUSB 任务上报传输进度，按键扫描任务无需读取视频驱动状态。 */
void sc2336_vc_preview(bool frame)
{
    portENTER_CRITICAL(&vc_lock);
    const uint32_t now = xTaskGetTickCount();
    if (!frame)
        shutter.active = false;
    shutter_expire(now);
    if (frame && vc_latest.open) {
        shutter.active = true;
        shutter.last_frame = now;
        shutter.ready = shutter.count;
        if (shutter.ready)
            atomic_store(&vc_pending, true);
    }
    portEXIT_CRITICAL(&vc_lock);
}

/* 状态端点未打开时忽略请求。已打开但没有近期视频或队满时，计一次丢弃。 */
void camera_uvc_shutter_notify(void)
{
    portENTER_CRITICAL(&vc_lock);
    if (vc_latest.open) {
        const uint32_t now = xTaskGetTickCount();
        if (!shutter.active || now - shutter.last_frame > pdMS_TO_TICKS(250) ||
            shutter.count == SHUTTER_DEPTH) {
            ++shutter.lost;
        } else {
            shutter.queued_at[(shutter.head + shutter.count) % SHUTTER_DEPTH] = now;
            ++shutter.count;
            atomic_store(&vc_pending, true);
        }
    }
    portEXIT_CRITICAL(&vc_lock);
}

/* 在锁内读取同一 USB 会话的两项计数。sent 只表示按下和松开都发完，
 * 还要看 KEY4 中的主机触发数、静态帧完成数，才能判断后面的取图流程走到了哪一步。 */
void camera_uvc_shutter_counts(uint32_t *sent, uint32_t *lost)
{
    portENTER_CRITICAL(&vc_lock);
    if (sent)
        *sent = shutter.sent;
    if (lost)
        *lost = shutter.lost;
    portEXIT_CRITICAL(&vc_lock);
}

/* 仅 TinyUSB 任务在配置和完成回调中写入。XU7 一次取出同一时刻的两个计数。 */
static atomic_uint vc_delivered;

uint32_t camera_uvc_status_counts(void)
{
    return atomic_load(&vc_delivered);
}

static struct {
    uint64_t value;
    uint8_t rhport, slot, bytes;
} vc_tx;

CFG_TUD_MEM_SECTION static struct {
    TUD_EPBUF_DEF(packet, SC2336_VC_STATUS_MAX);
} vc_buffer;

/* 总线重置时丢弃旧会话未读事件；新连接可通过 GET_CUR/GET_INFO 重新获取状态。 */
static void sc2336_vc_status_configure(uint8_t rhport, bool open)
{
    portENTER_CRITICAL(&vc_lock);
    vc_latest.open = open;
    vc_latest.dirty = vc_latest.known = 0;
    shutter.active = shutter.release = shutter.press_ok = false;
    shutter.head = shutter.count = shutter.ready = shutter.release_tries = 0;
    shutter.sent = shutter.lost = 0;
    atomic_store(&vc_delivered, 0);
    atomic_store(&vc_pending, false);
    portEXIT_CRITICAL(&vc_lock);
    vc_tx.rhport = rhport;
    vc_tx.bytes = 0;
}

/* 只在 vc_lock 内更新最新值。相同读数不反复占用中断带宽。 */
static void vc_publish(unsigned slot, uint64_t value)
{
    const uint16_t bit = 1u << slot;
    if ((vc_latest.known & bit) && vc_latest.value[slot] == value)
        return;
    vc_latest.known |= bit;
    vc_latest.dirty |= bit;
    vc_latest.value[slot] = value;
    atomic_store(&vc_pending, true);
}

/* 此时模式已在图像链路生效。退出自动时撤销尚未提交的旧自动读数。 */
void camera_uvc_mode_notify(bool ae, bool enabled)
{
    portENTER_CRITICAL(&vc_lock);
    if (vc_latest.open) {
        vc_publish(ae ? STATUS_EXPOSURE : STATUS_WB, enabled ? 0x0f : 0x0b);
        if (ae) {
            /* 手动写增益会退出自动曝光。增益自身一直可写，不改变它的 D2。 */
            vc_publish(STATUS_AE + STATUS_COUNT, enabled ? 8 : 1);
            vc_publish(STATUS_PRIORITY + STATUS_COUNT, 0); /* 切换模式会撤销低照度。 */
        }
        if (!enabled) {
            const uint16_t mask = (ae ? (1u << STATUS_EXPOSURE) | (1u << STATUS_GAIN) : 1u << STATUS_WB)
                                  << STATUS_COUNT;
            vc_latest.dirty &= ~mask;
            vc_latest.known &= ~mask;
        }
    }
    portEXIT_CRITICAL(&vc_lock);
}

/* 上报锐度或自动调节后的曝光、增益和白平衡。单位和长度与电脑查询当前值时一致。 */
void camera_uvc_auto_value_notify(uint8_t entity, uint8_t selector, int32_t value)
{
    /* 锐度只保留末次上报值。SW2 长按仅计数，不会触发这条通知。 */
    if (entity == 3 && selector == 8 && value >= 0 && value <= 255) {
        portENTER_CRITICAL(&vc_lock);
        if (vc_latest.open)
            vc_publish(STATUS_SHARP + STATUS_COUNT, (uint32_t)value);
        portEXIT_CRITICAL(&vc_lock);
        return;
    }
    for (unsigned i = STATUS_EXPOSURE; i <= STATUS_WB; ++i) {
        if (vc_fields[i].entity != entity || vc_fields[i].selector != selector)
            continue;
        if (value < 0 || (vc_fields[i].bytes == 2 && value > UINT16_MAX))
            return;
        portENTER_CRITICAL(&vc_lock);
        const unsigned mode = i == STATUS_GAIN ? STATUS_EXPOSURE : i;
        if (vc_latest.open && (!(vc_latest.known & (1u << mode)) || (vc_latest.value[mode] & 4)))
            vc_publish(i + STATUS_COUNT, (uint32_t)value);
        portEXIT_CRITICAL(&vc_lock);
        return;
    }
}

/* 相机终端联动。平移和俯仰始终作为同一个 8 字节控制值上报。 */
void camera_uvc_ct_notify(uint8_t selector, int32_t first, int32_t second)
{
    for (unsigned i = STATUS_PRIORITY; i <= STATUS_PAN_TILT; ++i) {
        if (vc_fields[i].selector != selector)
            continue;
        uint64_t value = (uint32_t)first;
        if (i == STATUS_PAN_TILT)
            value |= (uint64_t)(uint32_t)second << 32;
        portENTER_CRITICAL(&vc_lock);
        if (vc_latest.open)
            vc_publish(i + STATUS_COUNT, value);
        portEXIT_CRITICAL(&vc_lock);
        return;
    }
}

/* 完成结果不明时，重发按下可能导致多拍。只补松开包，最多尝试三次。 */
static void shutter_complete(bool ok)
{
    portENTER_CRITICAL(&vc_lock);
    if (vc_tx.slot == SHUTTER_PRESS) {
        shutter.press_ok = ok;
        shutter.release = true;
        shutter.release_tries = 0;
    } else if (ok || ++shutter.release_tries >= 3) {
        if (ok && shutter.press_ok)
            ++shutter.sent;
        else
            ++shutter.lost;
        shutter.release = false;
    }
    atomic_store(&vc_pending, vc_latest.dirty || shutter.release || shutter.count);
    portEXIT_CRITICAL(&vc_lock);
}

/* 仅 TinyUSB 任务调用。上一个包传完前，vc_tx.bytes 非零，不能改写共享的 vc_buffer.packet。
 * 先配对发松开包，再发新快门，最后发送属性变化。尚未提交的按下包允许在有效期内重试。 */
void sc2336_vc_status_poll(void)
{
    if (!atomic_load(&vc_pending))
        return;
    portENTER_CRITICAL(&vc_lock);
    shutter_expire(xTaskGetTickCount());
    const bool send = shutter.release || shutter.ready || vc_latest.dirty;
    atomic_store(&vc_pending, send || shutter.count);
    portEXIT_CRITICAL(&vc_lock);
    if (!send || vc_tx.bytes || !tud_ready())
        return;
    if (!usbd_edpt_claim(vc_tx.rhport, SC2336_VC_STATUS_EP))
        return;
    portENTER_CRITICAL(&vc_lock);
    if (shutter.release || shutter.ready) {
        const bool release = shutter.release;
        vc_tx.slot = release ? SHUTTER_RELEASE : SHUTTER_PRESS;
        portEXIT_CRITICAL(&vc_lock);
        uint8_t *p = vc_buffer.packet;
        p[0] = 2; /* VideoStreaming */
        p[1] = 1; /* 接口号 */
        p[2] = 0; /* Button Press */
        p[3] = release ? 0 : 1;
        if (usbd_edpt_xfer(vc_tx.rhport, SC2336_VC_STATUS_EP, p, 4, false)) {
            /* 这里只是提交了事件，最终结果由 sc2336_vc_status_complete() 处理。 */
            vc_tx.bytes = 4;
            if (!release) {
                portENTER_CRITICAL(&vc_lock);
                shutter_pop();
                portEXIT_CRITICAL(&vc_lock);
            }
        } else if (release) {
            shutter_complete(false);
        }
        return;
    }
    if (!vc_latest.dirty) {
        atomic_store(&vc_pending, false);
        portEXIT_CRITICAL(&vc_lock);
        usbd_edpt_release(vc_tx.rhport, SC2336_VC_STATUS_EP);
        return;
    }
    const unsigned slot = __builtin_ctz((unsigned)vc_latest.dirty);
    vc_tx.slot = slot;
    vc_tx.value = vc_latest.value[slot];
    portEXIT_CRITICAL(&vc_lock);

    const unsigned i = slot % STATUS_COUNT;
    const bool info = slot < STATUS_COUNT;
    const unsigned n = info ? 1 : vc_fields[i].bytes;
    uint8_t *p = vc_buffer.packet;
    p[0] = 1; /* VideoControl */
    p[1] = vc_fields[i].entity;
    p[2] = 0; /* Control Change */
    p[3] = vc_fields[i].selector;
    p[4] = info ? 1 : 0;
    for (unsigned j = 0; j < n; ++j)
        p[5 + j] = (uint8_t)(vc_tx.value >> (8 * j));
    /* TinyUSB 在提交失败时自行清除 BUSY 和 CLAIMED。 */
    if (usbd_edpt_xfer(vc_tx.rhport, SC2336_VC_STATUS_EP, p, 5 + n, false))
        vc_tx.bytes = 5 + n;
}

/* 发送期间可能已收到更新。只确认仍与本次发送一致的值，失败或短包继续待发。 */
static bool sc2336_vc_status_complete(xfer_result_t result, uint32_t bytes)
{
    if (vc_tx.bytes && vc_tx.slot >= SHUTTER_PRESS) {
        shutter_complete(result == XFER_RESULT_SUCCESS && bytes == vc_tx.bytes);
    } else if (vc_tx.bytes && result == XFER_RESULT_SUCCESS && bytes == vc_tx.bytes) {
        portENTER_CRITICAL(&vc_lock);
        /* 只统计主机取走的完整值通知。合并、排队、GET_INFO、失败和短包均不计。
         * 即使提交后已有更新，本次旧值的 USB 传输仍确实完成。 */
        if (vc_tx.slot == STATUS_COUNT + STATUS_WB) {
            uint32_t counts = atomic_load(&vc_delivered);
            atomic_store(&vc_delivered, (counts & 0xffff0000u) | ((counts + 1u) & 0xffffu));
        } else if (vc_tx.slot == STATUS_COUNT + STATUS_EXPOSURE) {
            atomic_fetch_add(&vc_delivered, 0x10000u);
        }
        if (vc_latest.value[vc_tx.slot] == vc_tx.value)
            vc_latest.dirty &= ~(1u << vc_tx.slot);
        atomic_store(&vc_pending, vc_latest.dirty || shutter.count);
        portEXIT_CRITICAL(&vc_lock);
    }
    vc_tx.bytes = 0;
    return true;
}
