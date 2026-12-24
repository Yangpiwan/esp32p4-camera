/**
 * @file  camera_keys.c
 * @brief 识别微雪转接板上的按键，处理灯控和 USB 快门，长按仅计数。
 *
 * 【新人导读】先读 scan_keys()，再看 scan_action() 如何区分短按、长按和双键冲突。
 * SW2 短按只发快门通知，后续与电脑 F3 共用 UVC 静态图通道，主预览继续。
 * camera_shot.c 里的 SHOT 诊断只响应专门的电脑命令，普通拍照不会在板端另存一张图。
 */
#include "camera_keys.h"
#include "camera_af.h"
#include "camera_profile.h"
#include "camera_iq.h"
#include "camera_shot_private.h"
#include "keys_board.h"
#include "sc2336_vc_status.h"
#include "j15_update.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum {
    POLL_MS = 10,             /* 按键任务每次扫描后等待 10 毫秒。 */
    STABLE_SAMPLES = 4,       /* 连续 4 次相同才确认，滤掉接触瞬间的抖动。 */
    LONG_PRESS_US = 800000,   /* 从确认按下起算，满 0.8 秒仅计数。单位为微秒。 */
};
/* 四字节命令按 J15 的低字节在前格式编码，数值需与电脑工具一致。 */
enum {
    REQUEST_CLARITY = 0x52414c43u,  /* CLAR */
    REQUEST_FOCUS   = 0x53434f46u,  /* FOCS */
    REQUEST_SHUTTER = 0x54435655u,  /* UVCT */
    REQUEST_DIAGNOSTIC = 0x544f4853u /* SHOT */
};

enum { SW1_BIT = 1u, SW2_BIT = 2u, BOTH_KEYS = SW1_BIT | SW2_BIT };
typedef enum { KEY_NONE, KEY_LAMP, KEY_PHOTO, KEY_HOLD } key_action_t;
typedef struct {
    unsigned candidate, samples, down; /* 连续相同的原始组合、采样数、报告给 PC 的稳定组合 */
    unsigned seen;                    /* 本轮稳定按下过的键。两路都确认后禁止动作。 */
    uint8_t low_samples[2];            /* 分开消抖，防止另一根线的单次毛刺作废整次长按。 */
    bool active;                     /* 已记录这一次按下的起点，等候长按或松手。 */
    bool blocked;                    /* 启动、维护结束或已触发长按后，要先等两键松开。 */
    int64_t start_us;                 /* 单键稳定按下的时刻，单位为微秒 */
} key_scan_t;
portMUX_TYPE camera_keys_guard = portMUX_INITIALIZER_UNLOCKED;
static struct {
    /* lamps 统计 SW1 的切换请求，GPIO 写失败也计入。lamp 只在写成功后更新。
     * shutters 记录识别到的短按，电脑收图需另查。holds 只计长按次数，不切换增强。 */
    uint32_t boot, lamps, shutters, holds;
    uint8_t down, conflicts;
    bool enabled, lamp;
    bool clarity_pending, clarity_busy, clarity_failed;
    uint8_t clarity_count; /* KEY1 顶字节。每次处理结束后递增，含失败，模 256。 */
} keys;

/**
 * @brief 从连续采样中认出一次有效操作。抖动期间先等待，不急着发命令。
 * @param[in,out] scan 本轮按压的历史，两键稳定松开才重新开始。
 * @param raw 当前采样，位 0 表示 SW1，位 1 表示 SW2，置位表示按下。
 * @param now 当前时刻，单位为上电后的微秒。
 * @return 本次要执行的动作。消抖中、发生冲突或已处理长按时返回 KEY_NONE。
 */
static key_action_t scan_action(key_scan_t *scan, unsigned raw, int64_t now)
{
    /* 每路单独记连续按下次数。某个键短暂跳低不足四次，不会破坏另一键的长按。 */
    for (unsigned i = 0; i < 2; ++i) {
        unsigned bit = 1u << i;
        if (!(raw & bit)) {
            scan->low_samples[i] = 0;
        } else if (scan->low_samples[i] < STABLE_SAMPLES) {
            ++scan->low_samples[i];
            if (scan->low_samples[i] == STABLE_SAMPLES) {
                scan->seen |= bit;
            }
        }
    }
    /* 再检查两路的组合。组合一变就重新累计，稳定后才判断按键动作。
     * 连续四次都松开才结束这一轮。两次短按之间松手太快，会被判断为一次按压。 */
    if (raw != scan->candidate) {
        scan->candidate = raw;
        scan->samples = 0;
    }
    if (scan->samples < STABLE_SAMPLES) {
        ++scan->samples;
        if (scan->samples < STABLE_SAMPLES) return KEY_NONE;
    }
    scan->down = raw; /* 作废的双键也如实报告，便于排查接线。 */
    if (raw != 0) {
        if (scan->blocked || scan->seen == BOTH_KEYS) return KEY_NONE;
        if (!scan->active) {
            scan->active = true;
            scan->start_us = now;
        }
        /* 从按下被确认的时刻开始计时。满 800 毫秒只记录长按，松手不再补拍。 */
        if (raw == SW2_BIT && now - scan->start_us >= LONG_PRESS_US) {
            /* 长按已经计数，直到两键松开，余下按压不再触发拍照或灯控。 */
            scan->blocked = true;
            return KEY_HOLD;
        }
        return KEY_NONE;
    }

    /* 到这里两键已稳定松开。用 seen 判断整轮，防止双键先后松开时误认成单键。
     * 松开也需要消抖。如果此时才满 0.8 秒，按长按处理，不能再拍一张。 */
    key_action_t action = KEY_NONE;
    if (scan->active && !scan->blocked) {
        if (scan->seen == SW1_BIT) {
            action = KEY_LAMP;
        } else if (scan->seen == SW2_BIT) {
            const bool held_long_enough = now - scan->start_us >= LONG_PRESS_US;
            action = held_long_enough ? KEY_HOLD : KEY_PHOTO;
        }
    }
    scan->blocked = false;
    scan->active = false;
    scan->seen = 0;
    return action;
}

/**
 * @brief 长按仅保留诊断计数。只有电脑明确发送 CLAR 命令才切换增强。
 * @param controls_allowed 当前是否允许修改相机设置。
 * @param long_press 本轮是否识别到实体 SW2 长按。
 * @return 无返回值。切换失败会在 KEY1 中标记，电脑可查询本次处理结果。
 */
static void apply_clarity(bool controls_allowed, bool long_press)
{
    portENTER_CRITICAL(&camera_keys_guard);
    const bool requested = keys.clarity_pending;
    if (long_press) ++keys.holds;
    keys.clarity_pending = false;
    keys.clarity_busy = requested;
    portEXIT_CRITICAL(&camera_keys_guard);
    if (!requested) return;

    bool ok = false;
    /* 光学搜索期间保持画面参数稳定。取得修改权限后再查一次维护状态，
     * 防止等待期间开始升级。只要取得权限，切换失败也要归还。 */
    if (controls_allowed &&
        !camera_af_is_running() &&
        profile_begin_edit()) {
        ok = j15_live_allowed() && camera_clarity_toggle();
        profile_end_edit(false); /* 电脑命令仅临时改变清晰度，不触发 NVS 写入。 */
    }
    portENTER_CRITICAL(&camera_keys_guard);
    keys.clarity_busy = false;
    keys.clarity_failed = !ok;
    ++keys.clarity_count;
    portEXIT_CRITICAL(&camera_keys_guard);
}

/**
 * @brief 持续采样两颗白键，把有效操作分别交给灯控、UVC 和图像处理模块。
 * @param arg FreeRTOS 传入的任务参数，当前未使用。
 * @return 任务持续运行。进入维护状态时请求关灯，恢复后等待两键松开。
 */
static void scan_keys(void *arg)
{
    (void)arg;
    key_scan_t scan = {.blocked = true};
    bool lamp_enabled = false;
    while (true) {
        /* controls_allowed 表示 USB 服务已就绪、固件不在试运行或升级暂停中。
         * 即使这里为真，电脑也可能还没打开预览。快门通知还要由 UVC 判断。 */
        const bool controls_allowed = j15_live_allowed();
        const unsigned raw = keys_board_pressed();
        int64_t now = esp_timer_get_time();
        if (!controls_allowed) scan = (key_scan_t){.blocked = true};
        const unsigned previous_seen = scan.seen;
        const key_action_t action = controls_allowed ? scan_action(&scan, raw, now) : KEY_NONE;
        const bool toggle_lamp = action == KEY_LAMP;
        const bool shutter_requested = action == KEY_PHOTO;
        camera_af_poll(controls_allowed);
        if ((!controls_allowed && lamp_enabled) || toggle_lamp) {
            const bool target = controls_allowed && !lamp_enabled;
            if (keys_board_lamp(target)) lamp_enabled = target;
        }
        portENTER_CRITICAL(&camera_keys_guard);
        if (previous_seen != BOTH_KEYS && scan.seen == BOTH_KEYS) ++keys.conflicts;
        keys.down = scan.down;
        keys.lamp = lamp_enabled;
        if (toggle_lamp) ++keys.lamps;
        camera_shot_expire_locked(now);
        if (shutter_requested) ++keys.shutters;
        portEXIT_CRITICAL(&camera_keys_guard);
        /* 与 F3 共用主机发起的静态图请求，不预抓 JPEG，也不改变实时预览。 */
        if (shutter_requested) camera_uvc_shutter_notify();
        apply_clarity(controls_allowed, action == KEY_HOLD);
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

/**
 * @brief 启动实体按键扫描任务。由 app_main() 在采集任务启动后、USB 服务启动前调用一次。
 * @return true 表示已创建任务。引脚配置或任务创建失败时返回 false，视频仍能工作。
 */
bool camera_keys_start(void)
{
    if (!keys_board_start()) return false;
    keys.boot = esp_random() | 1u;
    keys.enabled = true;
    enum { KEY_TASK_STACK_BYTES = 5120, KEY_TASK_PRIORITY = 4 };
    if (xTaskCreate(scan_keys, "camera_keys", KEY_TASK_STACK_BYTES, NULL,
                    KEY_TASK_PRIORITY, NULL) == pdPASS) {
        return true;
    }
    keys.enabled = false;
    return false;
}

/**
 * @brief 读取同一轮按压内两键都达到消抖条件的冲突次数。两键稳定松开才结束一轮，读取不清零。
 * @return 本次上电以来累计的冲突数，超过 255 后从 0 继续。
 */
uint8_t camera_keys_conflicts(void)
{
    portENTER_CRITICAL(&camera_keys_guard);
    uint8_t count = keys.conflicts;
    portEXIT_CRITICAL(&camera_keys_guard);
    return count;
}

/**
 * @brief 整理 KEY1 状态页，供 J15 控制端点查询。
 * @param[out] data 调用者提供 16 个 32 位整数。下标 3 记录实体短按次数，14 记录长按次数。
 * @return 无返回值。只有诊断帧就绪后，下标 5 至 8 才给出帧号、长度、票号和校验值。
 */
void camera_keys_status(uint32_t data[16])
{
    portENTER_CRITICAL(&camera_keys_guard);
    /* KEY1 的下标和位号由协议固定。低两位保留给 SW1、SW2 的稳定电平。 */
    enum {
        LAMP_ENABLED  = 1u << 2,
        KEYS_ENABLED  = 1u << 5,
        CLARITY_ERROR = 1u << 14,
        KEY1_FIXED_FLAG = 1u << 15, /* 沿用 1.9.11 的常置位，增强开关另看位 13。 */
        CLARITY_COUNT_SHIFT = 24
    };
    data[0] = 0x3159454bu; /* KEY1 */
    data[1] = keys.down;
    if (keys.lamp) data[1] |= LAMP_ENABLED;
    if (keys.enabled) data[1] |= KEYS_ENABLED;
    data[1] |= KEY1_FIXED_FLAG;
    if (keys.clarity_failed) data[1] |= CLARITY_ERROR;
    data[1] |= (uint32_t)keys.clarity_count << CLARITY_COUNT_SHIFT;

    data[2] = keys.lamps;
    data[3] = keys.shutters;
    /* 在同一把锁里填完两个模块的状态，保证查询期间不会跨越一次 ACK。 */
    camera_shot_fill_key1_locked(data);
    data[9] = keys.boot;
    data[14] = keys.holds;
    portEXIT_CRITICAL(&camera_keys_guard);
    data[1] |= camera_af_status(&data[15]) | camera_clarity_flags();
}

/**
 * @brief 核对电脑发回的诊断图确认，避免旧确认释放新图。
 * @param boot 本次启动号，设备重启后应重新查询。
 * @param ticket 已读取的诊断图票号。
 * @param crc 电脑按 JPEG 有效字节计算的 CRC32 校验值。
 * @return true 表示槽位可重新使用。核对失败返回 false，原有状态不变。
 */
bool camera_keys_ack(uint32_t boot, uint32_t ticket, uint32_t crc)
{
    portENTER_CRITICAL(&camera_keys_guard);
    const bool ok = boot == keys.boot && camera_shot_release_locked(ticket, crc);
    portEXIT_CRITICAL(&camera_keys_guard);
    return ok;
}

/**
 * @brief 接收电脑的清晰增强或光学调焦测试请求。
 * @param boot 从 KEY1 读取的启动号。
 * @param marker CLAR 申请一次图像增强切换，FOCS 请求光学调焦测试。
 * @return true 只表示请求已接受。实际执行情况要另查状态页。
 */
bool camera_keys_test_focus(uint32_t boot, uint32_t marker)
{
    if (!j15_live_allowed() || !keys.enabled || keys.boot != boot) return false;
    if (marker == REQUEST_CLARITY) {
        portENTER_CRITICAL(&camera_keys_guard);
        const bool accept = !keys.clarity_pending && !keys.clarity_busy && !keys.down;
        if (accept) keys.clarity_pending = true;
        portEXIT_CRITICAL(&camera_keys_guard);
        return accept;
    }
    if (marker != REQUEST_FOCUS) return false;
    return camera_af_request();
}

/**
 * @brief 区分模拟快门通知与独立取图诊断，不增加实体按键次数。
 * @param boot 本次启动号，用于拒绝重启前的命令。
 * @param marker UVCT 模拟一次快门通知，SHOT 才会申请诊断槽并等待新图。
 * @return UVCT 返回 true 仅表示已调用通知接口，停流或队满时仍会丢弃。SHOT 返回 true 表示诊断请求获准。
 */
bool camera_keys_test_shot(uint32_t boot, uint32_t marker)
{
    if (!j15_live_allowed() || !keys.enabled || keys.boot != boot) return false;
    if (marker == REQUEST_SHUTTER) {
        camera_uvc_shutter_notify();
        return true;
    }
    if (marker != REQUEST_DIAGNOSTIC) return false;
    return camera_shot_request();
}
