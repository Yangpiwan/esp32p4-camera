/**
 * @file camera_detail.c
 * @brief 采集任务从画面中心计算纹理分数，J15 可读最近一次结果。
 *
 * 评分不写像素也不移动镜头。保持光照和取景一致，再比较不同距离下的分数。
 * 预览上报压缩到 16 位，光学测试用未缩减的分数，不能直接混用。
 */
#include "camera_detail.h"
#include "camera_service.h"
#include <stdatomic.h>

enum {
    W = CAMERA_FRAME_WIDTH, H = CAMERA_FRAME_HEIGHT,
    PREVIEW_SAMPLE_US = 100000, /* 相邻两次预览评分至少间隔 100 毫秒。 */
    HALF_WIDTH = 240, HALF_HEIGHT = 136, /* 中心区域的半宽和半高，单位为像素。 */
    SAMPLE_STEP = 4, /* 采样点的横、纵间距，单位为像素。 */
    GRADIENT_FLOOR = 100, GRADIENT_LIMIT = 6400, /* 梯度平方和的噪声门槛和上限。 */
    SCORE_DIVISOR = 256,       /* 把累加值缩小到光学测试使用的分数范围。 */
    PREVIEW_DIVISOR = 4,       /* 预览再缩小 4 倍，放进 KEY1 的低 16 位。 */
    PREVIEW_SEQUENCE_MASK = 0x7f, PREVIEW_SEQUENCE_SHIFT = 24
};

/**
 * @brief 汇总相邻四个像素的绿色分量，减少单个像素的波动。
 * 四点相加后范围为 0～252。用小块比较可减弱相邻像素交替明暗带来的干扰。
 * @param p 左上角像素，下一行相隔 W 个像素。
 * @return 四个六位绿色分量之和。
 */
static inline unsigned green4(const uint16_t *p)
{
    return ((p[0] >> 5) & 63u) + ((p[1] >> 5) & 63u) +
           ((p[W] >> 5) & 63u) + ((p[W + 1] >> 5) & 63u);
}

/**
 * @brief 比较小块与右侧、下方的亮度差，累加画面中心的边缘强度。
 * 在中心 480×272 内每隔 4 像素计算横纵梯度，剔除弱波动，限制个别强反光的权重。
 * @param pixels 借用完整 RGB565 图像，只在本次调用中读取。
 * @return 相对纹理分数。比较时应保持光照和取景一致。
 */
uint32_t camera_detail_score(const uint16_t *pixels)
{
    uint32_t sum = 0;
    for (int y = H / 2 - HALF_HEIGHT; y < H / 2 + HALF_HEIGHT; y += SAMPLE_STEP) {
        for (int x = W / 2 - HALF_WIDTH; x < W / 2 + HALF_WIDTH; x += SAMPLE_STEP) {
            const uint16_t *p = pixels + y * W + x;
            int center = (int)green4(p);
            int dx = (int)green4(p + 2) - center;
            int dy = (int)green4(p + 2 * W) - center;
            unsigned strength = dx * dx + dy * dy;
            if (strength <= GRADIENT_FLOOR) continue;
            if (strength > GRADIENT_LIMIT) strength = GRADIENT_LIMIT;
            sum += strength - GRADIENT_FLOOR;
        }
    }
    return sum / SCORE_DIVISOR;
}

/* 画面中心的相对纹理，独立于光学搜索状态。高位为有效位及 7 位采样号。
 * 中间的 8 位留给 KEY1 的按键冲突计数。一次发布一个整字，读端不持有帧。 */
static atomic_uint preview_detail;

/**
 * @brief 读取上次预览测量值，供电脑辅助判断手动找距效果。
 * @return 位 31 有效，位 24～30 为循环采样号，低 16 位为分数。
 */
uint32_t camera_preview_detail(void)
{
    return atomic_load(&preview_detail);
}

/**
 * @brief 降低预览评分频率，将新分数和采样号一起发布。
 * 仅采集任务调用，最多每秒取样 10 次。沿用中心区域梯度，避免给图像写入标记。8160 个采样点的累计值除以 1024 后至多 50203，不会在 16 位范围内回绕。
 * @param pixels 借用取景后的 RGB565 图像，传空指针清除有效标记。
 * @param size 图像有效字节数。
 * @param captured_us 采集时间，单位微秒。相邻采样至少间隔 100 毫秒。
 */
void camera_preview_detail_sample(const uint8_t *pixels, size_t size, int64_t captured_us)
{
    static int64_t next_sample;
    static uint8_t sequence;
    if (!pixels || size != W * H * 2) {
        if (next_sample) atomic_store(&preview_detail, 0);
        next_sample = 0;
        return;
    }
    if (captured_us < next_sample) return;
    next_sample = captured_us + PREVIEW_SAMPLE_US;
    const uint32_t score = camera_detail_score((const uint16_t *)pixels) / PREVIEW_DIVISOR;
    sequence = (sequence + 1) & PREVIEW_SEQUENCE_MASK;
    const uint32_t valid = 1u << 31;
    const uint32_t sample_number = (uint32_t)sequence << PREVIEW_SEQUENCE_SHIFT;
    atomic_store(&preview_detail, valid | sample_number | score);
}
