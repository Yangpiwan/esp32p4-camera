/* 电源测量共用格式。板级 ADC 提供三路毫伏，记录器输出给 NVS 和 J15，时间相对本次上电。 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
enum { POWER_SLOTS=32, POWER_PERIOD_MS=250, POWER_MAGIC=0x31525750u };
enum { POWER_STARTING, POWER_UNPLUGGED, POWER_OK, POWER_ADC_ERROR, POWER_RANGE, POWER_STALE, POWER_MISSING, POWER_VOLTAGE, POWER_VOLTAGE_FAULT };
enum { POWER_ADC_READY=1, POWER_SAVE_ERROR=2, POWER_BAD_RECORD=4 };
typedef struct {
    uint32_t seq, session, start_ms, end_ms;
    uint16_t mv, ma, min_mv, max_mv, min_ma, max_ma, samples, reserved;
} power_record_t;
typedef struct {
    power_record_t row;
    uint32_t sum_mv, sum_ma;
} power_window_t;
typedef struct {
    power_record_t rows[POWER_SLOTS];
    uint32_t newest, count;
} power_ring_t;
#define NO_CURRENT UINT16_MAX  /* 仅电压时的内部占位，界面和 CSV 不显示这个数。 */
bool power_voltage(int divider_mv,uint16_t *mv);
bool power_scale(int divider_mv, int out_mv, int ref_mv, uint16_t *mv, uint16_t *ma);
bool power_valid(const power_record_t *r);
void power_insert(power_ring_t *ring,const power_record_t *row);
const power_record_t *power_lookup(const power_ring_t *ring,uint32_t seq);
bool power_collect(power_window_t *window,uint32_t elapsed,uint16_t mv,uint16_t ma,bool first);
void power_start(void);
void power_pause(void);
void power_confirm(void);
void power_read(uint32_t seq, uint32_t fields[16]);
