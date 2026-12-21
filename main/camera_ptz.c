/* SC2336 数字取景。采集任务从 CSI 的 RGB565 帧取景，独立 PSRAM 画布交给 JPEG。
 * 原图直通，整直角用 PPA，其他角度按行裁剪后分块逆映射。USB 只发布一组取景参数。 */
#include "camera_ptz.h"
#include "camera_service.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

enum {
    W = CAMERA_FRAME_WIDTH, H = CAMERA_FRAME_HEIGHT,
    ROW_BYTES = W * 2, FRAME_BYTES = ROW_BYTES * H,
    /* 175 档输出 1081 行，为小数取整再留一行余量。JPEG 只读前 1080 行，行宽不变。 */
    OUT_H = H + 2, OUT_BYTES = ROW_BYTES * OUT_H, ALIGNMENT = 128,
    ANGLE_STEP = 3600, MAX_ANGLE = 10 * ANGLE_STEP,
    /* bit 0..3 缩放，4..8 水平，9..13 垂直，14..22 为角度加 180。 */
    FULL_FRAME = 4U | (10U << 4) | (10U << 9) | (180U << 14)
};
_Static_assert(W == 1920 && H == 1080 && OUT_BYTES % ALIGNMENT == 0, "Review PPA scales and pitch");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "PTZ requires an atomic frame configuration");

/* 方向和倍率必须同帧生效。单个发布字在 USB 与采集任务之间传递，指针在启动后不变。 */
static atomic_uint ptz_request = FULL_FRAME;
static ppa_client_handle_t ptz_engine;
static uint8_t *ptz_output;
/* 仅采集任务使用。零表示上帧填满屏幕，或无法确定输出区的黑边是否有效。 */
static unsigned black_border_key;
static unsigned previous_frame = FULL_FRAME;

bool camera_ptz_available(void)
{
    return ptz_engine && ptz_output;
}

esp_err_t camera_ptz_start(void)
{
    if (camera_ptz_available()) return ESP_OK;
    uint8_t *output = heap_caps_aligned_alloc(ALIGNMENT, OUT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!output) return ESP_ERR_NO_MEM;
    const ppa_client_config_t client = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
        .data_burst_length = PPA_DATA_BURST_LENGTH_128
    };
    ppa_client_handle_t engine = NULL;
    esp_err_t rc = ppa_register_client(&client, &engine);
    if (rc != ESP_OK) {
        heap_caps_free(output);
        return rc;
    }
    ptz_output = output;
    ptz_engine = engine;
    return ESP_OK;
}

esp_err_t camera_ptz_set(int zoom, int pan, int tilt, int roll)
{
    if (zoom < 0 || zoom > 200 || zoom % 25 || roll < -180 || roll > 180 ||
        pan < -MAX_ANGLE || pan > MAX_ANGLE || tilt < -MAX_ANGLE || tilt > MAX_ANGLE ||
        pan % ANGLE_STEP || tilt % ANGLE_STEP) return ESP_ERR_INVALID_ARG;
    if (zoom <= 100 && (pan || tilt)) zoom = 125;
    unsigned value = (unsigned)zoom / 25 |
                     ((unsigned)(pan / ANGLE_STEP + 10) << 4) |
                     ((unsigned)(tilt / ANGLE_STEP + 10) << 9) |
                     ((unsigned)(roll + 180) << 14);
    if (value != FULL_FRAME && !camera_ptz_available()) return ESP_ERR_INVALID_STATE;
    atomic_store(&ptz_request, value);
    return ESP_OK;
}

void camera_ptz_get(int *zoom, int *pan, int *tilt, int *roll)
{
    unsigned value = atomic_load(&ptz_request);
    if (zoom) *zoom = (int)(value & 15) * 25;
    if (pan) *pan = ((int)((value >> 4) & 31) - 10) * ANGLE_STEP;
    if (tilt) *tilt = ((int)((value >> 9) & 31) - 10) * ANGLE_STEP;
    if (roll) *roll = (int)(value >> 14) - 180;
}

/* 输入裁切宽高（像素）及同一水平、垂直倍率（单位 1/16）。
 * 横向 0～100 用全图，125 以上沿用原裁切。竖向全图以 9/16 放进 1080 行，
 * 相对倍率就近量化，放大时从源图裁出能等比填满 607×1080 的区域。 */
typedef struct {
    uint16_t width, height;
    uint8_t scale;
} ptz_view_t;

static const ptz_view_t landscape[] = {
    {W,H,8}, {W,H,10}, {W,H,12}, {W,H,14}, {W,H,16},
    {1536,864,20}, {1280,720,24}, {1097,618,28}, {960,540,32}
};
static const ptz_view_t portrait[] = {
    {W,H,5}, {W,H,6}, {W,H,7}, {W,H,8}, {W,H,9},
    {1571,884,11}, {1235,694,14}, {1080,607,16}, {960,540,18}
};

/* 旋转正方向按 Windows 顺时针，PPA 角度按逆时针。保留 ±180 各自的请求值。 */
static const ppa_srm_rotation_angle_t rotations[] = {
    PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_90, PPA_SRM_ROTATION_ANGLE_0,
    PPA_SRM_ROTATION_ANGLE_270, PPA_SRM_ROTATION_ANGLE_180
};

/* 先在原始取景坐标系选区域，再等比旋转缩放到横向画布中央。 */
static esp_err_t transform(unsigned value, const uint8_t *src)
{
    const unsigned zoom_index = value & 15, turn = (value >> 14) / 90;
    if (zoom_index > 8 || turn > 4) return ESP_ERR_INVALID_ARG;
    bool vertical = (turn & 1U) != 0;
    const ptz_view_t *view = vertical ? &portrait[zoom_index] : &landscape[zoom_index];
    unsigned width = view->width, height = view->height, scale = view->scale;
    unsigned out_height = (vertical ? width : height) * scale / 16U;
    unsigned out_width = (vertical ? height : width) * scale / 16U;
    if (!out_width || out_width > W || !out_height || out_height > OUT_H ||
        width > W || height > H) return ESP_ERR_INVALID_SIZE;
    /* 横向 175 档输出 1919×1081，补一列，JPEG 不读末行。 */
    bool pad_right = !vertical && zoom_index == 7;
    unsigned border_key = (out_height < H || (out_width < W && !pad_right)) ?
                          (out_width << 16) | out_height : 0;
    if (border_key && border_key != black_border_key) {
        /* 输出区只有一块，居中区域不变时黑边可复用。几何变化后先清空并写回
         * PSRAM，再让驱动失效 DMA 窗口，避免 CPU 脏行覆盖图像或残留旧像素。 */
        black_border_key = 0;
        memset(ptz_output, 0, OUT_BYTES);
        esp_err_t sync = esp_cache_msync(ptz_output, OUT_BYTES,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        if (sync != ESP_OK) return sync;
    }

    /* ±10 档对应当前倍率下可移动的两端，输入空间向右、向上为正，之后按需旋转。 */
    unsigned x = ((W - width) * ((value >> 4) & 31) + 10U) / 20U;
    unsigned y = ((H - height) * (20U - ((value >> 9) & 31)) + 10U) / 20U;
    const ppa_srm_oper_config_t op = {
        .in = {.buffer = src, .pic_w = W, .pic_h = H,
               .block_w = width, .block_h = height, .block_offset_x = x, .block_offset_y = y,
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = ptz_output, .buffer_size = OUT_BYTES, .pic_w = W, .pic_h = OUT_H,
                .block_offset_x = (W - out_width) / 2U,
                .block_offset_y = out_height < H ? (H - out_height) / 2U : 0,
                .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = rotations[turn],
        .scale_x = scale / 16.0f, .scale_y = scale / 16.0f,
        .alpha_update_mode = PPA_ALPHA_NO_CHANGE,
        .mode = PPA_TRANS_MODE_BLOCKING
    };
    /* 官方驱动负责缓存同步。DMA 完成前不能归还 CSI 或交 JPEG，不能靠软件超时提前复用。 */
    esp_err_t rc = ppa_do_scale_rotate_mirror(ptz_engine, &op);
    black_border_key = rc == ESP_OK ? border_key : 0;
    if (rc == ESP_OK && pad_right) {
        /* 每行只补一个 RGB565 像素。JPEG 驱动在读输入 DMA 前执行 C2M 同步。 */
        uint16_t *pixels = (uint16_t *)ptz_output;
        for (unsigned i = W - 1U; i < W * H; i += W) pixels[i] = pixels[i - 1U];
    }
    return rc;
}

/* 旋转包围盒完整放入画布。仅建图时用浮点，像素中心与步长用 Q16 表示。
 * 缩小倍率和放大时的裁切尺寸用 sin² 平滑衔接横、竖两套 PPA 档位。 */
enum { ONE = 1 << 16, TILE_ROWS = 16, TILE_COLS = 64 };
typedef struct {
    int w, h, start;       /* 裁切尺寸和首像素在原始 RGB565 帧内的下标 */
    int c, s, step;        /* 逆变换系数；步长为 1 个像素或拖动时的 2 个像素 */
} roll_map_t;
typedef struct { int x, y, left, right; } roll_row_t;
static roll_map_t previous_map; /* 只有采集任务使用，为新角度清除上一帧多出的边缘。 */

static roll_map_t roll_map(unsigned value, int step)
{
    const ptz_view_t *a = &landscape[value & 15], *b = &portrait[value & 15];
    float angle = ((int)(value >> 14) - 180) * (3.14159265f / 180.0f);
    float c = cosf(angle), s = sinf(angle), k = s * s;
    int w = (int)(a->width + (b->width - a->width) * k + .5f);
    int h = (int)(a->height + (b->height - a->height) * k + .5f);
    int left = ((W - w) * (int)((value >> 4) & 31) + 10) / 20;
    int top = ((H - h) * (20 - (int)((value >> 9) & 31)) + 10) / 20;
    float width_ratio = (w * fabsf(c) + h * fabsf(s)) / W;
    float height_ratio = (w * fabsf(s) + h * fabsf(c)) / H;
    float inverse = width_ratio > height_ratio ? width_ratio : height_ratio;
    if ((value & 15) < 4)
        inverse /= a->scale * (1.0f - k) / 16.0f + b->scale * k / 9.0f;
    return (roll_map_t){w, h, top * W + left,
                        (int)(ONE * inverse * c + (c < 0 ? -.5f : .5f)),
                        (int)(ONE * inverse * s + (s < 0 ? -.5f : .5f)), step};
}

/* 求 0 <= origin + i * delta < limit 的整数区间。对负步长先翻转坐标。
 * 同时裁掉行首尾的无效采样点，内循环不再逐点判断边界。 */
static inline bool clip_axis(int origin, int delta, int limit, int *left, int *right)
{
    if (delta < 0) {
        origin = limit - 1 - origin;
        delta = -delta;
    }
    if (!delta) return (unsigned)origin < (unsigned)limit;
    if (origin >= limit) return false;
    if (origin < 0) {
        int first = (delta - 1 - origin) / delta;
        if (*left < first) *left = first;
    }
    int end = (limit - 1 - origin) / delta + 1;
    if (*right > end) *right = end;
    return *left < *right;
}

/* 返回对应源坐标及有效采样区间 [left,right)，同一行各点以固定增量推进。 */
static inline roll_row_t roll_row(const roll_map_t *m, int y)
{
    int dx = m->step - W, dy = 2 * y + m->step - H;
    roll_row_t row = {
        .x = m->w * (ONE / 2) + (dx * m->c + dy * m->s) / 2,
        .y = m->h * (ONE / 2) + (dy * m->c - dx * m->s) / 2,
        .left = 0, .right = W / m->step
    };
    if (!clip_axis(row.x, m->c * m->step, m->w * ONE, &row.left, &row.right) ||
        !clip_axis(row.y, -m->s * m->step, m->h * ONE, &row.left, &row.right))
        row.left = row.right = 0;
    return row;
}

/* 首次进入要覆盖全部黑边；连续转动只擦掉旧画面超出新有效区的部分。
 * 上一帧若按两行一组采样，奇数行也使用该组第一行的区间。 */
static void erase_margin(uint16_t *dst, int y, int left, int right)
{
    int first = 0, end = W;
    if (previous_map.step) {
        roll_row_t old = roll_row(&previous_map, y & -previous_map.step);
        first = old.left * previous_map.step;
        end = old.right * previous_map.step;
    }
    int l = left < end ? left : end, r = right > first ? right : first;
    if (first < l) memset(dst + first, 0, 2 * (l - first));
    if (r < end) memset(dst + r, 0, 2 * (end - r));
}

/* 同一小块先写完多行，避免接近 90° 时跨越整帧反复读取同一源缓存行。
 * CSI 在交付前执行 M2C；JPEG 驱动提交输入 DMA 前再执行整帧 C2M。 */
static __attribute__((optimize("O3"))) void draw_roll(unsigned value, const uint16_t *src)
{
    const int step = value == previous_frame ? 1 : 2;
    const roll_map_t m = roll_map(value, step);
    const bool changed = value != previous_frame || previous_map.step != step;
    const int du = m.c * step, dv = -m.s * step;
    uint16_t *dst = (uint16_t *)ptz_output;
    src += m.start;
    black_border_key = 0;
    for (int y = 0; y < H; y += TILE_ROWS * step) {
        roll_row_t rows[TILE_ROWS];
        int count = (H - y) / step;
        if (count > TILE_ROWS) count = TILE_ROWS;
        int first = W, end = 0;
        for (int j = 0; j < count; ++j) {
            int line = y + j * step;
            roll_row_t r = roll_row(&m, line);
            rows[j] = r;
            if (changed) {
                for (int n = line; n < line + step; ++n)
                    erase_margin(dst + n * W, n, r.left * step, r.right * step);
            }
            if (r.right > end) end = r.right;
            if (r.right && r.left < first) first = r.left;
        }
        for (int tile = first; tile < end; tile += TILE_COLS) {
            for (int j = 0; j < count; ++j) {
                const roll_row_t *r = &rows[j];
                int begin = tile > r->left ? tile : r->left;
                int stop = tile + TILE_COLS < r->right ? tile + TILE_COLS : r->right;
                if (stop <= begin) continue;
                int u = r->x + du * begin, v = r->y + dv * begin;
                uint16_t *line = dst + (y + j * step) * W;
                if (step == 2) {
                    /* 采一个 2×2 块中心点。一次写两个相邻 RGB565，画布按 128 字节对齐。 */
                    uint32_t *pairs = (uint32_t *)line;
                    for (int i = begin; i < stop; ++i, u += du, v += dv) {
                        uint32_t p = src[(v >> 16) * W + (u >> 16)];
                        pairs[i] = pairs[W / 2 + i] = p | (p << 16);
                    }
                } else {
                    for (int i = begin; i < stop; ++i, u += du, v += dv)
                        line[i] = src[(v >> 16) * W + (u >> 16)];
                }
            }
        }
    }
    previous_map = m;
}

esp_err_t camera_ptz_process(const uint8_t *src, size_t n, const uint8_t **out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!src || ((uintptr_t)src & 1U)) return ESP_ERR_INVALID_ARG;
    if (n != FRAME_BYTES) return ESP_ERR_INVALID_SIZE;
    unsigned value = atomic_load(&ptz_request);
    if ((value >> 14) % 90) {
        draw_roll(value, (const uint16_t *)src);
        previous_frame = value;
        *out = ptz_output;
        return ESP_OK;
    }
    previous_map.step = 0;
    previous_frame = FULL_FRAME;
    if (value == FULL_FRAME) {
        *out = src;
        return ESP_OK;
    }
    esp_err_t rc = transform(value, src);
    if (rc != ESP_OK) {
        /* 丢弃出错帧，下一帧恢复原画面。新请求若已到达，保留新请求。 */
        bool reset = atomic_compare_exchange_strong(&ptz_request, &value, FULL_FRAME);
        ESP_LOGE("camera_ptz", "PPA failed rc=%d reset=%d", (int)rc, (int)reset);
        return rc;
    }
    *out = ptz_output;
    return ESP_OK;
}
