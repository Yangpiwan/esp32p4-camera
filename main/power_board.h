/* 采样任务独占 ADC。POWER_OK 有电压和电流，POWER_VOLTAGE 和 POWER_VOLTAGE_FAULT 仅有电压。 */
#pragma once
#include "power_log.h"
bool power_board_start(void);
uint32_t power_board_sample(uint16_t *mv,uint16_t *ma);
