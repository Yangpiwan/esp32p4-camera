/* J15 的相机控制入口。TinyUSB 任务逐条处理 EP0，和 UVC 共用 ISP 控制及机内保存。
 * 不枚举或切换视频接口，也不接收升级指令。读取快照仅复制当前发布帧。 */
#include "sc2336_p4.h"
#include "camera_service.h"
#include "j15_update.h"
#include "esp_rom_crc.h"
#include <string.h>

enum { SDK_GET = 18, SDK_SET = 19, SDK_JPEG = 20, SDK_DEFAULTS = 255 };
_Static_assert(SC2336_CONTROL_COUNT == 11, "Update the J15 SDK protocol version and layout");

/* P4 和 USB 字节序均为小端，传输缓冲不要求字对齐。 */
static void put(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
static uint32_t word(const uint8_t *p) { uint32_t v; memcpy(&v, p, sizeof(v)); return v; }

/* 只接受已校验的明确写入。失败通过 STALL 返回，主机须重新读取，不得盲重试。 */
static bool apply_control(const uint8_t *p)
{
    if (word(p) != 0x31445149u || p[16] != 0x7e || word(p+12) != esp_rom_crc32_le(0,p,12)) return false;
    uint32_t id = word(p+4);
    if (id == SDK_DEFAULTS) return word(p+8) == 0 && sc2336_p4_restore() == SC2336_OK;
    return id < SC2336_CONTROL_COUNT &&
           sc2336_p4_set((sc2336_control_t)id, (int32_t)word(p+8)) == SC2336_OK;
}

/* at=0 读取全部实际值，1～11 查询对应原始范围。不把分次读数当作同一曝光时刻。 */
static bool read_controls(uint32_t at, uint8_t *p)
{
    if (at > SC2336_CONTROL_COUNT) return false;
    if (at) {
        sc2336_range_t r;
        if (sc2336_p4_range((sc2336_control_t)(at-1), &r) != SC2336_OK) return false;
        put(p,r.minimum); put(p+4,r.maximum); put(p+8,r.resolution); put(p+12,r.initial);
    } else {
        for (unsigned i=0; i<SC2336_CONTROL_COUNT; ++i) {
            int32_t value;
            if (sc2336_p4_get((sc2336_control_t)i, &value) != SC2336_OK) return false;
            put(p+4*i,value);
        }
        sc2336_rgb_t rgb;
        if (sc2336_p4_get_rgb(&rgb) != SC2336_OK) return false;
        p[44]=rgb.red; p[45]=rgb.green; p[46]=rgb.blue;
    }
    uint8_t hz;
    if (sc2336_p4_flicker_hz(&hz) != SC2336_OK) return false;
    p[47]=hz;
    put(p+48,0x31445149u); /* IQD1 */
    put(p+52,SC2336_CONTROL_COUNT);
    return true;
}

/* 只有 USB 任务访问数据区。控制传输结束前不会复用，J15 固件维护状态不受此命令改变。 */
bool j15_sdk_query(uint8_t op, uint32_t at, uint8_t *buf)
{
    if (!buf || !j15_live_allowed()) return false;
    if (op == SDK_SET) return at == 0 && apply_control(buf);
    memset(buf,0,J15_ACK);
    if (op == SDK_GET) {
        if (!read_controls(at,buf+24)) return false;
    } else if (op == SDK_JPEG && !at) {
        uint32_t meta[4];
        if (!camera_sdk_snapshot(meta)) return false;
        memcpy(buf+24,meta,sizeof(meta));
    } else return false;
    put(buf,0x31554353); put(buf+4,op); put(buf+8,0x32565750);
    put(buf+16,at); put(buf+88,j15_health());
    put(buf+92,esp_rom_crc32_le(0,buf,92));
    return true;
}
