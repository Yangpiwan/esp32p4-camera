/* 持久化用户选择的参数。状态随 J15 应答返回，PC 不猜测写入是否完成。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { PROFILE_PRESENT=4, PROFILE_DIRTY=8, PROFILE_ERROR=16, PROFILE_LOADED=32, PROFILE_STORED=64 };
void profile_start(void);
uint32_t profile_flags(void);
bool profile_begin_edit(void);
void profile_end_edit(bool success);
bool profile_pause(void);
void profile_resume(void);
