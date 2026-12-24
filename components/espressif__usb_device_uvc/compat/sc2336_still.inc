/**
 * @file  sc2336_still.inc
 * @brief 处理电脑发来的 UVC 静态图请求。
 *
 * 【新人导读】SW2 先通知电脑，F3 由软件直接发起。两条路径最终都由主机请求一帧。
 * 这里用端点 0（EP0）收发控制参数。PROBE 协商格式，COMMIT 确认格式，TRIGGER 才申请拍照。
 * 小窗显示和文件保存由电脑完成。板端不单独缓存普通快门拍下的照片。
 */
/* UVC Method 2 复用 1080p 预览流。patch_tinyusb_video.py 生成的发送代码在新帧开始时
 * 取走并清除 pending，给这一帧的所有分包设置 STI 标记，电脑据此认出静态图。 */
#include <stdatomic.h>
#include "camera_service.h"
extern uint16_t sc2336_ep0_received(void);

static struct {
    uint8_t data[11]; /* EP0 的 SETUP 到 DATA 之间有效，独立于视频 PROBE 和发送区。 */
    atomic_bool pending; /* 仅标记下一帧。消费前重复置位会合并，不累计多张照片。 */
    atomic_uint probes, commits, triggers, cancels, submitted, completed, failed, rejected;
    atomic_uint last_request, last_value, last_length;
} still;

/**
 * @brief 供 J15 的 KEY4 查询读取设备端拍照进度，查询本身不会触发拍摄。
 * @param[out] out 调用方提供 16 个 32 位字。下标 3 是触发次数，7 是静态帧发送完成数。
 * 计数按字段读取，USB 任务可能在两次读取之间推进。是否显示、保存要由上位机核对。
 */
void camera_uvc_still_status(uint32_t out[16])
{
    const uint32_t stats[16] = {
        0x3459454Bu, still.probes, still.commits, still.triggers, still.cancels, still.pending,
        still.submitted, still.completed, still.failed, still.rejected,
        still.last_request, still.last_value, still.last_length, 0, 0, 0
    };
    memcpy(out, stats, sizeof(stats));
}

/**
 * @brief 先检查主机要求，再在数据收完后提交拍照指令。
 * @param port USB 控制器编号。
 * @param stage 当前控制传输阶段，SETUP 提供请求头，DATA 交付实际内容。
 * @param req 主机请求，包含控制项编号、方向和字节数。
 * @param stm 当前视频流，用于读取已经协商的单次传输上限。
 * @return VIDEO_ERROR_NONE 表示本阶段已处理。长度或参数有误时拒绝请求。
 */
static int sc2336_still_control(uint8_t port, uint8_t stage, tusb_control_request_t const *req,
                                videod_streaming_interface_t *stm)
{
    const unsigned sel = req->wValue >> 8;
    const bool trigger = sel == VIDEO_VS_CTL_STILL_IMAGE_TRIGGER;
    const bool write = req->bRequest == VIDEO_REQUEST_SET_CUR;
    uint8_t *p = still.data;
    /* 触发值只有 1 字节，静态图协商参数占 11 字节。这里的宽度是数据长度，与像素无关。 */
    const unsigned width = trigger ? 1 : sizeof(still.data);
    if (stage == CONTROL_STAGE_SETUP) {
        still.last_request = (sel << 8) | req->bRequest;
        still.last_length = req->wLength;
        /* 只接受视频流接口 1，控制项编号取 wValue 高字节，低字节必须为零。 */
        if (req->wIndex != 1 || (req->wValue & 255) || req->bmRequestType != (write ? 0x21 : 0xa1))
            goto invalid;
        unsigned length = width;
        memset(p, 0, sizeof(still.data));
        switch (req->bRequest) {
        case VIDEO_REQUEST_SET_CUR:
            break;
        case VIDEO_REQUEST_GET_INFO:
            length = 1;
            p[0] = 3; /* GET 与 SET */
            break;
        case VIDEO_REQUEST_GET_LEN:
            length = 2;
            p[0] = (uint8_t)width;
            break;
        case VIDEO_REQUEST_GET_CUR:
        case VIDEO_REQUEST_GET_MIN:
        case VIDEO_REQUEST_GET_MAX:
        case VIDEO_REQUEST_GET_DEF:
        case VIDEO_REQUEST_GET_RES:
            if (trigger) {
                if (req->bRequest == VIDEO_REQUEST_GET_CUR)
                    p[0] = atomic_load(&still.pending);
                else
                    p[0] =
                        req->bRequest == VIDEO_REQUEST_GET_MAX || req->bRequest == VIDEO_REQUEST_GET_RES;
            } else if (req->bRequest != VIDEO_REQUEST_GET_RES) {
                /* 前 3 字节是格式、尺寸和压缩档编号。本机只有一种格式和尺寸，不提供压缩档选择。
                 * 后两项各占 4 字节，依次声明整帧和单次传输的上限。实际 JPEG 字节数随画面变化。 */
                p[0] = p[1] = 1;
                uint32_t frame = CAMERA_FRAME_WIDTH * CAMERA_FRAME_HEIGHT * 2u;
                uint32_t payload = stm->max_payload_transfer_size;
                if (payload <= 2 || payload > CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE)
                    payload = CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE;
                memcpy(p + 3, &frame, 4);
                memcpy(p + 7, &payload, 4);
            }
            break;
        default:
            goto invalid;
        }
        if (req->wLength != length)
            goto invalid;
        return tud_control_xfer(port, req, p, (uint16_t)length) ? VIDEO_ERROR_NONE : VIDEO_ERROR_UNKNOWN;
    }
    if (stage != CONTROL_STAGE_DATA || !write)
        return VIDEO_ERROR_NONE;
    /* SETUP 只核对了声明的长度。实际收到短包时保留原有请求，避免把缺失的字节当成零。 */
    if (sc2336_ep0_received() != width)
        goto invalid;
    still.last_value = p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16);
    if (trigger) {
        if (p[0] > 1)
            goto invalid;
        if (p[0])
            ++still.triggers;
        else
            ++still.cancels;
        /* 1 表示等下一帧，0 只撤销仍在等待的请求。已经开始的传输会继续。 */
        atomic_store(&still.pending, p[0] != 0);
    } else {
        /* PROBE 允许主机以零请求默认格式。只有格式 1、尺寸 1 可提交。 */
        if (p[0] > 1 || p[1] > 1 || p[2] > 1)
            goto invalid;
        if (sel == VIDEO_VS_CTL_STILL_PROBE)
            ++still.probes;
        else {
            if (!p[0] || !p[1])
                goto invalid;
            ++still.commits;
        }
    }
    return VIDEO_ERROR_NONE;
invalid:
    ++still.rejected;
    return VIDEO_ERROR_INVALID_REQUEST;
}
