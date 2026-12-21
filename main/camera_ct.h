/* 新增标准相机终端请求。小端载荷由 EP0 持有，长度检查通过后才能交给处理函数。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { CT_PRIORITY=3, CT_ZOOM=0x0b, CT_PAN_TILT=0x0d, CT_ROLL=0x0f };
static inline bool camera_ct_handles(uint8_t entity, uint8_t selector)
{
    return entity==1 && (selector==CT_PRIORITY || selector==CT_ZOOM ||
                         selector==CT_PAN_TILT || selector==CT_ROLL);
}
int camera_ct_length(uint8_t selector, uint8_t request, uint16_t length);
int camera_ct_request(uint8_t selector, uint8_t request, uint8_t *data);
