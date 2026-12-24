/**
 * @file  camera_frame_policy.c
 * @brief 计算下一档 JPEG 压缩质量，检查压缩后图片的大小和格式。
 *
 * 【新人导读】例如，一张图压缩后有 230 KiB，能放进 1 MiB 的工作区，却超过了每张 220 KiB
 * 的发送上限。采集任务会尝试降低质量重新压缩。直接把尾部截掉会破坏图片。
 * 如果之后拍摄的图片连续多帧都足够小，就会试着调回较高的质量，保留更多细节。
 */
#include "camera_frame_policy.h"

/**
 * @brief 这张图太大或编码器状态异常时，给采集任务算出下一次要用的质量档位。
 *
 * 从默认值出发，依次为 72、56、40、24、16、8。前面每次减 16，最后两步每次减 8。
 * 调用者负责限制重试次数，降到 8 后不再降低。
 *
 * @param current 上一次编码所用的档位。超过 72 时先回到 72。
 * @return 下一次编码可用的质量值。传入 8 时仍返回 8。
 */
unsigned camera_jpeg_lower_quality(unsigned current)
{
    if (current > 72) return 72;
    if (current > 24) return current - 16;
    if (current > 16) return current - 8;
    return 8;
}

/**
 * @brief 统计留有足够空间的连续预览帧，决定下一帧能否试用高一档的 JPEG 质量。
 *
 * 例如，当前用 56 档，单帧允许发送 220 KiB。连续 90 张都不超过 143 KiB 后，
 * 第 91 张才从 72 档开始压缩。如果试升后超过 220 KiB，采集任务会降档重编这张图。
 *
 * @param current 本张图实际使用的质量档位
 * @param bytes 本张 JPEG 通过检查后的有效长度（字节）
 * @param budget 单帧 USB 发送预算（字节）
 * @param stable 采集任务持有的连续帧计数指针，须有效。条件中断或试升时清零。
 * @return 下一帧的首试质量，保持当前档位或升一级。已编码的图片不变。
 */
unsigned camera_jpeg_recover(unsigned current, size_t bytes, size_t budget, unsigned *stable)
{
    /* 72 已是最高档。下一级试升要求每张图片至多占预算的 65%，等于上限也算一张。 */
    if (current>=72 || !bytes || bytes>budget*65u/100u) {
        *stable=0;
        return current;
    }
    /* 第 90 张仍按原档发送。清零后到新档重新计数，防止下一帧连续跳两档。 */
    if (++*stable<90) return current;
    *stable=0;
    /* 从最低档 8 逐级升回 16、24、40、56、72，与降档顺序相反。 */
    return current<24 ? current+8 : current+16;
}

/**
 * @brief 准备把图片交给 USB 时，先确认能安全读取，再检查是否符合发送限制。
 *
 * 开头和结尾的标记各占 2 字节。连 4 字节都没有的图片，不能继续按下标读取。
 *
 * @param jpeg     JPEG 数据起始地址
 * @param size     本帧有效字节数（至少 4 字节才能放下两对首尾标记）
 * @param capacity 缓冲区容量（字节）
 * @param reserve  另留的附加空间（字节），本版传 0
 * @param budget   单帧 USB 预算（字节）
 * @return true = 可发布；false = 有问题应拒收
 */
bool camera_jpeg_publishable(const uint8_t *jpeg, size_t size, size_t capacity,
                             size_t reserve, size_t budget)
{
    /* 先确认 size 没超过容量，再算还剩多少字节。这样能避免两个很大的无符号数相加后溢出变小。 */
    if (!jpeg || size < 4 || size > capacity || reserve > capacity - size) return false;
    /* 同样还要给附加数据留位置。当前视频没有附加数据，调用处的 reserve 为 0。 */
    if (size > budget || reserve > budget - size) return false;
    /* JPEG 的起始标记为 FF D8，结束标记为 FF D9，中间的压缩数据在此处不解码。 */
    return jpeg[0] == 0xff && jpeg[1] == 0xd8 && jpeg[size - 2] == 0xff && jpeg[size - 1] == 0xd9;
}
