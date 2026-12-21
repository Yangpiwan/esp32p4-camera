/* 接收编码器报告的有效长度和容量，帮助采集任务决定是否需重编或拒收。 */
#include "camera_frame_policy.h"

/* 从默认质量 72 开始，依次降至 56、40、24、16、8，最多六次编码包含首试。 */
unsigned camera_jpeg_lower_quality(unsigned current)
{
    if (current > 72) return 72;
    if (current > 24) return current - 16;
    if (current > 16) return current - 8;
    return 8;
}

/* 在读取首尾字节之前排除空指针、短帧、越界和单帧预算不足。 */
bool camera_jpeg_publishable(const uint8_t *jpeg, size_t size, size_t capacity,
                             size_t reserve, size_t budget)
{
    /* 先确认减法不会下溢，再比较剩余容量，避免直接相加发生整数回绕。 */
    if (!jpeg || size < 4 || size > capacity || reserve > capacity - size) return false;
    if (size > budget || reserve > budget - size) return false;
    /* JPEG 的起始标记为 FF D8，结束标记为 FF D9，中间的压缩数据在此处不解码。 */
    return jpeg[0] == 0xff && jpeg[1] == 0xd8 && jpeg[size - 2] == 0xff && jpeg[size - 1] == 0xd9;
}
