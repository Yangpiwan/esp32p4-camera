/* 仅处理 VC 实体请求。SET 缓冲跨 EP0 的 SETUP 和 DATA 持有，不复用视频帧内存。 */
#include "camera_iq.h"
extern uint16_t sc2336_ep0_received(void);

/* 处理电脑对相机终端和图像参数的读写。读请求在 SETUP 阶段准备数据，
 * 写请求要等 DATA 阶段收齐字节才修改设置。IQ_OK 只表示本阶段已处理。 */
static int sc2336_entity_request(uint8_t port, uint8_t stage, tusb_control_request_t const *req)
{
    /* CT_PANTILT_ABSOLUTE 同时承载两个小端有符号 32 位角秒值。 */
    static uint8_t payload[8];
    const uint8_t entity=TU_U16_HIGH(req->wIndex), selector=TU_U16_HIGH(req->wValue);
    const bool write=req->bRequest==VIDEO_REQUEST_SET_CUR;
    if (req->wLength>sizeof(payload)) return IQ_BAD_REQUEST;
    if ((req->wValue & 0xff) || req->bmRequestType!=(write ? 0x21 : 0xa1)) return IQ_BAD_REQUEST;
    if (stage==CONTROL_STAGE_SETUP) {
        int rc=iq_length(entity,selector,req->bRequest,req->wLength);
        if (rc) return rc;
        memset(payload,0,sizeof(payload));
        if (!write) {
            rc=iq_request(entity,selector,req->bRequest,req->wLength,payload);
            if (rc) return rc;
        }
        return tud_control_xfer(port,req,payload,req->wLength) ? IQ_OK : IQ_BUSY;
    }
    if (write && stage==CONTROL_STAGE_DATA) {
        if (sc2336_ep0_received()!=req->wLength) return IQ_BAD_REQUEST;
        return iq_request(entity,selector,req->bRequest,req->wLength,payload);
    }
    return IQ_OK;
}
