/**
 * @file  sc2336_p4.c
 * @brief 让板上的业务代码直接调用现有相机服务。接口声明和各字段单位见 sc2336_p4.h。
 *
 * 【新人导读】以板上设置曝光为例。
 *   1) sc2336_p4_set() 先检查相机是否就绪。新固件试运行未确认、升级冻结或拿不到编辑权时返回忙。
 *   2) apply() 检查范围和自动模式，再把设置交给图像处理模块 camera_iq_access()。
 *   3) 交还编辑权。设置成功且保存服务可用时，通知 camera_profile.c 稍后合并保存。
 * 查范围、查保存状态、读温度等操作各有自己的检查条件。读温度和电源直接取已有样本，无需另建采样任务。
 */
#include "sc2336_p4.h"
#include "camera_iq.h"
#include "camera_profile.h"
#ifdef SC2336_NATIVE_UVC
#include "camera_ptz.h"
#include "camera_keys.h"
#include "camera_service.h"
#include "sc2336_vc_status.h"
#endif
#include "chip_temperature.h"
#include "esp_ipa.h"
#include "j15_update.h"
#include "power_log.h"
#include <string.h>

/* J15 参数编号必须与工程原有 IQ 表逐项一致（两套枚举的值必须镜像，编译期把关）。 */
_Static_assert((int)SC2336_CONTROL_COUNT == IQ_COUNT &&
               (int)SC2336_BRIGHTNESS == IQ_LIGHT && (int)SC2336_CONTRAST == IQ_CONTRAST &&
               (int)SC2336_SATURATION == IQ_SAT && (int)SC2336_SHARPNESS == IQ_SHARP &&
               (int)SC2336_WB_K == IQ_WB && (int)SC2336_AUTO_WB == IQ_AWB &&
               (int)SC2336_EXPOSURE == IQ_EXPOSURE && (int)SC2336_AE_MODE == IQ_AE &&
               (int)SC2336_HUE == IQ_HUE && (int)SC2336_GAMMA == IQ_GAMMA &&
               (int)SC2336_GAIN == IQ_GAIN, "SC2336 IQ identifiers changed");

/* UVC 是电脑控制 USB 摄像头的标准协议。表中 iq 是板内控件编号，entity 选功能组，
 * selector 选组内的控件，size 是数据字节数。查询范围时按这几个字段复用 camera_iq.c 的查表逻辑。 */
typedef struct { iq_control_t iq; uint8_t entity, selector, size; } route_t;
/* 例如曝光在功能组 1，控件号 4，占 4 字节。增益也叫 4 号，却在功能组 3，只占 2 字节。 */
static const route_t routes[SC2336_CONTROL_COUNT] = {
    [SC2336_BRIGHTNESS] = {IQ_LIGHT, 3, 2, 2},
    [SC2336_CONTRAST]   = {IQ_CONTRAST, 3, 3, 2},
    [SC2336_SATURATION] = {IQ_SAT, 3, 7, 2},
    [SC2336_SHARPNESS]  = {IQ_SHARP, 3, 8, 2},
    [SC2336_HUE]        = {IQ_HUE, 3, 6, 2},
    [SC2336_GAMMA]      = {IQ_GAMMA, 3, 9, 2},
    [SC2336_WB_K]       = {IQ_WB, 3, 10, 2},
    [SC2336_EXPOSURE]   = {IQ_EXPOSURE, 1, 4, 4},
    [SC2336_GAIN]       = {IQ_GAIN, 3, 4, 2},
    [SC2336_AUTO_WB]    = {IQ_AWB, 3, 11, 1},
    [SC2336_AE_MODE]    = {IQ_AE, 1, 2, 1}
};

/**
 * @brief 把图像控制模块的结果换成板内接口约定的返回码。无法对应的错误统一报告数据异常。
 */
static sc2336_result_t result(int status)
{
    switch (status) {
    case IQ_OK: return SC2336_OK;
    case IQ_BUSY: return SC2336_BUSY;
    case IQ_AUTO: return SC2336_AUTO;
    case IQ_RANGE: return SC2336_RANGE;
    default: return SC2336_INVALID_DATA;
    }
}

/**
 * @brief 查询这个参数手动能设多大、每次能调多少、默认值是多少。
 * 只查规格，不读当前值。这样板内代码查询清晰度范围时，不会被误算成电脑已读回清晰度。
 * @param id  参数编号，见 sc2336_control_t。
 * @param out 接收最小值、最大值、步长和默认值，曝光模式的步长位置存放模式组合。
 * @return 四项都查完才写入 out 并返回 SC2336_OK。编号或指针有误返回 SC2336_ARGUMENT。
 */
sc2336_result_t sc2336_p4_range(sc2336_control_t id, sc2336_range_t *out)
{
    if (!out || (unsigned)id >= SC2336_CONTROL_COUNT) return SC2336_ARGUMENT;
    const route_t *r = &routes[id];
    const uint8_t requests[] = {0x82, 0x83, 0x84, 0x87}; /* GET_MIN/GET_MAX/GET_RES/GET_DEF */
    int32_t values[4];
    for (unsigned i = 0; i < 4; ++i) {
        /* 手动快门最多 331 × 100 微秒，即 33.1 毫秒。低照度下自动曝光可更长，不能照抄成手动上限。 */
        if (id == SC2336_EXPOSURE && requests[i] == 0x83) { values[i]=331; continue; }
        uint8_t data[4] = {0};
        int rc = iq_request(r->entity, r->selector, requests[i], r->size, data);
        if (rc) return result(rc);
        /* USB 低字节在前，逐个拼回整数。亮度和色调允许负值，拼完还要按有符号 16 位解释。 */
        uint32_t raw = 0;
        for (unsigned j = 0; j < r->size; ++j) raw |= (uint32_t)data[j] << (j * 8);
        values[i] = (r->iq == IQ_LIGHT || r->iq == IQ_HUE) ? (int16_t)raw : (int32_t)raw;
    }
    *out = (sc2336_range_t){values[0], values[1], values[2], values[3]};
    return SC2336_OK;
}

/**
 * @brief 按 id 读一项当前设置，成功后从 out 取值。自动曝光、增益和色温可能在两次查询间发生变化。
 * @return 相机未就绪、升级冻结或试运行未确认时返回 SC2336_BUSY，此时不要沿用 out 的旧内容。
 */
sc2336_result_t sc2336_p4_get(sc2336_control_t id, int32_t *out)
{
    if (!out || (unsigned)id >= SC2336_CONTROL_COUNT) return SC2336_ARGUMENT;
    if (!j15_live_allowed()) return SC2336_BUSY;
    return result(camera_iq_access(routes[id].iq, false, out));
}

/**
 * @brief 调用者取得编辑权后，先检查 value 的范围和步长，再检查是否允许手动设置。
 * 自动白平衡接管色温，自动曝光接管快门。直接写增益则由底层尝试锁定快门并切到手动。
 * @param iq IQ 编号；value 待写值
 * @return IQ_OK 表示已应用。越界返回 IQ_RANGE，自动模式阻止修改时返回 IQ_AUTO，其余错误由底层返回。
 */
static int apply(iq_control_t iq, int32_t value)
{
    if (!camera_iq_valid(iq, value)) return IQ_RANGE;
    if (iq == IQ_WB || iq == IQ_EXPOSURE) {
        int32_t mode;
        int rc = camera_iq_access(iq == IQ_WB ? IQ_AWB : IQ_AE, false, &mode);
        if (rc) return rc;
        if (iq == IQ_WB ? mode != 0 : mode != SC2336_MANUAL) return IQ_AUTO;
    }
    return camera_iq_access(iq, true, &value);
}

/**
 * @brief 给 id 对应的参数写入原始值 value。例如手动曝光写 100 表示 10 毫秒。
 * @return SC2336_OK 表示设置已应用。存档是否完成另查 sc2336_p4_profile_flags()。
 */
sc2336_result_t sc2336_p4_set(sc2336_control_t id, int32_t value)
{
    if ((unsigned)id >= SC2336_CONTROL_COUNT) return SC2336_ARGUMENT;
    if (!j15_live_allowed() || !profile_begin_edit()) return SC2336_BUSY;
    /* 从这里开始已经拿到编辑权。无论 apply 成败都要交还，只有成功才标记待保存。 */
    int rc = apply(routes[id].iq, value);
    profile_end_edit(rc == IQ_OK);
    return result(rc);
}

/**
 * @brief 读取红、绿、蓝三个通道的微调档位，成功后才填写 out。自动白平衡开启时保存的微调可能暂时没用上。
 */
sc2336_result_t sc2336_p4_get_rgb(sc2336_rgb_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    if (!j15_live_allowed()) return SC2336_BUSY;
    uint8_t rgb[3];
    int rc = camera_rgb(rgb, false);
    if (rc == IQ_OK) *out = (sc2336_rgb_t){rgb[0], rgb[1], rgb[2]};
    return result(rc);
}

/**
 * @brief 自动白平衡正在调颜色时，只允许把三个通道全设为中性值 50。其他组合返回 IQ_AUTO。
 */
static int apply_rgb(uint8_t rgb[3])
{
    int32_t automatic;
    int rc = camera_iq_access(IQ_AWB, false, &automatic);
    if (rc) return rc;
    if (automatic && (rgb[0] != 50 || rgb[1] != 50 || rgb[2] != 50)) return IQ_AUTO;
    return camera_rgb(rgb, true);
}

/**
 * @brief 一次提交 rgb 中的红、绿、蓝三个值。任一项超过 100 都拒绝整组，成功后才通知保存服务。
 */
sc2336_result_t sc2336_p4_set_rgb(const sc2336_rgb_t *rgb)
{
    if (!rgb) return SC2336_ARGUMENT;
    uint8_t values[] = {rgb->red, rgb->green, rgb->blue};
    if (values[0] > 100 || values[1] > 100 || values[2] > 100) return SC2336_RANGE;
    if (!j15_live_allowed() || !profile_begin_edit()) return SC2336_BUSY;
    int rc = apply_rgb(values);
    profile_end_edit(rc == IQ_OK);
    return result(rc);
}

/**
 * @brief 黑白/彩色切换：饱和度写 0（黑白）或恢复最后非零档（彩色）。
 * @param enabled true=彩色；restore_saturation 指定恢复档（0=用板上记忆值）
 */
sc2336_result_t sc2336_p4_color(bool enabled, int32_t restore_saturation)
{
    if (!enabled || restore_saturation)
        return sc2336_p4_set(SC2336_SATURATION, enabled ? restore_saturation : 0);
    /* 在同一配置锁内取回上次彩色档，避免并发设置被旧档覆盖。 */
    if (!j15_live_allowed() || !profile_begin_edit()) return SC2336_BUSY;
    int rc = apply(IQ_SAT, camera_last_saturation());
    profile_end_edit(rc == IQ_OK);
    return result(rc);
}

/**
 * @brief 通过伽马曲线提亮暗部，快门和逆光测光方式另行设置。
 * @param enabled true 使用 120 档，false 使用调用者给的恢复档。
 * @param restore_gamma 关闭时传原先的伽马值。传 0 或 120 都改用默认 100，本函数不记录旧值。
 */
sc2336_result_t sc2336_p4_shadow(bool enabled, int32_t restore_gamma)
{
    if (!restore_gamma || restore_gamma == SC2336_SHADOW_GAMMA) restore_gamma = camera_iq_default(IQ_GAMMA);
    return sc2336_p4_set(SC2336_GAMMA, enabled ? SC2336_SHADOW_GAMMA : restore_gamma);
}

/**
 * @brief 恢复出厂默认整组：按固定顺序逐项写默认值 + RGB 中性 + 工频逆光 + 低照关 + 取景回中。
 * 口内标准默认锁定白平衡，曝光和增益交回自动控制。后面的步骤失败时，不会撤销前面已经写入的值。
 * @return SC2336_OK 全部成功；其他=失败项（先前生效的值保持）
 */
sc2336_result_t sc2336_p4_restore(void)
{
    const iq_control_t order[] = {IQ_LIGHT, IQ_CONTRAST, IQ_SAT, IQ_SHARP, IQ_HUE, IQ_GAMMA, IQ_AWB, IQ_WB, IQ_AE};
    uint8_t neutral[3] = {50, 50, 50};
    if (!j15_live_allowed() || !profile_begin_edit()) return SC2336_BUSY;
    bool changed = false;
    int rc = IQ_OK;
    for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        if (order[i] == IQ_WB && camera_iq_default(IQ_AWB)) continue; /* 默认 AWB 开就不动色温 */
        rc = apply(order[i], camera_iq_default(order[i]));
        if (rc) break;
        changed = true;
    }
    if (rc == IQ_OK) rc = apply_rgb(neutral);
    if (rc == IQ_OK) rc = camera_meter_apply(CAMERA_METER_DEFAULT);
#ifdef SC2336_NATIVE_UVC
    int32_t priority=0;
    if (rc == IQ_OK) rc=camera_low_light(true,&priority); /* 低照度开关归零 */
    if (rc == IQ_OK && camera_ptz_set(100,0,0,0)!=ESP_OK) rc=IQ_BUSY; /* 取景回全幅居中 */
#endif
    /* 即使中途失败，只要前面有写入成功的项，也要通知保存服务。调用方应重新查询当前设置。 */
    profile_end_edit(changed);
    return result(rc);
}

/**
 * @brief 直接读保存服务提供的标志。先排除错误和待保存，再检查是否有有效存档。
 */
uint32_t sc2336_p4_profile_flags(void)
{
    return profile_flags();
}

/**
 * @brief 读当前防闪烁设置，低两位只存编号。用 hz 表换成 0（关闭）、50 或 60 Hz 后填入 out。
 */
sc2336_result_t sc2336_p4_flicker_hz(uint8_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    static const uint8_t hz[]={0,50,60};
    uint8_t code=camera_meter_read()&3;
    if (code>=3) return SC2336_INVALID_DATA;
    *out=hz[code];
    return SC2336_OK;
}

/**
 * @brief 只核对当前防闪烁设置。即使返回 OTHER_FIRMWARE，也只能说明该值和预期不同。
 * @param hz 期望 0/50/60
 * @return SC2336_OK 一致；SC2336_OTHER_FIRMWARE 不一致
 */
sc2336_result_t sc2336_p4_check_flicker(uint32_t hz)
{
    if (hz != 0 && hz != 50 && hz != 60) return SC2336_RANGE;
    uint8_t actual;
    sc2336_result_t rc = sc2336_p4_flicker_hz(&actual);
    if (rc != SC2336_OK) return rc;
    return actual == hz ? SC2336_OK : SC2336_OTHER_FIRMWARE;
}

/**
 * @brief 从 chip_temperature 提供的 32 位数据中取出 P4 芯片温度和采样状态。
 * 采样服务已处理并发和过期。只解码当前字，遇到非法状态或越界载荷不输出温度。
 * @param out 出参
 * @return SC2336_OK 状态可读（数值有效性看 out->state）
 */
sc2336_result_t sc2336_p4_temperature(sc2336_temperature_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    *out = (sc2336_temperature_t){0};
    if (!j15_live_allowed()) return SC2336_BUSY;
    uint32_t word = chip_temperature_health();
    if ((word >> 28) != 0xa) return SC2336_INVALID_DATA; /* 标记位不对=坏数据 */
    /* 取出第 24～27 位的采样状态和第 12～23 位的温度。只有 VALID 状态才允许使用数值。 */
    unsigned code = (word >> 24) & 15;
    int value = (word >> 12) & 4095;
    if (value & 2048) value -= 4096; /* 12 位补码还原 */
    if (code < SC2336_TEMP_VALID || code > SC2336_TEMP_OUTSIDE) return SC2336_INVALID_DATA;
    if (code == SC2336_TEMP_VALID) {
        if (value < 0 || value > 1000) return SC2336_INVALID_DATA; /* 0~100.0°C */
        out->tenths_c = (int16_t)value;
    }
    out->state = (sc2336_temperature_state_t)code;
    return SC2336_OK;
}

/**
 * @brief 从 power_read 提供的 16 个整数中整理出检测板的读数。
 * 先检查格式和状态，再分别处理历史记录和实时样本。只有历史记录才有极值和样本数。
 * @param seq 0=实时；非零=历史序号；out 出参
 * @return SC2336_OK 状态可读；SC2336_INVALID_DATA 字段非法
 */
sc2336_result_t sc2336_p4_power(uint32_t seq, sc2336_power_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    memset(out, 0, sizeof(*out));
    if (!j15_live_allowed()) return SC2336_BUSY;
    uint32_t f[16];
    power_read(seq, f);
    if (f[0] != POWER_MAGIC || f[1] > POWER_VOLTAGE_FAULT || f[4] > POWER_SLOTS) return SC2336_INVALID_DATA;
    out->state = (sc2336_power_state_t)f[1];
    out->flags = f[2];
    out->newest = f[3];
    out->count = f[4];
    if (!seq) out->age_ms = f[15];
    /* 缺板、过期等状态也能正常读出。此时两个有效标志都为 false，直接返回状态即可。 */
    if (f[1] != POWER_OK && f[1] != POWER_VOLTAGE && f[1] != POWER_VOLTAGE_FAULT) return SC2336_OK;
    if (f[5] != seq || f[9] < 3500 || f[9] > 5700 || (f[1] == POWER_OK && f[10] > 3000))
        return SC2336_INVALID_DATA;
    if (seq) {
        /* 历史记录的测量值和样本数只占 16 位。先检查能否装下，防止截断后看起来像正常值。 */
        for (unsigned i = 9; i <= 15; ++i) if (f[i] > UINT16_MAX) return SC2336_INVALID_DATA;
        power_record_t row = {
            .seq = seq, .session = f[6], .start_ms = f[7], .end_ms = f[8], .mv = f[9], .ma = f[10],
            .min_mv = f[11], .max_mv = f[12], .min_ma = f[13], .max_ma = f[14], .samples = f[15]
        };
        if (!power_valid(&row) || (f[1] != POWER_OK && row.ma != NO_CURRENT)) return SC2336_INVALID_DATA;
        out->samples = row.samples;
        out->min_mv = row.min_mv;
        out->max_mv = row.max_mv;
        if (f[1] == POWER_OK) {
            out->min_ma = row.min_ma;
            out->max_ma = row.max_ma;
        }
    } else if (f[15] > 1500) {
        out->state = SC2336_POWER_STALE; /* 实时数据超 1.5 秒 */
        return SC2336_OK;
    }
    out->seq = seq;
    out->session = f[6];
    out->start_ms = f[7];
    out->end_ms = f[8];
    /* 电压和电流分开判断。即便电流通道异常，已经核实的电压仍然可用。 */
    out->voltage_valid = true;
    out->mv = f[9];
    if (f[1] == POWER_OK) {
        out->current_valid = true;
        out->ma = f[10];
    }
    return SC2336_OK;
}

#ifdef SC2336_NATIVE_UVC
/**
 * @brief 汇总按键动作、快门通知与台架诊断状态，供板内调用和 J15 的 KEY2 查询共用。
 * @param[out] out 调用方分配的状态结构体。模块之间分别加锁，计数可能跨过一次新事件。
 * @return SC2336_OK 表示已读完各组状态。参数错误或处于维护状态时保留原输出。
 */
sc2336_result_t sc2336_p4_keys(sc2336_keys_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    if (!j15_live_allowed()) return SC2336_BUSY;
    uint32_t q[4], keys[16], sent, lost;
    /* q 只统计诊断图。实体短按次数取自 KEY1 的第 3 号字段，F3 不增加这个计数。
     * 若需核实静态帧已经传完，还要读 KEY4。电脑是否保存文件由上位机确认。 */
    camera_keys_queue(q);
    camera_keys_status(keys);
    camera_uvc_shutter_counts(&sent,&lost);
    *out = (sc2336_keys_t){
        .tag = 0x3259454b, .capacity=q[0], .queued=q[1], .captured=q[2], .overflow=q[3],
        .shutter_sent=sent, .shutter_lost=lost,
        /* 保留原 KEY2 布局，旧定格字段由结构体初始化清零。 */
        .switch_count=keys[2], .photo_requests=keys[3], .hold_count=keys[14], .flags=keys[1]
    };
    return SC2336_OK;
}
#endif
