/**
 * @file camera_shot_private.h
 * @brief 按键任务和 J15 单帧诊断之间的内部约定。上位机入口仍见 camera_keys.h。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"

/* 两模块共用一个临界区。名字带 _locked 的函数由调用者持锁，内部不再加锁。 */
extern portMUX_TYPE camera_keys_guard;

/* J15 已核对启动号和 SHOT 命令。锁外申请空间，成功仅表示开始等帧。 */
bool camera_shot_request(void);
/* 按键任务提供上电后的微秒数，只取消还没取得图像的超时请求。 */
void camera_shot_expire_locked(int64_t now_us);
/* 只更新 KEY1 中属于诊断槽的字段，data[1] 已由按键模块初始化。 */
void camera_shot_fill_key1_locked(uint32_t data[16]);
/* 调用方先核对启动号，票号和校验值匹配后才允许覆盖旧图。 */
bool camera_shot_release_locked(uint32_t ticket, uint32_t crc);
