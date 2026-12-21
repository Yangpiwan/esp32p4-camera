/* Function EV + SC2336 的板内调用接口。调用者提供输出缓冲，返回后可复用。
 * 相机主工程负责启动和保存。普通任务或既有 TinyUSB 设备任务均可调用。
 * 禁止在 ISR 或已持有 profile、ISP 锁时调用。控制可能等待锁，不要在回调中等待 NVS 提交。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SC2336_OK, SC2336_BUSY, SC2336_AUTO, SC2336_RANGE, SC2336_ARGUMENT,
    SC2336_OTHER_FIRMWARE, SC2336_INVALID_DATA
} sc2336_result_t;

/* 使用相机原始值，非经典版 0～100 滑块。曝光单位 100 µs，色调单位 0.01°，增益为菜单序号。 */
typedef enum {
    SC2336_BRIGHTNESS, SC2336_CONTRAST, SC2336_SATURATION, SC2336_SHARPNESS,
    SC2336_WB_K, SC2336_AUTO_WB, SC2336_EXPOSURE, SC2336_AE_MODE,
    SC2336_HUE, SC2336_GAMMA, SC2336_GAIN, SC2336_CONTROL_COUNT
} sc2336_control_t;
enum { SC2336_MANUAL = 1, SC2336_AUTO_EXPOSURE = 8, SC2336_SHADOW_GAMMA = 120 };
typedef struct {
    int32_t minimum, maximum, resolution, initial; /* AE 的 resolution 是模式位图 9，仅允许 1 或 8。 */
} sc2336_range_t;
typedef struct { uint8_t red, green, blue; } sc2336_rgb_t;

/* 查询范围和默认值不访问设备。读当前值会返回自动曝光、自动色温和增益的实际驱动读值。 */
sc2336_result_t sc2336_p4_range(sc2336_control_t id, sc2336_range_t *out);
sc2336_result_t sc2336_p4_get(sc2336_control_t id, int32_t *out);
sc2336_result_t sc2336_p4_set(sc2336_control_t id, int32_t value);
sc2336_result_t sc2336_p4_get_rgb(sc2336_rgb_t *out);
sc2336_result_t sc2336_p4_set_rgb(const sc2336_rgb_t *rgb); /* 0～100，中点 50。自动白平衡只接受全 50。 */

/* 颜色和逆光分别使用饱和度和伽马。传 0 恢复板上最后非零饱和度或默认伽马。 */
sc2336_result_t sc2336_p4_color(bool enabled, int32_t restore_saturation);
sc2336_result_t sc2336_p4_shadow(bool enabled, int32_t restore_gamma);
sc2336_result_t sc2336_p4_restore(void); /* 逐项写入，失败即停，先前生效的值仍按原规则保存。 */
enum {
    SC2336_PROFILE_PRESENT = 4, SC2336_PROFILE_DIRTY = 8, SC2336_PROFILE_ERROR = 16,
    SC2336_PROFILE_LOADED = 32, SC2336_PROFILE_STORED = 64
};
uint32_t sc2336_p4_profile_flags(void); /* SET 成功仅表示已应用。脏位和错误位优先于历史提交位。 */
sc2336_result_t sc2336_p4_flicker_hz(uint8_t *out); /* 实际工频，0 关闭，50 或 60 Hz，仅自动曝光使用。 */
sc2336_result_t sc2336_p4_check_flicker(uint32_t hz); /* 不切换镜像，不改写设备。 */

typedef enum {
    SC2336_TEMP_UNSUPPORTED, SC2336_TEMP_VALID, SC2336_TEMP_ERROR,
    SC2336_TEMP_STALE, SC2336_TEMP_STARTING, SC2336_TEMP_OUTSIDE
} sc2336_temperature_state_t;
typedef struct {
    sc2336_temperature_state_t state;
    int16_t tenths_c; /* 仅 VALID 有效，0～1000 对应 P4 片内 0.0～100.0 °C。 */
} sc2336_temperature_t;

typedef enum {
    SC2336_POWER_STARTING, SC2336_POWER_UNPLUGGED, SC2336_POWER_OK,
    SC2336_POWER_ADC_ERROR, SC2336_POWER_RANGE, SC2336_POWER_STALE, SC2336_POWER_MISSING,
    SC2336_POWER_VOLTAGE, SC2336_POWER_VOLTAGE_FAULT
} sc2336_power_state_t;
enum { SC2336_ADC_READY = 1, SC2336_POWER_SAVE_ERROR = 2, SC2336_POWER_BAD_RECORD = 4 };
typedef struct {
    sc2336_power_state_t state;
    uint32_t flags, newest, count;
    uint32_t seq, session, start_ms, end_ms; /* 毫秒均相对当次启动，非日历时间。 */
    uint32_t age_ms, samples; /* 实时用 age_ms，历史用 samples、最小和最大值。 */
    bool voltage_valid, current_valid;
    uint16_t mv, ma, min_mv, max_mv, min_ma, max_ma;
} sc2336_power_t;

/* OK 表示读到状态，数值是否有效另查 state 或有效位。缺板、超时、失败不保留旧值。 */
sc2336_result_t sc2336_p4_temperature(sc2336_temperature_t *out);
sc2336_result_t sc2336_p4_power(uint32_t seq, sc2336_power_t *out); /* 0 为实时，非零为已提交历史。 */

#ifdef __cplusplus
}
#endif
