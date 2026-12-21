/* P4 片内温度由独立任务约每秒采样一次。USB 仅读取最近一次结果，不访问传感器。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* 仅表示采样任务已创建。初始化失败或任务创建失败通过健康字回报，不影响相机。 */
bool chip_temperature_start(void);

/* 返回 J15 健康字高 20 位，低 12 位留给原有状态。 */
uint32_t chip_temperature_health(void);
