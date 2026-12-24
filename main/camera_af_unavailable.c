/**
 * @file camera_af_unavailable.c
 * @brief 裁掉光学搜索时，仍按 KEY1 约定报告缺少镜头驱动。预览评分独立运行。
 */
#include "camera_af.h"
#include "af_search.h"
#include <stdatomic.h>

static atomic_bool requested;

/* 保持原来无驱动时的应答。请求已处理，查询状态会得到 AF_UNAVAILABLE。 */
bool camera_af_request(void)
{
    atomic_store(&requested, true);
    return true;
}

/* 没有搜索任务，允许按键切换 ISP 增强。 */
bool camera_af_is_running(void) { return false; }

/* 位 8 指示未接驱动，位 9 起为搜索状态。没有光学测量结果。 */
uint32_t camera_af_status(uint32_t *score)
{
    const unsigned state = atomic_load(&requested) ? AF_UNAVAILABLE : AF_IDLE;
    *score = 0;
    return (state << AF_STATE_SHIFT) | AF_NO_DRIVER_FLAG;
}

/* 兼容采集和按键任务的轮询入口，无需移动镜头或另取样本。 */
void camera_af_poll(bool live) { (void)live; }

/* 保留采集入口。预览评分由 camera_detail.c 单独处理，这里不持有图像。 */
void camera_af_sample(const uint8_t *pixels, size_t size, int64_t dequeued_us)
{
    (void)pixels;
    (void)size;
    (void)dequeued_us;
}
