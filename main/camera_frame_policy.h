/* 采集端调用的 JPEG 大小检查和重编码策略。函数只读输入，不保存图像地址。 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 长度均为字节。size 是本帧有效长度，capacity 是允许使用的缓冲容量。
 * reserve 是另留的附加数据空间，本版传 0。二者合计还须满足单帧 USB 预算 budget。
 * true 只说明长度与首尾标记合法，JPEG 内容能否解码由接收端另查。 */
bool camera_jpeg_publishable(const uint8_t *jpeg, size_t size, size_t capacity,
                             size_t reserve, size_t budget);

/* 给出下一次尝试的质量档位。降至 8 后由调用者停止重试。 */
unsigned camera_jpeg_lower_quality(unsigned current);
