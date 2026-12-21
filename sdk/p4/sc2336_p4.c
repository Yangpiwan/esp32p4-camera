/* 将板内调用交给已有 ISP、参数保存和遥测服务。仅使用局部缓冲，不另起任务或缓存。
 * 用户请求先检查 J15 运行状态，写入与 USB、升级共用 profile 锁和原有参数检查。 */
#include "sc2336_p4.h"
#include "camera_iq.h"
#include "camera_profile.h"
#ifdef SC2336_NATIVE_UVC
#include "camera_ptz.h"
#endif
#include "chip_temperature.h"
#include "esp_ipa.h"
#include "j15_update.h"
#include "power_log.h"
#include <string.h>

/* J15 参数编号必须与工程原有 IQ 表逐项一致。 */
_Static_assert((int)SC2336_CONTROL_COUNT == IQ_COUNT &&
               (int)SC2336_BRIGHTNESS == IQ_LIGHT && (int)SC2336_CONTRAST == IQ_CONTRAST &&
               (int)SC2336_SATURATION == IQ_SAT && (int)SC2336_SHARPNESS == IQ_SHARP &&
               (int)SC2336_WB_K == IQ_WB && (int)SC2336_AUTO_WB == IQ_AWB &&
               (int)SC2336_EXPOSURE == IQ_EXPOSURE && (int)SC2336_AE_MODE == IQ_AE &&
               (int)SC2336_HUE == IQ_HUE && (int)SC2336_GAMMA == IQ_GAMMA &&
               (int)SC2336_GAIN == IQ_GAIN, "SC2336 IQ identifiers changed");

/* 这里只映射 UVC 地址。参数范围和默认值始终由 camera_iq.c 的原表提供。 */
typedef struct { iq_control_t iq; uint8_t entity, selector, size; } route_t;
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

/* 只查询固定描述。特意避开 GET_CUR，不把板内读锐度计入 J15 的主机试运行凭证。 */
sc2336_result_t sc2336_p4_range(sc2336_control_t id, sc2336_range_t *out)
{
    if (!out || (unsigned)id >= SC2336_CONTROL_COUNT) return SC2336_ARGUMENT;
    const route_t *r = &routes[id];
    const uint8_t requests[] = {0x82, 0x83, 0x84, 0x87};
    int32_t values[4];
    for (unsigned i = 0; i < 4; ++i) {
        /* SDK 的范围只描述可手动设置的档位。低照自动读数可高于这个上限。 */
        if (id == SC2336_EXPOSURE && requests[i] == 0x83) { values[i]=331; continue; }
        uint8_t data[4] = {0};
        int rc = iq_request(r->entity, r->selector, requests[i], r->size, data);
        if (rc) return result(rc);
        uint32_t raw = 0;
        for (unsigned j = 0; j < r->size; ++j) raw |= (uint32_t)data[j] << (j * 8);
        values[i] = (r->iq == IQ_LIGHT || r->iq == IQ_HUE) ? (int16_t)raw : (int32_t)raw;
    }
    *out = (sc2336_range_t){values[0], values[1], values[2], values[3]};
    return SC2336_OK;
}

sc2336_result_t sc2336_p4_get(sc2336_control_t id, int32_t *out)
{
    if (!out || (unsigned)id >= SC2336_CONTROL_COUNT) return SC2336_ARGUMENT;
    if (!j15_live_allowed()) return SC2336_BUSY;
    return result(camera_iq_access(routes[id].iq, false, out));
}

/* 调用者持有 profile 锁。增益写入切到手动，自动模式禁止改快门和色温，不能因提前截断而接受越界值。 */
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

sc2336_result_t sc2336_p4_set(sc2336_control_t id, int32_t value)
{
    if ((unsigned)id >= SC2336_CONTROL_COUNT) return SC2336_ARGUMENT;
    if (!j15_live_allowed() || !profile_begin_edit()) return SC2336_BUSY;
    int rc = apply(routes[id].iq, value);
    profile_end_edit(rc == IQ_OK);
    return result(rc);
}

sc2336_result_t sc2336_p4_get_rgb(sc2336_rgb_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    if (!j15_live_allowed()) return SC2336_BUSY;
    uint8_t rgb[3];
    int rc = camera_rgb(rgb, false);
    if (rc == IQ_OK) *out = (sc2336_rgb_t){rgb[0], rgb[1], rgb[2]};
    return result(rc);
}

/* 按照 J15 的 RGB 规则，自动白平衡允许清除旧微调，不允许写入新偏色。 */
static int apply_rgb(uint8_t rgb[3])
{
    int32_t automatic;
    int rc = camera_iq_access(IQ_AWB, false, &automatic);
    if (rc) return rc;
    if (automatic && (rgb[0] != 50 || rgb[1] != 50 || rgb[2] != 50)) return IQ_AUTO;
    return camera_rgb(rgb, true);
}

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

sc2336_result_t sc2336_p4_shadow(bool enabled, int32_t restore_gamma)
{
    if (!restore_gamma || restore_gamma == SC2336_SHADOW_GAMMA) restore_gamma = camera_iq_default(IQ_GAMMA);
    return sc2336_p4_set(SC2336_GAMMA, enabled ? SC2336_SHADOW_GAMMA : restore_gamma);
}

/* 口内标准默认锁定白平衡，曝光与增益归自动控制。一次编辑批次，非硬件原子事务。 */
sc2336_result_t sc2336_p4_restore(void)
{
    const iq_control_t order[] = {IQ_LIGHT, IQ_CONTRAST, IQ_SAT, IQ_SHARP, IQ_HUE, IQ_GAMMA, IQ_AWB, IQ_WB, IQ_AE};
    uint8_t neutral[3] = {50, 50, 50};
    if (!j15_live_allowed() || !profile_begin_edit()) return SC2336_BUSY;
    bool changed = false;
    int rc = IQ_OK;
    for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        if (order[i] == IQ_WB && camera_iq_default(IQ_AWB)) continue;
        rc = apply(order[i], camera_iq_default(order[i]));
        if (rc) break;
        changed = true;
    }
    if (rc == IQ_OK) rc = apply_rgb(neutral);
    if (rc == IQ_OK) rc = camera_meter_apply(CAMERA_METER_DEFAULT);
#ifdef SC2336_NATIVE_UVC
    int32_t priority=0;
    if (rc == IQ_OK) rc=camera_low_light(true,&priority);
    if (rc == IQ_OK && camera_ptz_set(100,0,0,0)!=ESP_OK) rc=IQ_BUSY;
#endif
    profile_end_edit(changed);
    return result(rc);
}

uint32_t sc2336_p4_profile_flags(void)
{
    return profile_flags();
}

sc2336_result_t sc2336_p4_flicker_hz(uint8_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    static const uint8_t hz[]={0,50,60};
    uint8_t code=camera_meter_read()&3;
    if (code>=3) return SC2336_INVALID_DATA;
    *out=hz[code];
    return SC2336_OK;
}

sc2336_result_t sc2336_p4_check_flicker(uint32_t hz)
{
    if (hz != 0 && hz != 50 && hz != 60) return SC2336_RANGE;
    uint8_t actual;
    sc2336_result_t rc = sc2336_p4_flicker_hz(&actual);
    if (rc != SC2336_OK) return rc;
    return actual == hz ? SC2336_OK : SC2336_OTHER_FIRMWARE;
}

/* 采样服务已处理并发和过期。只解码当前字，遇到非法状态或越界载荷不输出温度。 */
sc2336_result_t sc2336_p4_temperature(sc2336_temperature_t *out)
{
    if (!out) return SC2336_ARGUMENT;
    *out = (sc2336_temperature_t){0};
    if (!j15_live_allowed()) return SC2336_BUSY;
    uint32_t word = chip_temperature_health();
    if ((word >> 28) != 0xa) return SC2336_INVALID_DATA;
    unsigned code = (word >> 24) & 15;
    int value = (word >> 12) & 4095;
    if (value & 2048) value -= 4096;
    if (code < SC2336_TEMP_VALID || code > SC2336_TEMP_OUTSIDE) return SC2336_INVALID_DATA;
    if (code == SC2336_TEMP_VALID) {
        if (value < 0 || value > 1000) return SC2336_INVALID_DATA;
        out->tenths_c = (int16_t)value;
    }
    out->state = (sc2336_temperature_state_t)code;
    return SC2336_OK;
}

/* 不采 ADC、不写 NVS。记录的极值与样本数仅在查询非零序号时存在。 */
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
    if (f[1] != POWER_OK && f[1] != POWER_VOLTAGE && f[1] != POWER_VOLTAGE_FAULT) return SC2336_OK;
    if (f[5] != seq || f[9] < 3500 || f[9] > 5700 || (f[1] == POWER_OK && f[10] > 3000))
        return SC2336_INVALID_DATA;
    if (seq) {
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
        out->state = SC2336_POWER_STALE;
        return SC2336_OK;
    }
    out->seq = seq;
    out->session = f[6];
    out->start_ms = f[7];
    out->end_ms = f[8];
    out->voltage_valid = true;
    out->mv = f[9];
    if (f[1] == POWER_OK) {
        out->current_valid = true;
        out->ma = f[10];
    }
    return SC2336_OK;
}
