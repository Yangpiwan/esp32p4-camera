/**
 * @file  power_board.h
 * @brief 从 J1 外接采样板读取相机 USB 供电线（J15）的电压和电流。
 *
 * 【新人导读】采样板是可选配件，未安装时相机仍能拍摄。使用读数前先看返回状态。
 *   POWER_OK 表示电压和电流都可用。
 *   POWER_VOLTAGE 表示小板只能测电压，POWER_VOLTAGE_FAULT 表示电流测量出了问题。
 *   后两种情况仍有电压，不能把缺少的电流当成 0 毫安。其他状态均不采用本次读数。
 */
#pragma once
#include "power_log.h"

/**
 * @brief 开机配置小板识别引脚，并准备把引脚电压转换成数字的电路（ADC）。
 * @return true 表示至少能读取电压通道。是否插板、数值是否有效，要等实际采样时判断。
 */
bool power_board_start(void);

/**
 * @brief 电源任务每轮调用一次。接入后的前两次只确认小板在位，第三次才尝试测量。
 * @param mv 输出 USB 供电线电压，单位为毫伏（mV）。
 * @param ma 输出负载电流，单位为毫安（mA）。仅有电压时填入 NO_CURRENT。
 * @return 本次状态，含义见文件开头和 power_log.h。失败时不要使用输出参数。
 */
uint32_t power_board_sample(uint16_t *mv, uint16_t *ma);
