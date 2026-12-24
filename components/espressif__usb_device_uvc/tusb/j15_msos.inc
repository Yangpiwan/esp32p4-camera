/**
 * @file  j15_msos.inc
 * @brief 让 Windows 识别相机与维护接口。
 *
 * 【新人导读】接口 0 和 1 负责视频及拍照。接口 2 负责维护，查询按键状态不会触发快门。
 */
/* Windows 枚举 J15 时通过 BOS 查询各功能。摄像头占用接口 0、1，升级使用接口 2。 */
enum {
    J15_MS_CODE = 0x21,
    J15_MS_UVC_LEN = 8 + 84,
    J15_MS_UPDATE_LEN = 8 + 20 + 132,
    J15_MS_CONFIG_LEN = 8 + J15_MS_UVC_LEN + J15_MS_UPDATE_LEN,
    J15_MS_SET_LEN = 10 + J15_MS_CONFIG_LEN,
};
const uint8_t j15_msos[] = {
    10,0, 0,0, 0,0,3,6, U16_TO_U8S_LE(J15_MS_SET_LEN),
    8,0, 1,0, 0,0, U16_TO_U8S_LE(J15_MS_CONFIG_LEN),

    /* IAD 首接口 0 向 Windows 声明方法 2 的拍照引脚。属性名含 UTF-16LE 终止符。 */
    8,0, 2,0, ITF_NUM_VIDEO_CONTROL,0, U16_TO_U8S_LE(J15_MS_UVC_LEN),
    84,0, 4,0, 4,0, 70,0,
    'U',0, 'V',0, 'C',0, '-',0, 'E',0, 'n',0, 'a',0, 'b',0, 'l',0, 'e',0,
    'D',0, 'e',0, 'p',0, 'e',0, 'n',0, 'd',0, 'e',0, 'n',0, 't',0,
    'S',0, 't',0, 'i',0, 'l',0, 'l',0, 'P',0, 'i',0, 'n',0,
    'C',0, 'a',0, 'p',0, 't',0, 'u',0, 'r',0, 'e',0, 0,0,
    4,0, 1,0,0,0,  /* UVC-EnableDependentStillPinCapture，REG_DWORD 值为 1。 */

    /* 仅接口 2 绑定原 WinUSB 兼容 ID 和升级工具识别的 GUID。 */
    8,0, 2,0, ITF_NUM_UPDATE,0, U16_TO_U8S_LE(J15_MS_UPDATE_LEN),
    20,0, 3,0, 'W','I','N','U','S','B',0,0, 0,0,0,0,0,0,0,0,
    132,0, 4,0, 7,0, 42,0,
    'D',0, 'e',0, 'v',0, 'i',0, 'c',0, 'e',0, 'I',0, 'n',0, 't',0, 'e',0, 'r',0, 'f',0, 'a',0, 'c',0, 'e',0, 'G',0, 'U',0, 'I',0, 'D',0, 's',0, 0,0,
    80,0,
    '{',0, '1',0, '0',0, '2',0, 'E',0, '2',0, '7',0, 'E',0, '4',0, '-',0, 'B',0, '8',0, '9',0, '6',0, '-',0, '4',0, '5',0, 'E',0, '9',0, '-',0, 'A',0, '2',0, 'F',0, 'D',0, '-',0, '6',0, '2',0, '5',0, '2',0, '1',0, 'C',0, '0',0, '4',0, 'B',0, '8',0, '0',0, '9',0, '}',0, 0,0, 0,0
};
const uint8_t j15_bos[] = {
    TUD_BOS_DESCRIPTOR(33, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(sizeof(j15_msos), J15_MS_CODE)
};
_Static_assert(sizeof(j15_msos)==J15_MS_SET_LEN && sizeof(j15_bos)==33, "MS OS 2.0");
/* 系统查询能力时返回常驻描述符。 */
const uint8_t *tud_descriptor_bos_cb(void) { return j15_bos; }
/* Windows 查询描述符、预览状态、RGB 和电源使用 EP0。固件数据只走原批量端点。 */
bool tud_vendor_control_xfer_cb(uint8_t port,uint8_t stage,const tusb_control_request_t *req)
{
#ifdef ESP_PLATFORM
    extern bool j15_preview_query(uint8_t op,uint32_t at,uint8_t *buf);
    extern bool j15_sdk_query(uint8_t op, uint32_t at, uint8_t *buf);
    extern const uint8_t *camera_sdk_chunk(uint16_t ticket, uint16_t index, uint16_t length);
    extern const uint8_t *camera_keys_chunk(uint16_t ticket, uint16_t index, uint16_t length);
    extern uint16_t sc2336_ep0_received(void);
    static uint8_t data[96];
    /* SC2336 SDK 控制面板只走接口 2 的设备请求，视频仍归原版 AMCAP。 */
    if (req->bmRequestType==0xc0 && (req->bRequest==0x65 || req->bRequest==0x67) && req->wLength && req->wLength<=4096) {
        if (stage!=CONTROL_STAGE_SETUP) return true;
        const uint8_t *part=req->bRequest==0x67 ?
            camera_keys_chunk(req->wIndex,req->wValue,req->wLength) :
            camera_sdk_chunk(req->wIndex,req->wValue,req->wLength);
        return part && tud_control_xfer(port,req,(void *)part,req->wLength);
    }
    if (req->bmRequestType==0xc0 && (req->bRequest==0x62 || req->bRequest==0x64 || req->bRequest==0x66) &&
        req->wLength==sizeof(data) && !req->wIndex) {
        if (stage!=CONTROL_STAGE_SETUP) return true;
        return j15_sdk_query(req->bRequest-0x50,req->wValue,data) && tud_control_xfer(port,req,data,sizeof(data));
    }
    /* 只有收到完整 OUT 数据才确认已存盘或触发软件试拍。 */
    if (req->bmRequestType==0x40 && !req->wValue && !req->wIndex &&
        ((req->bRequest==0x68 && req->wLength==12) || ((req->bRequest==0x69 || req->bRequest==0x6a) && req->wLength==8))) {
        if (stage==CONTROL_STAGE_SETUP) return tud_control_xfer(port,req,data,req->wLength);
        return stage!=CONTROL_STAGE_DATA || (sc2336_ep0_received()==req->wLength &&
               j15_sdk_query(req->bRequest-0x50,0,data));
    }
    if (req->bmRequestType==0x40 && req->bRequest==0x63 && req->wLength==17 && !req->wValue && !req->wIndex) {
        if (stage==CONTROL_STAGE_SETUP) return tud_control_xfer(port,req,data,17);
        return stage!=CONTROL_STAGE_DATA || (sc2336_ep0_received()==17 && j15_sdk_query(19,0,data));
    }
    if (req->bmRequestType==0xc0 && req->wLength==sizeof(data) &&
        (req->bRequest==0x51 || req->bRequest==0x59 || req->bRequest==0x61)) {
        if (stage!=CONTROL_STAGE_SETUP) return true;
        uint32_t seq=req->wValue | ((uint32_t)req->wIndex<<16);
        return j15_preview_query(req->bRequest-0x50,seq,data) && tud_control_xfer(port,req,data,sizeof(data));
    }
    if (req->bmRequestType==0x40 && req->bRequest==0x5a && req->wLength==3 && !req->wIndex && !req->wValue) {
        if (stage==CONTROL_STAGE_SETUP) {
            data[0]=data[1]=data[2]=255;
            return tud_control_xfer(port,req,data,3);
        }
        return stage!=CONTROL_STAGE_DATA || (sc2336_ep0_received()==3 && j15_preview_query(10,0,data));
    }
#endif
    if (req->bmRequestType!=0xc0 || req->bRequest!=J15_MS_CODE || req->wIndex!=7 || req->wValue!=0) return false;
    return stage!=CONTROL_STAGE_SETUP || tud_control_xfer(port,req,(void *)j15_msos,sizeof(j15_msos));
}
