/* 仅处理有效样本。与 ADC、USB 和 Flash 分开，便于用已知电压验证换算和环形记录。 */
#include "power_log.h"
#include <stddef.h>

/* 单独接入等阻值分压器即可测板上 5 V 母线，不依赖电流放大器。 */
bool power_voltage(int divider_mv,uint16_t *mv)
{
    if (divider_mv<1750 || divider_mv>2850) return false;
    *mv=(uint16_t)(divider_mv*2);
    return true;
}

/* J15 5 V 输入。电压 1:2 分压，电流通路 10 mΩ × 50 倍，差分 1 mV 对应 2 mA。
 * 只报告正向负载，反向或超限值整组无效。数据表示工程测量值，未经整机标定。 */
bool power_scale(int divider_mv,int out_mv,int ref_mv,uint16_t *mv,uint16_t *ma)
{
    if (!power_voltage(divider_mv,mv) || ref_mv<400 || ref_mv>600 ||
        out_mv<ref_mv || out_mv>ref_mv+1500) return false;
    *ma=(uint16_t)((out_mv-ref_mv)*2);
    return true;
}

/* 除 CRC 外，还检查时间跨度和极值。毫秒计数器回绕时使用无符号差值。 */
bool power_valid(const power_record_t *r)
{
    return r->seq && r->session && r->session<=r->seq && !r->reserved &&
        r->samples>=2 && r->samples<=300 && r->end_ms-r->start_ms<=62000 &&
        r->min_mv>=3500 && r->min_mv<=r->mv && r->mv<=r->max_mv && r->max_mv<=5700 &&
        ((r->min_ma<=r->ma && r->ma<=r->max_ma && r->max_ma<=3000) ||
         (r->min_ma==NO_CURRENT && r->ma==NO_CURRENT && r->max_ma==NO_CURRENT));
}

/* 只把已经回读成功的记录放入索引。启动时可按任意槽号恢复。 */
void power_insert(power_ring_t *ring,const power_record_t *r)
{
    power_record_t *p=&ring->rows[(r->seq-1)%POWER_SLOTS];
    if (!p->seq) ring->count++;
    *p=*r;
    if (r->seq>ring->newest) ring->newest=r->seq;
}

/* 查询固定序号，防止导出时遇到新记录后整张表错位。 */
const power_record_t *power_lookup(const power_ring_t *ring,uint32_t seq)
{
    if (!seq) return NULL;
    const power_record_t *p=&ring->rows[(seq-1)%POWER_SLOTS];
    return p->seq==seq ? p:NULL;
}

/* 每次开机先积累约 10 秒，此后约一分钟保存一次。丢失一组或间隔过大时重开窗口。 */
bool power_collect(power_window_t *w,uint32_t elapsed,uint16_t mv,uint16_t ma,bool first)
{
    power_record_t *r=&w->row;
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
    if (elapsed-r->start_ms < (first?10000u:60000u)-POWER_PERIOD_MS) return false;
    r->mv=(w->sum_mv+r->samples/2)/r->samples;
    r->ma=(w->sum_ma+r->samples/2)/r->samples;
    return true;
}
