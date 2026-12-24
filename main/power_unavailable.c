/**
 * @file power_unavailable.c
 * @brief 未编入外接采样板支持时，保留 J15 查询接口，避免把空读数当成零电压。
 */
#include "power_log.h"
#include <string.h>

/* 此配置不启动 ADC、不访问历史记录，也没有升级前需要暂停的任务。 */
void power_start(void) {}
/* 可选采样关闭时，确认试运行无需提交电源记录。 */
void power_confirm(void) {}
/* 维护入口仍可调用此函数，本配置没有需要等待的采样任务。 */
void power_pause(void) {}

/* 实时查询返回无采样板，按序号查历史则返回记录不可用。 */
void power_read(uint32_t seq, uint32_t fields[16])
{
    memset(fields, 0, 16 * sizeof(*fields));
    fields[0] = POWER_MAGIC;
    fields[1] = seq ? POWER_MISSING : POWER_UNPLUGGED;
}
