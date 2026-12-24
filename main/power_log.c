/**
 * @file  power_log.c
 * @brief 将采样板读数换算成供电电压和电流，并按时间段统计、查找历史记录。
 *
 * 【新人导读】先看 power_voltage 和 power_scale 如何把引脚毫伏数换算成电压、电流。
 * power_service.c 把每次有效读数送给 power_collect，统计到期后再负责保存。
 * 保存并读回成功后，power_insert 才把记录放进内存表。电脑查历史时用 power_lookup 按序号找。
 * 这里专门做计算，不操作引脚或存储芯片，方便用已知读数检查公式。
 */
#include "power_log.h"
#include <stddef.h>

/**
 * @brief 采样板用两个相同阻值的电阻分压，引脚只读到供电电压的一半，所以要乘 2。
 * @param divider_mv 输入的引脚读数，单位为毫伏。输入 2500 对应供电线上的 5000 毫伏。
 * @param mv 输出恢复后的电压，单位为毫伏。
 * @return 超出允许范围 3500～5700 毫伏时返回 false，不改写输出。
 */
bool power_voltage(int divider_mv,uint16_t *mv)
{
    if (divider_mv<1750 || divider_mv>2850) return false;
    *mv=(uint16_t)(divider_mv*2);
    return true;
}

/**
 * @brief 根据采样板的电路参数估算正向负载电流。
 * 先从放大器输出中减去基准电压，得到随电流变化的部分。采样电阻为 10 毫欧，放大 50 倍，
 * 相差 1 毫伏就对应 2 毫安。例如输出 850 毫伏、基准 500 毫伏，对应 700 毫安。
 * @param divider_mv 供电分压，out_mv 为放大器输出，ref_mv 为基准，单位均为毫伏。
 * @param mv 输出供电电压（毫伏），ma 输出电流（毫安）。数值未经整机标定。
 * @return 电压超范围、基准超出 400～600 毫伏，或电流不在 0～3000 毫安时返回 false。
 *         电流异常时只保留调用方已单独确认的电压，不能把此次电流当成有效值。
 */
bool power_scale(int divider_mv,int out_mv,int ref_mv,uint16_t *mv,uint16_t *ma)
{
    if (!power_voltage(divider_mv,mv) || ref_mv<400 || ref_mv>600 ||
        out_mv<ref_mv || out_mv>ref_mv+1500) return false;
    *ma=(uint16_t)((out_mv-ref_mv)*2);
    return true;
}

/**
 * @brief 检查一条历史记录自身是否合理。每条记录都要有编号、开机标识和 2～300 个样本。
 * 时间跨度最多 62 秒，给约 60 秒的采样留一点余量。毫秒计数从最大值回到 0 时，用无符号减法算时长。
 * @param r 待写入或恢复的记录。
 * @return 均值要介于最小值和最大值之间。缺少电流时三个电流字段必须都标为未知。全部检查通过才返回 true。
 */
bool power_valid(const power_record_t *r)
{
    return r->seq && r->session && r->session<=r->seq && !r->reserved &&
        r->samples>=2 && r->samples<=300 && r->end_ms-r->start_ms<=62000 &&
        r->min_mv>=3500 && r->min_mv<=r->mv && r->mv<=r->max_mv && r->max_mv<=5700 &&
        ((r->min_ma<=r->ma && r->ma<=r->max_ma && r->max_ma<=3000) ||
         (r->min_ma==NO_CURRENT && r->ma==NO_CURRENT && r->max_ma==NO_CURRENT));
}

/**
 * @brief 将已经验证的记录 r 复制到历史表 ring。第 1 条放到下标 0，第 33 条也写到下标 0。
 * 只有占用新位置才增加条数。启动时读取顺序可能与保存顺序不同，所以单独保留最大的记录号。
 */
void power_insert(power_ring_t *ring,const power_record_t *r)
{
    power_record_t *p=&ring->rows[(r->seq-1)%POWER_SLOTS];
    if (!p->seq) ring->count++;
    *p=*r;
    if (r->seq>ring->newest) ring->newest=r->seq;
}

/**
 * @brief 位置相同也可能是不同的记录。例如第 33 条已覆盖第 1 条，再查第 1 条就应返回 NULL。
 * @return 找到时返回表内记录地址。序号 0 留给实时查询，不在历史表中查找。
 */
const power_record_t *power_lookup(const power_ring_t *ring,uint32_t seq)
{
    if (!seq) return NULL;
    const power_record_t *p=&ring->rows[(seq-1)%POWER_SLOTS];
    return p->seq==seq ? p:NULL;
}

/**
 * @brief 把本次样本计入当前统计时段，同时更新总和、最大值和最小值。到期时才计算平均值。
 * @param w 保存当前统计进度，供下次采样继续使用。
 * @param elapsed 开机至本次采样的毫秒数。
 * @param mv 电压（毫伏），ma 电流（毫安）。只有电压时，ma 为 NO_CURRENT。
 * @param first 为 true 时首段只统计约 10 秒，方便尽早查看。此后每段约 60 秒。
 * @return false 表示继续累计。true 表示统计已完成，调用方接着补齐记录号和开机标识。
 */
bool power_collect(power_window_t *w,uint32_t elapsed,uint16_t mv,uint16_t ma,bool first)
{
    power_record_t *r=&w->row;
    /* 以下四种情况从本次样本重新统计。无样本、间隔超过 1 秒、已累计 300 个样本，或电流从有变无、从无变有。
     * 最后一项避免把电流缺失标记与真实毫安数混在一起求平均。 */
    if (!r->samples || elapsed-r->end_ms>1000 || r->samples>=300 || (ma==NO_CURRENT)!=(r->min_ma==NO_CURRENT)) {
        *w=(power_window_t){0};
        r->start_ms=elapsed;
        r->min_mv=r->max_mv=mv;
        r->min_ma=r->max_ma=ma;
    }
    if (mv<r->min_mv) r->min_mv=mv;
    if (mv>r->max_mv) r->max_mv=mv;
    if (ma<r->min_ma) r->min_ma=ma;
    if (ma>r->max_ma) r->max_ma=ma;
    w->sum_mv+=mv;
    w->sum_ma+=ma;
    r->end_ms=elapsed;
    r->samples++;
    /* 第一个样本的时间差为 0。例如每 250 毫秒采一次，40 个样本之间只隔了 39 个周期。 */
    if (elapsed-r->start_ms < (first?10000u:60000u)-POWER_PERIOD_MS) return false;
    /* 窗口期满：均值四舍五入后填入记录 */
    r->mv=(w->sum_mv+r->samples/2)/r->samples;
    r->ma=(w->sum_ma+r->samples/2)/r->samples;
    return true;
}
