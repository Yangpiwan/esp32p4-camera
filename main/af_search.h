/**
 * @file  af_search.h
 * @brief 根据各镜头档位的图像分数，选择下一档并复核最佳位置。
 *
 * 【新人导读】只有适配层提供可移动镜头时，camera_af.c 才会调用这里的搜索算法。
 * 本文件只计算档位。驱动镜头、等候稳定、采集三帧及失败回位都由调用方处理。
 * 当前 EV 板的 SW2 长按只做计数，不启动搜索。该算法供带驱动的可调镜头使用。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
/* 依次表示空闲、搜索中、复核通过、无驱动、执行失败、图像证据不足。 */
enum { AF_IDLE, AF_RUNNING, AF_LOCKED, AF_UNAVAILABLE, AF_ERROR, AF_WEAK };
typedef struct {
    /* 上限、当前档、步长、本轮终点、最佳档。档位由镜头标定表定义。 */
    uint16_t last, at, step, end, best_at;
    uint32_t best, worst, minimum; /* 已测最高分、最低分和镜头要求的最低有效分。 */
    bool fine, verifying; /* 是否正细扫、是否已经回到最佳档等验证。 */
} af_search_t;

/**
 * @brief 从第 0 档开始粗扫。把整个区间分为最多 16 段，步长向上取整。
 * @param[out] s 本次搜索的状态，由按键任务一直保留到搜索结束。
 * @param last 允许的最大档号，必须大于 0。
 * @param minimum 由镜头适配层提供的最低有效分，和输入分数使用同一尺度。
 */
static inline void af_begin(af_search_t *s, uint16_t last, uint32_t minimum)
{
    *s = (af_search_t){ .last=last, .end=last, .step=(last+15u)/16u,
                        .minimum=minimum, .worst=UINT32_MAX };
}

/**
 * @brief 用当前档的三帧分数中值更新搜索结果。
 * @param[in,out] s 返回 AF_RUNNING 时，at 是下一次要到达的档号。
 * @param score 来自同一档的有效样本，镜头移动期间的图像由上层排除。
 * @return AF_RUNNING 表示继续取样，AF_LOCKED 表示回位复测通过，AF_WEAK 表示证据不足。
 */
static inline unsigned af_advance(af_search_t *s, uint32_t score)
{
    /* 回到最佳档后，复测分数须同时达到最低有效分和原峰值的 90%。 */
    if (s->verifying)
        return score>=s->minimum && (uint64_t)score*10 >= (uint64_t)s->best*9 ? AF_LOCKED : AF_WEAK;
    if (score > s->best) { s->best = score; s->best_at = s->at; }
    if (score < s->worst) s->worst = score;
    if (s->at < s->end) {
        uint32_t next = (uint32_t)s->at+s->step;
        s->at = next < s->end ? next : s->end;
    } else if (!s->fine && s->step>1) {
        /* 围绕粗扫峰值向两侧各展开一个粗步长，遇到镜头边界就截断。 */
        s->fine=true;
        s->at=s->best_at>s->step ? s->best_at-s->step : 0;
        uint32_t upper=(uint32_t)s->best_at+s->step;
        s->end=upper<s->last ? upper : s->last;
        s->step=(s->step+7u)/8u;
    } else {
        /* 峰值须超过谷值的 1.1 倍。平坦画面即使出现最大值，也不宜据此锁焦。 */
        if (s->best<s->minimum || !s->best || (uint64_t)s->best*10 <= (uint64_t)s->worst*11)
            return AF_WEAK;
        s->at=s->best_at;
        s->verifying=true;
    }
    return AF_RUNNING;
}
