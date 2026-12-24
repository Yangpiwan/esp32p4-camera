// 端点忙时不能把请求算成已完成。测试按提交与完成回调的先后顺序核对通知状态。
/* 离线运行实际 VC 通知代码。模拟端点占用、短包、提交失败和模式切换，不访问 USB。 */
#include <stdbool.h>
#include <stdint.h>
#define CFG_TUD_MEM_SECTION
#define TUD_EPBUF_DEF(name, count) uint8_t name[count]
#define XFER_RESULT_SUCCESS 0
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(lock) (++*(lock))
#define portEXIT_CRITICAL(lock) (--*(lock))
typedef int portMUX_TYPE;
typedef int xfer_result_t;
static bool ready, busy, reject;
static unsigned transfers, n;
static uint32_t tick;
#define xTaskGetTickCount() tick
#define pdMS_TO_TICKS(x) (x)
static uint8_t *wire;
static bool tud_ready(void) { return ready; }
static bool usbd_edpt_claim(unsigned port, unsigned ep)
{
    if (port != 1 || ep != 0x83 || busy) return false;
    busy = true;
    return true;
}
static void usbd_edpt_release(unsigned port, unsigned ep)
{
    if (port == 1 && ep == 0x83) busy = false;
}
static bool usbd_edpt_xfer(unsigned port, unsigned ep, uint8_t *p, unsigned size, bool isr)
{
    if (reject || !busy || isr || size > 16) {
        usbd_edpt_release(port, ep);
        return false;
    }
    ++transfers;
    n = size;
    wire = p;
    return true;
}
#include "../compat/sc2336_vc_status.inc"
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static bool packet(unsigned entity, unsigned selector, bool info, uint64_t value)
{
    unsigned size=info || selector==2 || selector==3 ? 6u : selector==13 ? 13u : entity==1 && selector==4 ? 9u : 7u;
    if (!busy || !wire || vc_lock || n != size) return false;
    if (wire[0] != 1 || wire[1] != entity || wire[2] != 0 ||
        wire[3] != selector || wire[4] != info) return false;
    for (unsigned i = 5; i < n; ++i)
        if (wire[i] != (uint8_t)(value >> (8 * (i - 5)))) return false;
    return true;
}
static void done(unsigned result, unsigned bytes)
{
    busy = false;
    sc2336_vc_status_complete(result, bytes);
    sc2336_vc_status_poll();
}

/* UVC 1.1 表 2-3，来源为接口 1 的 VS 按钮。 */
static bool shutter_packet(unsigned state)
{
    return busy && wire && !vc_lock && n == 4 && wire[0] == 2 && wire[1] == 1 &&
           wire[2] == 0 && wire[3] == state;
}

static bool totals(uint32_t sent, uint32_t lost)
{
    uint32_t actual_sent, actual_lost;
    camera_uvc_shutter_counts(&actual_sent, &actual_lost);
    return !vc_lock && sent == actual_sent && lost == actual_lost;
}

/* 先证明无预览不积压，再模拟快门与 ISP 属性并发，核对异步传输完成顺序。 */
static int test_shutter(void)
{
    camera_uvc_shutter_notify();
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(!busy && totals(0,1));
    camera_uvc_auto_value_notify(3,8,255);
    sc2336_vc_status_poll();
    CHECK(packet(3,8,false,255));
    camera_uvc_shutter_notify();
    camera_uvc_auto_value_notify(3,8,52);
    sc2336_vc_preview(true);
    CHECK(packet(3,8,false,255));
    done(0,n);
    CHECK(shutter_packet(1) && totals(0,1));
    camera_uvc_shutter_notify();
    sc2336_vc_preview(true);
    done(0,n);
    CHECK(shutter_packet(0) && totals(0,1));
    done(0,n);
    CHECK(shutter_packet(1) && totals(1,1));
    done(0,n);
    CHECK(shutter_packet(0));
    done(0,n);
    CHECK(packet(3,8,false,52) && totals(2,1));
    done(0,n);
    CHECK(!busy && camera_uvc_status_counts()==0);

    /* 提交没成功时 DMA 未接手，允许重试。完成结果不明时绝不重复发按下包。 */
    reject = true;
    camera_uvc_shutter_notify();
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(!busy && totals(2,1));
    reject = false;
    sc2336_vc_status_poll();
    CHECK(shutter_packet(1));
    done(0,3);
    CHECK(shutter_packet(0));
    done(0,n);
    CHECK(!busy && totals(2,2));
    camera_uvc_shutter_notify();
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(shutter_packet(1));
    done(0,n);
    CHECK(shutter_packet(0));
    done(1,0);
    CHECK(shutter_packet(0) && totals(2,2));
    done(0,n);
    CHECK(!busy && totals(3,2));

    /* 短暂停流后直接重开、长时间不读取端点，均不能在新预览补发。 */
    camera_uvc_shutter_notify();
    sc2336_vc_preview(false);
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(!busy && totals(3,3));
    camera_uvc_shutter_notify();
    tick += 500;
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(!busy && totals(3,4));
    tick += 500;
    camera_uvc_shutter_notify();
    sc2336_vc_status_poll();
    CHECK(!busy && totals(3,5));

    /* tick 回卷后有效按键依然可用。USB 总线复位后清空在途状态和旧计数。 */
    tick = UINT32_MAX-15;
    sc2336_vc_preview(true);
    camera_uvc_shutter_notify();
    tick = 15;
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(shutter_packet(1));
    sc2336_vc_status_configure(1,false);
    done(0,n);
    sc2336_vc_status_configure(1,true);
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(!busy && totals(0,0));

    /* 主机不再读视频时，不能仅靠上一次视频帧投递快门。 */
    camera_uvc_shutter_notify();
    sc2336_vc_status_poll();
    CHECK(!busy && totals(0,0));
    tick += 500;
    sc2336_vc_status_poll();
    CHECK(!busy && totals(0,1));

    /* 连续按键不能被合并，等待空间耗尽时整对丢弃并且只记一次。 */
    sc2336_vc_preview(true);
    for (int i=0; i<5; ++i) camera_uvc_shutter_notify();
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(totals(0,2));
    for (int i=0; i<4; ++i) {
        CHECK(shutter_packet(1));
        done(0,n);
        CHECK(shutter_packet(0));
        done(0,n);
    }
    CHECK(!busy && totals(4,2));

    /* 松开包一直失败时有界重试，后续的属性通知仍然能完成。 */
    camera_uvc_shutter_notify();
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(shutter_packet(1));
    camera_uvc_ct_notify(11,150,0);
    done(0,n);
    for (int i=0;i<3;++i) {
        CHECK(shutter_packet(0));
        done(1,0);
    }
    CHECK(packet(1,11,false,150) && totals(4,3));
    done(0,n);
    CHECK(!busy && !vc_lock && !atomic_load(&vc_pending));

    /* 预览刚停时，已提交的按下仍配对松开，尚未提交的下一次点击丢弃。 */
    camera_uvc_shutter_notify();
    camera_uvc_shutter_notify();
    sc2336_vc_preview(true);
    sc2336_vc_status_poll();
    CHECK(shutter_packet(1));
    sc2336_vc_preview(false);
    done(0,n);
    CHECK(shutter_packet(0) && totals(4,4));
    done(0,n);
    CHECK(!busy && totals(5,4));
    return 0;
}
int main(void)
{
    sc2336_vc_status_configure(1, false);
    camera_uvc_mode_notify(true, true);
    sc2336_vc_status_configure(1, true);
    ready = true;
    sc2336_vc_status_poll();
    CHECK(!busy && !transfers);
    camera_uvc_mode_notify(true, true);
    camera_uvc_mode_notify(false, false);
    camera_uvc_auto_value_notify(1, 4, 331);
    camera_uvc_auto_value_notify(3, 4, 30);
    camera_uvc_auto_value_notify(3, 10, 5700); /* 手动模式忽略 */
    camera_uvc_auto_value_notify(3, 6, 54);   /* 无关属性忽略 */
    ready = false;
    sc2336_vc_status_poll();
    ready = true;
    reject = true;
    sc2336_vc_status_poll();
    CHECK(!busy && !transfers);
    reject = false;
    sc2336_vc_status_poll();
    CHECK(packet(1, 4, true, 15));
    done(1, n);
    CHECK(packet(1, 4, true, 15));
    done(0, n - 1);
    CHECK(packet(1, 4, true, 15));
    done(0, n);
    CHECK(packet(3, 10, true, 11));
    done(0, n);
    CHECK(packet(1, 4, false, 331));
    CHECK(camera_uvc_status_counts()==0);
    done(1,n);
    CHECK(packet(1, 4, false, 331));
    done(0,n-1);
    CHECK(packet(1, 4, false, 331));
    CHECK(camera_uvc_status_counts()==0);
    camera_uvc_auto_value_notify(1, 4, 116);
    camera_uvc_auto_value_notify(1, 4, 120);
    sc2336_vc_status_poll();
    CHECK(packet(1, 4, false, 331)); /* USB 持有的 DMA 缓冲不被在途更新覆盖 */
    done(0, n);
    CHECK(packet(1, 4, false, 120));
    done(0, n);
    CHECK(packet(3, 4, false, 30));
    done(0, n);
    CHECK(packet(1, 2, false, 8));
    done(0, n);
    CHECK(packet(1, 3, false, 0));
    done(0, n);
    camera_uvc_auto_value_notify(3, 4, 30);
    sc2336_vc_status_poll();
    CHECK(!busy);
    camera_uvc_ct_notify(3,1,0);
    sc2336_vc_status_poll();
    CHECK(packet(1, 3, false, 1));
    done(0, n);
    camera_uvc_auto_value_notify(3, 4, 180);
    camera_uvc_mode_notify(true, false);
    camera_uvc_mode_notify(false, true);
    camera_uvc_auto_value_notify(3, 10, 5700);
    sc2336_vc_status_poll();
    CHECK(packet(1, 4, true, 11));
    done(0, n);
    CHECK(packet(3, 10, true, 15));
    done(0, n);
    CHECK(packet(3, 10, false, 5700));
    done(0, n);
    CHECK(packet(1, 2, false, 1));
    done(0, n);
    CHECK(packet(1, 3, false, 0));
    done(0, n);
    CHECK(!busy);
    CHECK(camera_uvc_status_counts()==0x20001u);
    atomic_store(&vc_delivered,0xffffffffu);
    camera_uvc_auto_value_notify(3, 10, 5800);
    sc2336_vc_status_poll();
    CHECK(packet(3, 10, false, 5800));
    done(0,n);
    CHECK(camera_uvc_status_counts()==0xffff0000u);
    camera_uvc_ct_notify(11,125,0);
    camera_uvc_ct_notify(13,-36000,36000);
    sc2336_vc_status_poll();
    CHECK(packet(1, 11, false, 125));
    done(0, n);
    CHECK(packet(1, 13, false, ((uint64_t)36000<<32)|(uint32_t)-36000));
    done(0, n);
    CHECK(!busy);
    camera_uvc_mode_notify(true, true);
    sc2336_vc_status_poll();
    CHECK(packet(1, 4, true, 15));
    camera_uvc_mode_notify(true, false);
    done(0, n);
    CHECK(packet(1, 4, true, 11));
    sc2336_vc_status_configure(1, false);
    done(0, n);
    sc2336_vc_status_configure(1, true);
    sc2336_vc_status_poll();
    CHECK(!busy && !vc_lock && !atomic_load(&vc_pending) && camera_uvc_status_counts()==0);
    camera_uvc_auto_value_notify(3,8,224);
    sc2336_vc_status_poll();
    CHECK(packet(3,8,false,224));
    camera_uvc_auto_value_notify(3,8,52);
    done(0,n);
    CHECK(packet(3,8,false,52));
    done(0,n);
    CHECK(!busy);
    return test_shutter();
}
