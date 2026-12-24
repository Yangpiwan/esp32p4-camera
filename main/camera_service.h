/**
 * @file  camera_service.h
 * @brief 把摄像头连续拍到的图压缩成 JPEG，供电脑预览和取单张图片。
 *
 * 【新人导读】第一次读，按使用顺序找这三个函数。
 *   app_main() 调用 camera_service_start()，先试拍，再启动后台采集任务。
 *   电脑打开或关闭预览时，camera_uvc.c 调用 camera_service_set_streaming()。
 *   USB 模块要发下一张图时，调用 camera_service_copy_latest() 取副本。
 *
 * 预览区只保留最新一张压缩图，电脑取图较慢时会跳过中间几张，避免预览越积越慢。
 * SW2 和 F3 都经 UVC 取静态图。下方的 camera_sdk_snapshot() 给独立诊断命令使用。
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* 前三项与 SC2336 选定的拍摄模式一致。后三项是本工程给图片内存、发送大小和等图时间定的限制。 */
#define CAMERA_FRAME_WIDTH 1920u  /* 帧宽（像素） */
#define CAMERA_FRAME_HEIGHT 1080u /* 帧高（像素） */
#define CAMERA_TARGET_FPS 30u     /* 目标每秒 30 张。实际每秒收到多少张，需在电脑端计数 */
#define CAMERA_JPEG_CAPACITY (1024u * 1024u) /* 编码和最新帧发布各可用 1 MiB，诊断快照另按发送上限分配。 */
#define CAMERA_USB_JPEG_BUDGET 225280u /* 允许发布的单帧上限 220 KiB（USB 单帧预算），小于缓冲容量。 */
#define CAMERA_FRAME_WAIT_MS 45u /* UVC 取帧时等待"互斥锁+新帧通知"共用的毫秒预算。 */

/**
 * @brief 随图片一起复制的两项信息。序号用来识别重复图片，时间用来判断图片是否太旧。
 */
typedef struct {
    uint32_t sequence; /* 每次成功取出 CSI 缓冲加一，含预热帧和随后被拒的帧，允许回绕(溢出归零)。 */
    int64_t captured_us; /* 驱动交出图像时的板上时间，单位微秒。用它计算经过多久，无法推算曝光起点。 */
} camera_frame_info_t;

/**
 * @brief 上电调用一次：打开摄像头接收接口（CSI），分配内存，试拍通过后再启动采集任务。
 * @return ESP_OK 表示首张 JPEG 通过边界检查且采集任务已创建，尚未验证电脑收图。
 *         失败时返回对应的错误码。部分资源可能已分配，排除故障后复位再试。
 */
esp_err_t camera_service_start(void);

/**
 * @brief 每次开启或停止 USB 预览时更新编号，防止把上一次拍的图带进这次预览。
 * @param active true 开始新一轮预览，false 停止向 UVC 供图。CSI 持续采集，
 *               停流后仍可为显式 SHOT 诊断请求单独编码一帧。
 */
void camera_service_set_streaming(bool active);

/**
 * @brief 供 J15 读取原有 KEY3 状态页。实时预览持续更新，旧定格时序字段均为零。
 * @param out 调用者准备的 16 个 32 位整数。下标 0 为 KEY3 标识，
 *            下标 14、15 为最近复制给 UVC 的帧序号和当前会话号。服务未就绪时只填标识。
 */
void camera_review_timing(uint32_t out[16]);

/**
 * @brief 给 USB 视频模块（UVC）复制一张本次预览尚未取过的最新图片。
 *
 * @param buffer   UVC 持有的接收缓冲。复制成功后由它安排发送，采集端不再访问这个副本。
 * @param capacity 缓冲容量（字节），小于帧长会返回 0
 * @param info     出参：帧序号和采集时刻
 * @return 实际复制的字节数；0 = 未就绪/停流/换会话/容量不足/等待超时（此时不要发送上次的内容）
 */
size_t camera_service_copy_latest(uint8_t *buffer, size_t capacity, camera_frame_info_t *info);

/**
 * @brief J15 SDK 专用：把当前最新帧做一份独立快照（不消耗 UVC 的新帧通知）。
 * @param meta 接收 4 个 32 位整数，依次是帧序号、字节数、票号和整张图的 CRC32 校验值
 * @return true 表示可以调用 camera_sdk_chunk() 读图。false 表示取图失败，旧快照也已失效。
 */
bool camera_sdk_snapshot(uint32_t meta[4]);

/**
 * @brief J15 SDK 专用：通过 USB 控制端点（EP0）依次读取同一张快照的各个部分。
 * @param ticket camera_sdk_snapshot 给出的取票号
 * @param index  从 0 开始的块序号，每块最长 4096 字节
 * @param length 期望读取的字节数（末块按实际剩余校验）
 * @return 成功时借用快照内存，调用者不能释放，也不能跨下次快照请求保留指针。
 *         票号、预览状态、时限或读取范围不符时返回 NULL。
 */
const uint8_t *camera_sdk_chunk(uint16_t ticket, uint16_t index, uint16_t length);
