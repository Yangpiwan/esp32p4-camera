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
    return 0;
}
