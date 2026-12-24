/**
 * @file  camera_af.c
 * @brief 用三帧纹理分数评估一个镜头档位，有可控驱动时才移动镜头。
 *
 * 【新人导读】预览评分见 camera_detail.c。光学搜索才需要驱动和三帧复测。
 * 当前板上没有调焦驱动，SW2 长按只记录次数。台架测试需另外提供可移动镜头。
 * 接入兼容驱动后，只有按键任务能移动镜头。采集任务在持有有效 RGB565 缓冲时提供分数，
 * USB 只读状态和提交请求。光学搜索不改锐度、亮度或数字变焦。
 */
#include "camera_af.h"
#include "af_search.h"
#include "liquid_lens.h"
#include "camera_service.h"
#include "camera_detail.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdatomic.h>

enum { W = CAMERA_FRAME_WIDTH, H = CAMERA_FRAME_HEIGHT };
static portMUX_TYPE af_guard = portMUX_INITIALIZER_UNLOCKED;
static atomic_uint state, last_score;
enum {
    SEARCH_TIMEOUT_US = 15000000,     /* 一轮搜索最多 15 秒。 */
};
static struct {
    int64_t after_us;
    uint32_t points[3], generation, count;
    bool taking;
} samples;

/**
 * @brief 采集任务把有效帧的分数交给当前档位。
 * 每个镜头位置只收三张新帧。处理期间不持锁，换档时抛弃在途样本。
 * @param rgb565 驱动借出的像素，函数返回后不再持有。
 * @param size 有效字节数，整帧应为宽乘高乘 2。
 * @param dequeued_us 出队时间，单位微秒。到达稳定时间前的帧不参与评分。
 */
void camera_af_sample(const uint8_t *rgb565, size_t size, int64_t dequeued_us)
{
    if (atomic_load(&state) != AF_RUNNING || !rgb565 || size != W * H * 2) return;
    portENTER_CRITICAL(&af_guard);
    bool due = samples.taking && samples.count < 3 && dequeued_us >= samples.after_us;
    /* 记住当前档次的编号。释放锁计算分数后再核对，避免把上一档的帧算进新档。 */
    uint32_t token = samples.generation;
    portEXIT_CRITICAL(&af_guard);
    if (!due) return;
    uint32_t score = camera_detail_score((const uint16_t *)rgb565);
    portENTER_CRITICAL(&af_guard);
    if (samples.taking && token == samples.generation && samples.count < 3)
        samples.points[samples.count++] = score;
    portEXIT_CRITICAL(&af_guard);
}

/**
 * @brief USB 任务提交一次光学测试，实际移动由按键任务负责。
 * 未接入驱动时只更新状态，不读写镜头寄存器。
 * @return true 表示状态已更新。驱动缺失时也会返回 true，请继续读取状态。搜索忙或状态已改变时返回 false。
 */
bool camera_af_request(void)
{
    unsigned before = atomic_load(&state);
    if (before == AF_RUNNING) return false;
    const liquid_lens_t *lens = board_liquid_lens();
    const bool can_focus = lens && lens->last && lens->settle_us && lens->min_score &&
                           lens->read_index && lens->set_index;
    const unsigned next = can_focus ? AF_RUNNING : AF_UNAVAILABLE;
    if (!atomic_compare_exchange_strong(&state, &before, next)) return false;
    atomic_store(&last_score, 0);
    return true;
}

/* 按键任务只关心能否切换增强，无需解码给主机的状态字。 */
bool camera_af_is_running(void)
{
    return atomic_load(&state) == AF_RUNNING;
}

/**
 * @brief 查询最近一次光学测试。
 * 状态 2 表示已回到最佳档位，且独立复测通过。
 * @param score 输出最近完成的三帧中值，调用者提供有效地址。
 * @return 位 7 表示搜索中，位 8 表示没有驱动，位 9 起存放 af_search.h 中的状态码。
 */
uint32_t camera_af_status(uint32_t *score)
{
    const unsigned status = atomic_load(&state);
    *score = atomic_load(&last_score);
    uint32_t flags = status << AF_STATE_SHIFT;
    if (status == AF_RUNNING) flags |= AF_BUSY_FLAG;
    if (!board_liquid_lens()) flags |= AF_NO_DRIVER_FLAG;
    return flags;
}

/**
 * @brief 将 a、b 排序，再把 c 限制在二者之间。
 * 中值可以减小单帧抖动的影响。
 * @return 同一档位三次测量的中间值。
 */
static uint32_t median3(uint32_t a, uint32_t b, uint32_t c)
{
    if (a > b) {
        const uint32_t temp = a;
        a = b;
        b = temp;
    }
    if (c < a) return a;
    return c > b ? b : c;
}

/**
 * @brief 每次按键轮询只推进当前能完成的一步，等帧期间直接返回。
 * 按键任务独占搜索进度。超时、维护、无纹理或驱动故障时尽力回到起点。
 * @param live 当前是否允许相机工作。维护期间中止搜索并尝试复位。
 */
void camera_af_poll(bool live)
{
    static const liquid_lens_t *lens;
    static af_search_t search;
    static uint16_t origin;
    static int64_t deadline;
    if (atomic_load(&state) != AF_RUNNING) return;
    int64_t now = esp_timer_get_time();
    unsigned result = AF_ERROR;
    if (!lens) {
        lens = board_liquid_lens();
        if (!lens || !live || !lens->read_index(&origin) || origin>lens->last) {
            lens = NULL;
            atomic_store(&state, AF_ERROR);
            return;
        }
        af_begin(&search, lens->last, lens->min_score);
        /* 整轮搜索共用 15 秒期限，切换档位不延长期限。 */
        deadline = now + SEARCH_TIMEOUT_US;
    } else {
        if (!live || now >= deadline) goto finish;
        portENTER_CRITICAL(&af_guard);
        bool full = samples.count == 3;
        uint32_t score = 0;
        if (full) {
            samples.taking = false;
            score = median3(samples.points[0], samples.points[1], samples.points[2]);
        }
        portEXIT_CRITICAL(&af_guard);
        if (!full) return;
        atomic_store(&last_score, score);
        /* 由搜索算法选择下一档，或给出复测结果。分数最高的档位还要单独复测。 */
        result = af_advance(&search, score);
        if (result != AF_RUNNING) goto finish;
    }
    if (search.at <= lens->last && lens->set_index(search.at)) {
        int64_t after = esp_timer_get_time() + lens->settle_us;
        portENTER_CRITICAL(&af_guard);
        samples.after_us = after;
        samples.count = 0;
        ++samples.generation;
        samples.taking = true;
        portEXIT_CRITICAL(&af_guard);
        return;
    }
    result = AF_ERROR;
finish:
    portENTER_CRITICAL(&af_guard);
    samples.taking = false;
    portEXIT_CRITICAL(&af_guard);
    /* 仅锁定成功才停在目标档。回到原档失败时按驱动故障报告。 */
    if (result != AF_LOCKED && !lens->set_index(origin)) result = AF_ERROR;
    lens = NULL;
    atomic_store(&state, result);
}
