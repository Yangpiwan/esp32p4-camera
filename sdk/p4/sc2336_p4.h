/**
 * @file  sc2336_p4.h
 * @brief 板内 C 接口，供运行在 ESP32-P4 上的业务代码调图像、查按键、温度和电源。
 *
 * 【新人导读】先看 examples/board_controls.c 的手动曝光示例。查允许值用 range，
 * 写设置用 set，想知道现在的值再用 get。参数写成功后，保存服务还要另行处理。
 * 这些函数和电脑的 USB 摄像头（UVC）控件共用相机的图像处理和保存服务。
 *   1) 由调用者提供输出变量。函数返回后，模块不会继续使用这些变量的地址。
 *   2) 在普通任务或已有的 TinyUSB 设备任务中调用。部分操作要等待其他任务或驱动。
 *   3) 禁止在中断处理函数或已持有参数编辑锁、图像处理锁时调用，否则可能阻塞或重复等锁。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 统一返回码：OK 成功；BUSY 正被占用；AUTO 自动模式接管拒绝手写；
 * RANGE 越界；ARGUMENT 参数错；OTHER_FIRMWARE 当前防闪烁设置与预期不符；INVALID_DATA 数据非法。
 */
typedef enum {
    SC2336_OK, SC2336_BUSY, SC2336_AUTO, SC2336_RANGE, SC2336_ARGUMENT,
    SC2336_OTHER_FIRMWARE, SC2336_INVALID_DATA
} sc2336_result_t;

/**
 * @brief KEY2 按键状态页，16 个小端 32 位字。字段顺序与电脑读取的协议一致。
 * 物理按键计数从本次启动开始，通知计数随 USB 会话重置。跨会话不能直接相减。
 */
typedef struct {
    /* tag 为 KEY2。后四项是台架 SHOT 的容量、待确认数、完成数和保留零。 */
    uint32_t tag, capacity, queued, captured, overflow;
    uint32_t shutter_sent, shutter_lost; /* 硬件快门通知发送完成和丢弃次数，包含 UVCT 模拟。 */
    /* 旧版的定格与恢复信息。从 1.9.11 起这五项保留为 0，静态图由电脑显示。 */
    uint32_t review_resumes, frozen, review_sequence, review_copies, review_available;
    uint32_t switch_count, photo_requests, hold_count, flags; /* SW1 切换请求数、SW2 短按数、长按数和 KEY1 标志。 */
} sc2336_keys_t;

/**
 * @brief 从板上读取一次按键、诊断图和 UVC 通知的状态，不触发拍照。
 * @param[out] out 由调用方提供的结构体，仅成功时有效。
 * @return SC2336_OK 表示已填入状态，空指针返回 SC2336_ARGUMENT，维护期间返回 SC2336_BUSY。
 */
sc2336_result_t sc2336_p4_keys(sc2336_keys_t *out);

/* 传相机的原始值。亮度、对比度、饱和度和清晰度用各自的档位，范围可向 sc2336_p4_range 查询。
 * 白平衡色温用开尔文（K），曝光每单位 100 微秒，色调每单位 0.01°，伽马 100 保留原曲线。
 * 增益 0～192 是菜单下标。11 个参数编号和 main/camera_iq.h 保持一致，最后的 COUNT 只表示项数。 */
typedef enum {
    SC2336_BRIGHTNESS, SC2336_CONTRAST, SC2336_SATURATION, SC2336_SHARPNESS,
    SC2336_WB_K, SC2336_AUTO_WB, SC2336_EXPOSURE, SC2336_AE_MODE,
    SC2336_HUE, SC2336_GAMMA, SC2336_GAIN, SC2336_CONTROL_COUNT
} sc2336_control_t;
/* AE 模式取值：MANUAL=1 手动，AUTO_EXPOSURE=8 固定光圈自动；SHADOW_GAMMA=120 低照伽马档 */
enum { SC2336_MANUAL = 1, SC2336_AUTO_EXPOSURE = 8, SC2336_SHADOW_GAMMA = 120 };

/**
 * @brief 依次为最小值、最大值、步长和出厂值。自动曝光（AE）模式的第三项含义特殊。
 */
typedef struct {
    int32_t minimum, maximum, resolution, initial; /* AE 的 resolution 是模式位图 9，仅允许 1 或 8。 */
} sc2336_range_t;
/**
 * @brief RGB 三通道微调（各 0~100，50 为中性）。
 */
typedef struct { uint8_t red, green, blue; } sc2336_rgb_t;

/* id 传上面的控件编号。先检查返回值为 SC2336_OK，再使用 out 指向的结果。
 * 自动曝光时，直接用板内 set 写增益会锁住快门并转手动，包括写入 0 档。
 * 电脑走原生 UVC 属性页时有单独处理，自动曝光下只写增益 0 会保留自动模式。 */
sc2336_result_t sc2336_p4_range(sc2336_control_t id, sc2336_range_t *out); /* 范围表（不碰硬件） */
sc2336_result_t sc2336_p4_get(sc2336_control_t id, int32_t *out);          /* 自动模式下的曝光、增益和色温随画面变化 */
sc2336_result_t sc2336_p4_set(sc2336_control_t id, int32_t value);         /* 写值（自动模式可能拒绝） */
sc2336_result_t sc2336_p4_get_rgb(sc2336_rgb_t *out);                      /* 读 RGB 微调 */
sc2336_result_t sc2336_p4_set_rgb(const sc2336_rgb_t *rgb); /* 0～100，中点 50。自动白平衡只接受全 50。 */

/* color 的 enabled 表示是否显示彩色。切回彩色时，第二个参数传 0 就用上次的彩色档。
 * shadow 只调伽马曲线。enabled 为 true 时提亮暗部，关闭时第二个参数传 0 或 120 都恢复默认 100。
 * 需要调整逆光测光或允许暗处延长快门时，请看 camera_iq.c 和 camera_low_light.inc 对应的独立控制。 */
sc2336_result_t sc2336_p4_color(bool enabled, int32_t restore_saturation); /* 黑白/彩色切换（饱和度 0/恢复） */
sc2336_result_t sc2336_p4_shadow(bool enabled, int32_t restore_gamma);     /* 低照提亮切换（伽马 120/恢复） */
sc2336_result_t sc2336_p4_restore(void); /* 恢复出厂默认整组。逐项写入，失败即停，先前生效的值仍按原规则保存。 */

/* 可以同时有多个标志，用按位与（&）逐个检查。PRESENT 表示开始过初始化，LOADED 表示启动时读回过设置。
 * DIRTY 表示还有修改待保存，ERROR 表示出现过错误。只有两者都没有，再看 STORED 才能判断存档是否就绪。 */
enum {
    SC2336_PROFILE_PRESENT = 4, SC2336_PROFILE_DIRTY = 8, SC2336_PROFILE_ERROR = 16,
    SC2336_PROFILE_LOADED = 32, SC2336_PROFILE_STORED = 64
};
uint32_t sc2336_p4_profile_flags(void); /* SET 成功仅表示已应用。脏位和错误位优先于历史提交位。 */
sc2336_result_t sc2336_p4_flicker_hz(uint8_t *out); /* 实际工频，0 关闭，50 或 60 Hz，仅自动曝光使用。 */
sc2336_result_t sc2336_p4_check_flicker(uint32_t hz); /* 只核对当前防闪烁设置是否等于 hz，不能据此确定固件版本。 */

/**
 * @brief 温度状态码：UNSUPPORTED 不支持；VALID 有效；ERROR 驱动错；STALE 过期；STARTING 未就绪；OUTSIDE 超量程。
 */
typedef enum {
    SC2336_TEMP_UNSUPPORTED, SC2336_TEMP_VALID, SC2336_TEMP_ERROR,
    SC2336_TEMP_STALE, SC2336_TEMP_STARTING, SC2336_TEMP_OUTSIDE
} sc2336_temperature_state_t;
/**
 * @brief 温度读数。
 */
typedef struct {
    sc2336_temperature_state_t state; /* 先判断状态。没有有效样本时不能把默认的 0 显示成 0°C。 */
    int16_t tenths_c; /* 仅 VALID 有效，0～1000 对应 P4 片内 0.0～100.0 °C。 */
} sc2336_temperature_t;

/**
 * @brief 外接电源检测板的测量状态，编号与 power_log.h 一致。
 * STARTING 准备中，UNPLUGGED 未接板，OK 电压电流均有效，ADC_ERROR 采样失败，RANGE 超限。
 * STALE 实时数据过期，MISSING 找不到历史记录，VOLTAGE 仅测电压，VOLTAGE_FAULT 电流通道异常。
 */
typedef enum {
    SC2336_POWER_STARTING, SC2336_POWER_UNPLUGGED, SC2336_POWER_OK,
    SC2336_POWER_ADC_ERROR, SC2336_POWER_RANGE, SC2336_POWER_STALE, SC2336_POWER_MISSING,
    SC2336_POWER_VOLTAGE, SC2336_POWER_VOLTAGE_FAULT
} sc2336_power_state_t;
/* 三个标志依次表示采样电路已就绪、历史记录保存失败、发现损坏的记录。 */
enum { SC2336_ADC_READY = 1, SC2336_POWER_SAVE_ERROR = 2, SC2336_POWER_BAD_RECORD = 4 };
/**
 * @brief 电源读数：实时(seq=0)或历史记录(seq≠0)。
 */
typedef struct {
    sc2336_power_state_t state; /* 本次查询状态，含缺板、过期等情况。 */
    uint32_t flags, newest, count;      /* 诊断位；最新序号；历史条数 */
    uint32_t seq, session, start_ms, end_ms; /* 记录序号、开机批次、起止时刻。时间从当次上电起算，单位毫秒。 */
    uint32_t age_ms, samples;           /* 实时用 age_ms，历史用 samples、最小和最大值。 */
    bool voltage_valid, current_valid; /* 分别决定能否显示电压和电流。 */
    uint16_t mv, ma, min_mv, max_mv, min_ma, max_ma; /* 实时值或历史均值，随后为历史极值。电压用毫伏，电流用毫安。 */
} sc2336_power_t;

/* 先确认返回 SC2336_OK，再看 state 或各项有效标志。缺板和超时也能返回状态，不能继续显示旧读数。 */
sc2336_result_t sc2336_p4_temperature(sc2336_temperature_t *out);      /* 读 P4 片内温度 */
sc2336_result_t sc2336_p4_power(uint32_t seq, sc2336_power_t *out); /* 0 为实时，非零为已提交历史。 */

#ifdef __cplusplus
}
#endif
