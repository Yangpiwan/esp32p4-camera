/**
 * @file  camera_ptz.c
 * @brief 在压缩图像之前选取要看的区域，再按电脑要求缩放、平移或旋转。
 *
 * 【新人导读】PTZ 指平移、俯仰和缩放。这里处理已经拍到的图，镜头不动。
 * 电脑改设置时，camera_uvc.c 调用 camera_ptz_set()。采集任务准备压缩一张图时，
 * camera_ptz_process() 读取整组设置，再决定这张图怎么处理。
 *   1) 默认取景（100 档、居中、0°）直接把原图交给 JPEG 编码器，无需复制。
 *   2) 其他 90° 整数倍的请求（包括只缩放或平移）交给 transform()。
 *      它调用芯片内的像素处理加速器（PPA），一次完成裁切、缩放和旋转。
 *   3) 其他角度由处理器运行 draw_roll()。它从结果图上的位置反推原图坐标，逐点取色。
 *      设置变化时先画一张较粗的预览，连续两次设置相同就恢复逐像素取样。
 * 变换后的图像共用一块片外内存（PSRAM），下文称为画布。压缩完成前，不能覆盖这块内存。
 */
#include "camera_ptz.h"
#include "camera_service.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

/* 原图每行 1920 个像素，共 1080 行。RGB565 用两字节存一个像素，所以每行占 3840 字节。 */
enum {
    W = CAMERA_FRAME_WIDTH, H = CAMERA_FRAME_HEIGHT,
    ROW_BYTES = W * 2, FRAME_BYTES = ROW_BYTES * H,
    /* 175 档输出 1081 行，为小数取整再留一行余量。JPEG 只读前 1080 行，行宽不变。 */
    OUT_H = H + 2, OUT_BYTES = ROW_BYTES * OUT_H, ALIGNMENT = 128,
    ANGLE_STEP = 3600, MAX_ANGLE = 10 * ANGLE_STEP, /* 平移俯仰单位 3600 角秒=1 度；±10 度 */
    /* bit 0..3 缩放，4..8 水平，9..13 垂直，14..22 为角度加 180。 */
    FULL_FRAME = 4U | (10U << 4) | (10U << 9) | (180U << 14) /* 默认值：缩放 100(=4×25) 居中 0° */
};
_Static_assert(W == 1920 && H == 1080 && OUT_BYTES % ALIGNMENT == 0, "Review PPA scales and pitch");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "PTZ requires an atomic frame configuration");

/* 电脑可能在采集任务读设置时又调了角度。把四个参数合成一个整数，再用原子操作一次读写，
 * 采集任务每次就只会读到完整的一组设置，避免一半是旧值、一半是新值。 */
static atomic_uint ptz_request = FULL_FRAME; /* 原子请求字（USB 写、采集读），打包全部取景参数 */
static ppa_client_handle_t ptz_engine;      /* PPA SRM(缩放旋转镜像) 硬件引擎句柄 */
static uint8_t *ptz_output;                 /* 输出画布（PSRAM，128 字节对齐，变换结果写这里） */
/* 仅采集任务使用。零表示上帧填满屏幕，或无法确定输出区的黑边是否有效。 */
static unsigned black_border_key; /* 用图像宽高记住黑边位置，位置没变就不用重新清空整块画布 */
static unsigned previous_frame = FULL_FRAME; /* 上一帧的参数字（判断取景是否变化） */

/**
 * @brief 查询取景硬件是否就绪（引擎和画布都分配成功才算）。
 */
bool camera_ptz_available(void)
{
    return ptz_engine && ptz_output;
}

/**
 * @brief 一次性准备输出画布和 PPA 引擎（app_main 链路里由 camera_service_start 调用）。
 *
 * 流程：分配 128 字节对齐的 PSRAM 画布 → 注册 PPA SRM 客户端（单任务阻塞模式）。
 * 任一步失败释放已分配资源并返回错误（此时只能全画幅直通）。
 *
 * @param 无
 * @return ESP_OK 就绪；ESP_ERR_NO_MEM 画布分配失败；其他 PPA 注册错误
 */
esp_err_t camera_ptz_start(void)
{
    if (camera_ptz_available()) return ESP_OK; /* 已准备好就直接使用，避免重复分配大块内存 */
    /* 直接内存访问（DMA）让硬件自己读写图像，因此画布要能供 DMA 访问，起始地址按 128 字节对齐。 */
    uint8_t *output = heap_caps_aligned_alloc(ALIGNMENT, OUT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!output) return ESP_ERR_NO_MEM;
    const ppa_client_config_t client = {
        .oper_type = PPA_OPERATION_SRM,         /* SRM = Scale/Rotate/Mirror 缩放旋转操作 */
        .max_pending_trans_num = 1,             /* 单笔排队（阻塞等完成，不并发） */
        .data_burst_length = PPA_DATA_BURST_LENGTH_128 /* DMA 突发长度 128 字节 */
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

/**
 * @brief 检查电脑发来的四个值，全部合法才把整组设置交给采集任务。
 * @param zoom 缩放档位 0～200，每次相差 25，100 为原大小。
 * @param pan  水平选区位置，±36000 角秒，每步 3600，正值向右。
 * @param tilt 垂直选区位置，单位和步长同 pan，正值向上。
 * @param roll 顺时针为正，取值 −180° 到 180°，每步 1°。
 * @return ESP_OK 已接受。数值或步长错误返回 ESP_ERR_INVALID_ARG，
 *         需要变换但未准备好时返回 ESP_ERR_INVALID_STATE。失败时保留上一组设置。
 */
esp_err_t camera_ptz_set(int zoom, int pan, int tilt, int roll)
{
    if (zoom < 0 || zoom > 200 || zoom % 25 || roll < -180 || roll > 180 ||
        pan < -MAX_ANGLE || pan > MAX_ANGLE || tilt < -MAX_ANGLE || tilt > MAX_ANGLE ||
        pan % ANGLE_STEP || tilt % ANGLE_STEP) return ESP_ERR_INVALID_ARG;
    if (zoom <= 100 && (pan || tilt)) zoom = 125; /* 全图没有可移动的余量。要移动选区，就先放大到第一个裁切档。 */
    /* 缩放除以 25 得到 0～8 的下标。平移、俯仰先除以每档角秒数，再加 10，正负档就变为 0～20。
     * 同理，旋转角加 180 后落在 0～360。这样所有值都能按无符号数存进上面约定的位段。 */
    unsigned value = (unsigned)zoom / 25 |
                     ((unsigned)(pan / ANGLE_STEP + 10) << 4) |
                     ((unsigned)(tilt / ANGLE_STEP + 10) << 9) |
                     ((unsigned)(roll + 180) << 14);
    if (value != FULL_FRAME && !camera_ptz_available()) return ESP_ERR_INVALID_STATE;
    atomic_store(&ptz_request, value);
    return ESP_OK;
}

/**
 * @brief 一次读完整组设置，再把各段还原成缩放档位、两个方向的角秒数和旋转角度。
 * @param zoom/pan/tilt/roll 由调用者提供接收位置，不关心的项可以传 NULL。
 */
void camera_ptz_get(int *zoom, int *pan, int *tilt, int *roll)
{
    unsigned value = atomic_load(&ptz_request);
    if (zoom) *zoom = (int)(value & 15) * 25;
    if (pan) *pan = ((int)((value >> 4) & 31) - 10) * ANGLE_STEP;
    if (tilt) *tilt = ((int)((value >> 9) & 31) - 10) * ANGLE_STEP;
    if (roll) *roll = (int)(value >> 14) - 180;
}

/* 每个档位先定原图上截取多大一块，再定这块图放大或缩小多少。宽高共用同一个倍率，避免图像变形。
 * 例如横屏 200 档截取 960×540，倍率为 32/16，放大两倍后正好是 1920×1080。
 * 竖屏看全图时，原来的 1920 列转成 1920 行，要乘 1080/1920（即 9/16）才能放进画布。
 * ±90° 时宽高互换，用 portrait 表。0° 和 ±180° 用 landscape 表。 */
typedef struct {
    uint16_t width, height; /* 从源图裁出的区域尺寸（像素） */
    uint8_t scale;          /* PPA 缩放系数，单位 1/16（16=原大，8=缩小一半） */
} ptz_view_t;

/* 横屏 9 档（zoom_index 0~8 对应 zoom 0~200）：前 5 档全图缩放，后 4 档裁切放大 */
static const ptz_view_t landscape[] = {
    {W,H,8}, {W,H,10}, {W,H,12}, {W,H,14}, {W,H,16},
    {1536,864,20}, {1280,720,24}, {1097,618,28}, {960,540,32}
};
/* 竖屏 9 档，供 +90° 和 −90° 使用 */
static const ptz_view_t portrait[] = {
    {W,H,5}, {W,H,6}, {W,H,7}, {W,H,8}, {W,H,9},
    {1571,884,11}, {1235,694,14}, {1080,607,16}, {960,540,18}
};

/* 旋转正方向按 Windows 顺时针，PPA 角度按逆时针。保留 ±180 各自的请求值。
 * 直角旋转时 turn = (请求角度 + 180) / 90。下标 0 到 4 对应请求 -180、-90、0、90、180 度。 */
static const ppa_srm_rotation_angle_t rotations[] = {
    PPA_SRM_ROTATION_ANGLE_180, PPA_SRM_ROTATION_ANGLE_90, PPA_SRM_ROTATION_ANGLE_0,
    PPA_SRM_ROTATION_ANGLE_270, PPA_SRM_ROTATION_ANGLE_180
};

/**
 * @brief 当旋转角度是 90° 的整数倍时，让 PPA 处理选区并把结果放在画布中央。
 *
 * 流程：查横屏或竖屏表 → 算输出大小并处理黑边 → 算选区位置 → 等硬件处理完 → 必要时补齐最右列。
 * 先在原始取景坐标系选区域，再等比旋转缩放到横向画布中央。
 *
 * @param value 打包的参数字
 * @param src   源 RGB565 帧
 * @return ESP_OK 成功（结果在 ptz_output）；其他失败
 */
static esp_err_t transform(unsigned value, const uint8_t *src)
{
    const unsigned zoom_index = value & 15, turn = (value >> 14) / 90;
    if (zoom_index > 8 || turn > 4) return ESP_ERR_INVALID_ARG;
    bool vertical = (turn & 1U) != 0; /* 90°/270° 时宽高互换，用竖屏档位 */
    const ptz_view_t *view = vertical ? &portrait[zoom_index] : &landscape[zoom_index];
    unsigned width = view->width, height = view->height, scale = view->scale;
    unsigned out_height = (vertical ? width : height) * scale / 16U;
    unsigned out_width = (vertical ? height : width) * scale / 16U;
    if (!out_width || out_width > W || !out_height || out_height > OUT_H ||
        width > W || height > H) return ESP_ERR_INVALID_SIZE;
    /* 横屏 175 档算出 1919×1081，比目标少一列、多一行。后面复制最右侧像素补齐，压缩时跳过末行。 */
    bool pad_right = !vertical && zoom_index == 7;
    unsigned border_key = (out_height < H || (out_width < W && !pad_right)) ?
                          (out_width << 16) | out_height : 0;
    if (border_key && border_key != black_border_key) {
        /* 画面缩小后，上一张图的边缘可能还留在画布上。先整块清黑，再让硬件往中间画图。
         * 清黑的结果可能暂时留在处理器缓存。先写回片外内存并让旧缓存失效，防止它稍后覆盖硬件写入的新图。 */
        black_border_key = 0;
        memset(ptz_output, 0, OUT_BYTES);
        esp_err_t sync = esp_cache_msync(ptz_output, OUT_BYTES,
                                        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        if (sync != ESP_OK) return sync;
    }

    /* 用原图比选区多出来的宽高作为移动范围。0～20 表示把这段距离分成 20 份，10 正好居中。
     * 原图从上往下数行，但俯仰正值向上，所以 y 反着算。除以 20 前加 10 起四舍五入的作用。 */
    unsigned x = ((W - width) * ((value >> 4) & 31) + 10U) / 20U;
    unsigned y = ((H - height) * (20U - ((value >> 9) & 31)) + 10U) / 20U;
    /* PPA SRM 操作描述：源图(整帧+内嵌选区块) → 目标(画布+居中偏移) + 角度 + 倍率 */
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
        .mode = PPA_TRANS_MODE_BLOCKING /* 阻塞到 DMA 完成才返回 */
    };
    /* 硬件还在读取原图时，不能把原图还给采集驱动，否则新图可能覆盖旧图。等变换完成，才能开始压缩。 */
    esp_err_t rc = ppa_do_scale_rotate_mirror(ptz_engine, &op);
    black_border_key = rc == ESP_OK ? border_key : 0;
    if (rc == ESP_OK && pad_right) {
        /* 从第一行末尾开始，每次跨过一行，把倒数第二个像素复制到最后一列。只补 JPEG 要读的 1080 行。 */
        uint16_t *pixels = (uint16_t *)ptz_output;
        for (unsigned i = W - 1U; i < W * H; i += W) pixels[i] = pixels[i - 1U];
    }
    return rc;
}

/* ===== 任意角度(非 90° 整数倍)的 CPU 逆映射路径 =====
 * 原理：对输出图每个像素，用旋转矩阵反推它在源图的位置取色（逆向采样）。
 * 若把原图上的像素逐个往新位置放，取整时容易漏掉某些位置。反过来逐个找颜色，就能填满有效区域。
 * 每帧先用浮点数算出旋转和缩放系数，再把坐标放大 65536 倍存为整数（Q16 定点数）。
 * 这样逐点取色时只需做整数加法，右移 16 位就能得到原图上的整数坐标。
 * 缩小倍率和放大时的裁切尺寸用 sin² 平滑衔接横、竖两套 PPA 档位。 */
enum { ONE = 1 << 16, TILE_ROWS = 16, TILE_COLS = 64 }; /* 每块最多 16 行采样点，每行 64 个点。快采时一个点涂满 2×2 个像素。 */
/**
 * @brief 记录整帧共用的裁切区、缩放和旋转系数。每一行的起点再由 roll_row() 单独计算。
 */
typedef struct {
    int w, h, start;       /* 裁切尺寸和首像素在原始 RGB565 帧内的下标 */
    int c, s, step;        /* 已计入缩放的余弦、正弦系数（Q16）。step 表示每隔 1 或 2 个像素取一次颜色。 */
} roll_map_t;
/**
 * @brief x、y 是这一行第一个采样点对应的原图选区坐标（Q16）。只处理编号从 left 到 right−1 的点。
 */
typedef struct { int x, y, left, right; } roll_row_t;
static roll_map_t previous_map; /* 只有采集任务使用，为新角度清除上一帧多出的边缘。 */

/**
 * @brief 由参数字构建逆映射表：裁切区、旋转系数、采样步长。
 * sin² 插值让横/竖档位随角度平滑过渡（0° 用横屏尺寸，90° 用竖屏尺寸）。
 *
 * @param value 参数字；step 采样步长（1=逐像素，2=2×2 块预览）
 * @return 逆映射表
 */
static roll_map_t roll_map(unsigned value, int step)
{
    const ptz_view_t *a = &landscape[value & 15], *b = &portrait[value & 15];
    float angle = ((int)(value >> 14) - 180) * (3.14159265f / 180.0f);
    float c = cosf(angle), s = sinf(angle), k = s * s; /* k=sin²θ：0°→0 用横屏表，90°→1 用竖屏表 */
    int w = (int)(a->width + (b->width - a->width) * k + .5f); /* 裁切宽随角度插值 */
    int h = (int)(a->height + (b->height - a->height) * k + .5f);
    int left = ((W - w) * (int)((value >> 4) & 31) + 10) / 20; /* 平移档 → 源坐标 */
    int top = ((H - h) * (20 - (int)((value >> 9) & 31)) + 10) / 20;
    /* 转过角度后，原图的两个边都可能贡献宽度和高度。取绝对值后相加，求出刚好包住旋转图的矩形。 */
    float width_ratio = (w * fabsf(c) + h * fabsf(s)) / W;   /* 旋转后包围盒与画布的比 */
    float height_ratio = (w * fabsf(s) + h * fabsf(c)) / H;
    float inverse = width_ratio > height_ratio ? width_ratio : height_ratio; /* 取较大者保证放得下 */
    if ((value & 15) < 4)
        inverse /= a->scale * (1.0f - k) / 16.0f + b->scale * k / 9.0f; /* 前四档还要再缩小。横竖屏分别以 16 和 9 为全图基准。 */
    return (roll_map_t){w, h, top * W + left,
                        (int)(ONE * inverse * c + (c < 0 ? -.5f : .5f)),   /* cos 系数(Q16，带四舍五入) */
                        (int)(ONE * inverse * s + (s < 0 ? -.5f : .5f)), step};
}

/**
 * @brief 沿输出行往右走，找出哪些采样点还在原图选区里。
 * 第 i 个点的坐标是 origin + i × delta。一次算出有效范围，内层循环就不必每个点都检查边界。
 *
 * @param origin 起点(Q16)；delta 步进(Q16)；limit 上界(Q16)
 * @param left/right 入出参：有效区间（收窄）
 * @return true=区间非空
 */
static inline bool clip_axis(int origin, int delta, int limit, int *left, int *right)
{
    /* 坐标递减时先把轴的方向反过来，后面仍可按递增处理。步长为零时整行共用同一个坐标。 */
    if (delta < 0) {
        origin = limit - 1 - origin;
        delta = -delta;
    }
    if (!delta) return (unsigned)origin < (unsigned)limit;
    if (origin >= limit) return false;
    /* 起点在左界外，向上取整算出要跳过多少步。结束位置记作最后一个合法点的编号加一。 */
    if (origin < 0) {
        int first = (delta - 1 - origin) / delta;
        if (*left < first) *left = first;
    }
    int end = (limit - 1 - origin) / delta + 1;
    if (*right > end) *right = end;
    return *left < *right;
}

/**
 * @brief 计算输出第 y 行对应的源坐标起点和有效采样区间。
 * 同一行各点以固定增量推进（旋转矩阵的线性性质），所以只需算起点。
 *
 * @param m 逆映射表；y 输出行号
 * @return 行采样信息（起点+区间）
 */
static inline roll_row_t roll_row(const roll_map_t *m, int y)
{
    int dx = m->step - W, dy = 2 * y + m->step - H; /* 采样点相对画布中心的偏移乘了 2，下方再除以 2，就能保留半个像素的位置 */
    roll_row_t row = {
        .x = m->w * (ONE / 2) + (dx * m->c + dy * m->s) / 2,
        .y = m->h * (ONE / 2) + (dy * m->c - dx * m->s) / 2,
        .left = 0, .right = W / m->step
    };
    /* 横纵坐标都在选区内才能取色。只要有一个方向完全越界，这一行就留黑。 */
    if (!clip_axis(row.x, m->c * m->step, m->w * ONE, &row.left, &row.right) ||
        !clip_axis(row.y, -m->s * m->step, m->h * ONE, &row.left, &row.right))
        row.left = row.right = 0;
    return row;
}

/**
 * @brief 擦除一行中"新有效区之外"的残留像素（保持黑边干净）。
 * 首次进入要覆盖全部黑边；连续转动只擦掉旧画面超出新有效区的部分。
 * 上一帧若按两行一组采样，奇数行也使用该组第一行的区间。
 *
 * @param dst 输出行首；y 行号；left/right 本行新的有效区间（像素单位）
 */
static void erase_margin(uint16_t *dst, int y, int left, int right)
{
    int first = 0, end = W;
    if (previous_map.step) {
        roll_row_t old = roll_row(&previous_map, y & -previous_map.step);
        first = old.left * previous_map.step;
        end = old.right * previous_map.step;
    }
    /* 只擦旧图露在新图左右两端的部分。每个像素两个字节，所以清空的字节数要乘 2。 */
    int l = left < end ? left : end, r = right > first ? right : first;
    if (first < l) memset(dst + first, 0, 2 * (l - first));
    if (r < end) memset(dst + r, 0, 2 * (end - r));
}

/**
 * @brief 处理非直角旋转，把整张图分成小块画在同一块画布上。
 * 每帧重算本帧的坐标关系。上帧的坐标表只用来判断哪些边缘要擦黑。
 * 先算每行能取色的范围，再集中处理相邻几行的一小段，减少来回读取远处的原图数据。
 * @param value 处理这张图时读取的整组取景设置。
 * @param src   原图首地址。一个 uint16_t 就是一个 RGB565 像素。结果写入 ptz_output。
 */
static __attribute__((optimize("O3"))) void draw_roll(unsigned value, const uint16_t *src)
{
    const int step = value == previous_frame ? 1 : 2; /* 取景变化的首帧 2×2 块快采，稳定后逐像素 */
    const roll_map_t m = roll_map(value, step);
    const bool changed = value != previous_frame || previous_map.step != step;
    const int du = m.c * step, dv = -m.s * step; /* 每输出一步的源坐标增量(Q16) */
    uint16_t *dst = (uint16_t *)ptz_output;
    src += m.start; /* 源指针移到裁切区左上角 */
    black_border_key = 0;
    for (int y = 0; y < H; y += TILE_ROWS * step) {
        roll_row_t rows[TILE_ROWS];
        int count = (H - y) / step;
        if (count > TILE_ROWS) count = TILE_ROWS;
        int first = W, end = 0;
        /* 第 1 步，逐行算有效区间并擦掉旧边缘。first 和 end 记住整块最左、最右的范围。 */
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
        /* 第 2 步，每次处理最多 64 个采样点。与本行有效范围没有交集就跳到下一行。 */
        for (int tile = first; tile < end; tile += TILE_COLS) {
            for (int j = 0; j < count; ++j) {
                const roll_row_t *r = &rows[j];
                int begin = tile > r->left ? tile : r->left;
                int stop = tile + TILE_COLS < r->right ? tile + TILE_COLS : r->right;
                if (stop <= begin) continue;
                int u = r->x + du * begin, v = r->y + dv * begin;
                uint16_t *line = dst + (y + j * step) * W;
                if (step == 2) {
                    /* 快采时每个 2×2 小块只取一次颜色。把颜色复制到整数的高低两半，一次就能写两个相邻像素。 */
                    uint32_t *pairs = (uint32_t *)line;
                    for (int i = begin; i < stop; ++i, u += du, v += dv) {
                        uint32_t p = src[(v >> 16) * W + (u >> 16)];
                        pairs[i] = pairs[W / 2 + i] = p | (p << 16); /* 同色复制 2×2 */
                    }
                } else {
                    for (int i = begin; i < stop; ++i, u += du, v += dv)
                        line[i] = src[(v >> 16) * W + (u >> 16)]; /* Q16 取整得源坐标 */
                }
            }
        }
    }
    previous_map = m;
}

/**
 * @brief 采集任务每帧调用的取景总入口：按角度分流到直通/PPA/逆映射三条路径。
 *
 * 流程：校验参数 → [非 90° 整数倍 → draw_roll] → [FULL_FRAME → 直通返回 src] →
 *       [其他 → transform(PPA)]。PPA 失败时仅复位仍未改变的请求，保留并发到达的新设置。
 *
 * @param src 源帧（2 字节对齐的 RGB565）；n 帧字节数
 * @param out 出参：JPEG 应读取的图像（直通=src，变换=ptz_output；失败=NULL）
 * @return ESP_OK 成功；其他错误丢弃当前帧。下一帧按当时的请求重新选路径。
 */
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
    /* 已切回直角或原图。下次再用任意角度旋转时，必须重新清理画布边缘。 */
    previous_map.step = 0;
    previous_frame = FULL_FRAME;
    if (value == FULL_FRAME) {
        *out = src; /* 直通：JPEG 直接读原始帧，零拷贝 */
        return ESP_OK;
    }
    esp_err_t rc = transform(value, src);
    if (rc != ESP_OK) {
        /* 仅当当前设置还等于出错时那一组，才恢复默认全图。若用户已改了设置，保留新值。 */
        bool reset = atomic_compare_exchange_strong(&ptz_request, &value, FULL_FRAME);
        ESP_LOGE("camera_ptz", "PPA failed rc=%d reset=%d", (int)rc, (int)reset);
        return rc;
    }
    *out = ptz_output;
    return ESP_OK;
}
