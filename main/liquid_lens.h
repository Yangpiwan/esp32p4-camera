/**
 * @file  liquid_lens.h
 * @brief 定义镜头适配层与光学搜索之间的约定。
 *
 * 【新人导读】搜索算法只选择档位，具体如何驱动和确认到位由板级适配层负责。
 */
/* 液体镜头的板级接口。档位是经实测标定的有序索引，不是电压或屈光度。 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef struct {
    uint16_t last;       /* 有效索引 0..last，至少两档 */
    uint32_t settle_us;  /* 含驱动稳定、曝光和旧帧排空的最短等待时间 */
    uint32_t min_score;  /* 本模组标定的最低有效清晰度 */
    /** @brief 读取当前位置。成功返回 true 并写入 current，失败时搜索不能启动。 */
    bool (*read_index)(uint16_t *current);
    /** @brief 请求移动到 index 档。返回 true 后仍须等待 settle_us 微秒才开始采样。 */
    bool (*set_index)(uint16_t index); /* 由适配层限幅、写驱动并检查反馈，需有超时 */
} liquid_lens_t;

/** @brief 查询常驻的板级驱动表。仅在供电、接线、规格及标定都已确认后接入，否则返回 NULL。 */
const liquid_lens_t *board_liquid_lens(void);
