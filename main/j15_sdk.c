/**
 * @file  j15_sdk.c
 * @brief 处理电脑端开发工具（SDK）发来的读参数、改参数、取快照及按键诊断请求。
 *
 * 【新人导读】电脑通过 J15 的 USB 控制端点 EP0 发短请求。驱动 TinyUSB 在
 * tusb/j15_msos.inc 中先核对方向和长度，再把内部命令号交给 j15_sdk_query。
 *   GET（18）查询 11 项图像参数或某一项的范围。SET（19）用 17 字节修改一项。
 *   JPEG（20）请 camera_service.c 留下正在预览的一张压缩图，不会让传感器重新拍照。
 *   KEYS（22）读取按键、快门和静态图传输统计。按键事件从 camera_keys.c 进入 UVC。
 * GET、JPEG 和 KEYS 各返回 96 字节。预览快照通过 0x65 分片读取，台架诊断图通过 0x67 读取。
 * SW2 和 F3 的正常照片直接通过视频接口送到电脑，无需从这里取回或确认。
 * 调参走 sc2336_p4_* 板端接口，和电脑摄像头属性页共用图像处理与存档逻辑。
 */
#include "sc2336_p4.h"
#include "camera_service.h"
#include "camera_keys.h"
#include "camera_af.h"
#include "j15_update.h"
#include "esp_rom_crc.h"
#include <string.h>

/* USB 视频类填入 16 个 32 位字，记录主机请求和设备传输结果，不包含照片像素。 */
extern void camera_uvc_still_status(uint32_t out[16]);

/* 255 是 SET 内专门用于恢复整组默认值的控制编号，调用时必须再把值设成 0。 */
enum { SDK_GET = 18, SDK_SET = 19, SDK_JPEG = 20, SDK_KEYS = 22, SDK_ACK = 24, SDK_SHOT = 25, SDK_FOCUS = 26, SDK_DEFAULTS = 255 };
/* 协议按 11 项×4 字节排布，参数个数变了必须同步升级协议版本和布局 */
_Static_assert(SC2336_CONTROL_COUNT == 11, "Update the J15 SDK protocol version and layout");

/* 协议中一个整数占 4 字节，低位在前，和 P4 存放顺序相同。put 写入，word 读出。
 * 电脑传来的字段地址未必是 4 的倍数，用 memcpy 复制可避免直接读写未对齐地址。 */
static void put(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
/* 从包内取一个小端 32 位字段。调用者须先核实该字段的 4 个字节均在包内。 */
static uint32_t word(const uint8_t *p) { uint32_t v; memcpy(&v, p, sizeof(v)); return v; }

/**
 * @brief 修改参数前先核对报文。开头应为 IQD1，末尾应是 0x7E，CRC32 用于检查前 12 字节是否损坏。
 * 字节 4～7 是控制编号，8～11 是要设置的值，12～15 存放校验值。
 * @param p USB 回调检查过长度的 17 字节请求。
 * @return true 表示板端操作完成。是否已写入断电存储还要查看保存状态。
 *         返回 false 时 USB 拒绝本次请求（STALL），电脑应先读回参数再决定下一步。
 */
static bool apply_control(const uint8_t *p)
{
    if (word(p) != 0x31445149u || p[16] != 0x7e || word(p+12) != esp_rom_crc32_le(0,p,12)) return false;
    uint32_t id = word(p+4);
    if (id == SDK_DEFAULTS) return word(p+8) == 0 && sc2336_p4_restore() == SC2336_OK;
    return id < SC2336_CONTROL_COUNT &&
           sc2336_p4_set((sc2336_control_t)id, (int32_t)word(p+8)) == SC2336_OK;
}

/**
 * @brief 按电脑的请求，查询当前设置或单个调节项的范围。
 * at 为 0 时按顺序读取 11 项，每项 4 字节，随后写入红、绿、蓝微调值。自动参数可能边读边变。
 * at 为 1～11 时只往前 16 字节依次填最小值、最大值、步长和初始值。
 * 两种回复都在偏移 47 放工频（Hz），偏移 48 放 IQD1 标记，偏移 52 放控制项数。
 * @param at 0 查当前值，1～11 查询第几项的范围。
 * @param p 由调用方清零的应答数据区，至少 56 字节。
 * @return true 表示所需数据全部读到。任一项读取失败，整条查询就失败。
 */
static bool read_controls(uint32_t at, uint8_t *p)
{
    if (at > SC2336_CONTROL_COUNT) return false;
    if (at) {
        /* 查询序号从 1 开始，板端的控制编号从 0 开始。减 1 才能查到同一项。 */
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
    put(p+48,0x31445149u); /* IQD1 尾部魔数 */
    put(p+52,SC2336_CONTROL_COUNT);
    return true;
}

/**
 * @brief USB 回调每次交来一条命令。先检查 USB 服务、升级和试运行状态，再决定能否处理。
 * 修改参数只需反馈成功或失败。查询和快照把结果写入缓冲区，再由 USB 回调发送。
 * @param op 内部命令号，USB 请求号减 0x50 后得到。
 * @param at GET 取 0 或 1～11，KEYS 取页号 0～3，其他命令取 0。
 * @param buf SET 读取 17 字节，ACK 读取 12 字节，SHOT 和 FOCUS 各读取 8 字节。查询写回 96 字节。
 * @return true 表示本次命令已接受或应答已备好。异步操作还需读取后续状态。
 */
bool j15_sdk_query(uint8_t op, uint32_t at, uint8_t *buf)
{
    if (!buf || !j15_live_allowed()) return false;
    if (op == SDK_SET) return at == 0 && apply_control(buf);
    /* 先读完主机写入的参数，再清空查询区。ACK 只确认指定诊断图，普通拍照不经过这里。
     * FOCUS 按标记区分画面增强和镜头测试。SHOT 按标记区分快门模拟和单帧诊断。 */
    if (op == SDK_ACK) return !at && camera_keys_ack(word(buf),word(buf+4),word(buf+8));
    if (op == SDK_FOCUS) return !at && camera_keys_test_focus(word(buf),word(buf+4));
    if (op == SDK_SHOT) return !at && camera_keys_test_shot(word(buf),word(buf+4));
    memset(buf,0,J15_ACK);
    if (op == SDK_GET) {
        if (!read_controls(at,buf+24)) return false;
    } else if (op == SDK_KEYS && at==3) {
        /* KEY4 由视频类维护，传输完成只表示设备已发出静态帧。 */
        uint32_t stats[16];
        camera_uvc_still_status(stats);
        memcpy(buf+24,stats,sizeof(stats));
    } else if (op == SDK_KEYS && at==2) {
        /* KEY3 保留旧版布局。当前可用最近取帧序号和会话号检查预览是否推进。 */
        uint32_t timing[16];
        camera_review_timing(timing);
        memcpy(buf+24,timing,sizeof(timing));
    } else if (op == SDK_KEYS && at==1) {
        /* KEY2 把实体动作、快门通知和诊断图分别计数。64 字节恰好填满偏移 24～87。 */
        sc2336_keys_t keys;
        _Static_assert(sizeof(keys)==64,"KEY2 payload size");
        if (sc2336_p4_keys(&keys)!=SC2336_OK) return false;
        memcpy(buf+24,&keys,sizeof(keys));
    } else if (op == SDK_KEYS && !at) {
        /* KEY1 记录按键电平、诊断票号和图像增强状态。读取时不清除计数。 */
        uint32_t meta[16];
        camera_keys_status(meta);
        /* 仅扩展按键查询的保留字，不占用升级状态、健康字及光学 AF 返回值。 */
        put(buf+20, camera_preview_detail() | ((uint32_t)camera_keys_conflicts()<<16));
        memcpy(buf+24,meta,sizeof(meta));
    } else if (op == SDK_JPEG && !at) {
        /* 这里只返回帧序号、图片字节数、取图票号和整张图的校验值。
         * 预览未开启、最新帧超过半秒或拿不到缓冲区时会失败，电脑需要重新请求快照。 */
        uint32_t meta[4];
        if (!camera_sdk_snapshot(meta)) return false;
        memcpy(buf+24,meta,sizeof(meta));
    } else return false;
    put(buf,0x31554353); /* "SCU1" 应答魔数 */
    put(buf+4,op); put(buf+8,0x32565750); /* "PWV2" 协议版本 */
    put(buf+16,at); put(buf+88,j15_health());
    put(buf+92,esp_rom_crc32_le(0,buf,92)); /* 覆盖前 92 字节的校验 */
    return true;
}
