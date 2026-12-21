/* 由 TinyUSB 视频类包含。ISP 和控制请求只投递数据，USB 任务独占端点和发送缓存。
 * UVC 1.1 表 2-1/2-2。每个属性保留最新一次变化，主机停读不会阻塞视频。 */
#include "sc2336_vc_status.h"
#include <stdatomic.h>

enum { STATUS_EXPOSURE, STATUS_GAIN, STATUS_WB, STATUS_AE, STATUS_PRIORITY,
       STATUS_ZOOM, STATUS_PAN_TILT, STATUS_COUNT };
static const struct { uint8_t entity, selector, bytes; } vc_fields[STATUS_COUNT] = {
    {1, 0x04, 4}, {3, 0x04, 2}, {3, 0x0a, 2}, {1, 0x02, 1}, {1, 0x03, 1},
    {1, 0x0b, 2}, {1, 0x0d, 8}
};
_Static_assert(2*STATUS_COUNT<=16 && SC2336_VC_STATUS_MAX>=13, "VC status capacity");
/* 前半区为 GET_INFO，后半区为 GET_CUR，优先报告手动可写状态。 */
static portMUX_TYPE vc_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint64_t value[2 * STATUS_COUNT];
    uint16_t dirty, known;
    bool open;
} vc_latest;
static atomic_bool vc_pending;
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
    if ((vc_latest.known & bit) && vc_latest.value[slot] == value) return;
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
            const uint16_t mask = (ae ? (1u<<STATUS_EXPOSURE)|(1u<<STATUS_GAIN) : 1u<<STATUS_WB) << STATUS_COUNT;
            vc_latest.dirty &= ~mask;
            vc_latest.known &= ~mask;
        }
    }
    portEXIT_CRITICAL(&vc_lock);
}

/* 调用方仅上报自动模式的实际值，单位和长度与相应 GET_CUR 相同。 */
void camera_uvc_auto_value_notify(uint8_t entity, uint8_t selector, int32_t value)
{
    for (unsigned i = STATUS_EXPOSURE; i <= STATUS_WB; ++i) {
        if (vc_fields[i].entity != entity || vc_fields[i].selector != selector) continue;
        if (value < 0 || (vc_fields[i].bytes == 2 && value > UINT16_MAX)) return;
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
        if (vc_fields[i].selector != selector) continue;
        uint64_t value=(uint32_t)first;
        if (i == STATUS_PAN_TILT) value|=(uint64_t)(uint32_t)second<<32;
        portENTER_CRITICAL(&vc_lock);
        if (vc_latest.open) vc_publish(i+STATUS_COUNT, value);
        portEXIT_CRITICAL(&vc_lock);
        return;
    }
}

/* 仅 TinyUSB 任务调用。提交失败保留待发位，下一次轮询可重试。 */
void sc2336_vc_status_poll(void)
{
    if (vc_tx.bytes || !atomic_load(&vc_pending) || !tud_ready()) return;
    if (!usbd_edpt_claim(vc_tx.rhport, SC2336_VC_STATUS_EP)) return;
    portENTER_CRITICAL(&vc_lock);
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
    p[0] = 1;                         /* VideoControl */
    p[1] = vc_fields[i].entity;
    p[2] = 0;                         /* Control Change */
    p[3] = vc_fields[i].selector;
    p[4] = info ? 1 : 0;
    for (unsigned j = 0; j < n; ++j) p[5 + j] = (uint8_t)(vc_tx.value >> (8 * j));
    /* TinyUSB 在提交失败时自行清除 BUSY 和 CLAIMED。 */
    if (usbd_edpt_xfer(vc_tx.rhport, SC2336_VC_STATUS_EP, p, 5 + n, false))
        vc_tx.bytes = 5 + n;
}

/* 发送期间可能已收到更新。只确认仍与本次发送一致的值，失败或短包继续待发。 */
static bool sc2336_vc_status_complete(xfer_result_t result, uint32_t bytes)
{
    if (vc_tx.bytes && result == XFER_RESULT_SUCCESS && bytes == vc_tx.bytes) {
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
        atomic_store(&vc_pending, vc_latest.dirty != 0);
        portEXIT_CRITICAL(&vc_lock);
    }
    vc_tx.bytes = 0;
    return true;
}
