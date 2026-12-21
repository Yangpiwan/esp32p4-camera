/* UVC 扩展单元 4。标准驱动用 GUID 和连续选择器访问板内 SDK。
 * 不改 JPEG，也不占用任何标准图像参数。硬件只由已有板级服务采样。 */
#include "camera_iq.h"
#include "sc2336_p4.h"
#include "sc2336_vc_status.h"
#include <string.h>

enum { TEMP=1, VOLTAGE, RGB_TRIM, RESET_IQ, STORAGE, CURRENT, NOTIFY_COUNTS, LAST_SATURATION };
enum { SET_CUR=1, GET_CUR=0x81, GET_MIN, GET_MAX, GET_RES, GET_LEN, GET_INFO, GET_DEF };
static const uint8_t sizes[] = {0,4,4,3,1,4,4,4,1};

/* XU 最大载荷为 4 字节，在 SETUP 拒绝未实现的请求、只读写入和长度错误。 */
int camera_xu_length(uint8_t s, uint8_t req, uint16_t len)
{
    if (!s || s>=sizeof(sizes)) return IQ_SELECTOR;
    if (req==SET_CUR ? (s!=RGB_TRIM && s!=RESET_IQ) : (req<GET_CUR || req>GET_DEF))
        return IQ_BAD_REQUEST;
    return len==(req==GET_LEN ? 2 : req==GET_INFO ? 1 : sizes[s]) ? IQ_OK : IQ_BAD_REQUEST;
}

/* 返回原始读数和状态码，不将缺测冒充零度、零伏。所有多字节字段按小端传输。 */
static int telemetry(uint8_t s, uint8_t *data)
{
    uint32_t word=0;
    if (s==TEMP) {
        sc2336_temperature_t t={0};
        sc2336_result_t rc=sc2336_p4_temperature(&t);
        if (rc==SC2336_BUSY) t.state=SC2336_TEMP_STARTING;
        else if (rc!=SC2336_OK) t.state=SC2336_TEMP_ERROR;
        word=((uint32_t)t.state<<16)|(uint16_t)t.tenths_c;
    } else if (s==STORAGE) {
        word=sc2336_p4_profile_flags();
    } else if (s==NOTIFY_COUNTS) {
        /* 两个小端 uint16_t，依次为白平衡和曝光通知的成功次数。只读，不清零。 */
        word=camera_uvc_status_counts();
    } else {
        sc2336_power_t p={0};
        sc2336_result_t rc=sc2336_p4_power(0,&p);
        if (rc==SC2336_BUSY) p.state=SC2336_POWER_STARTING;
        else if (rc!=SC2336_OK) p.state=SC2336_POWER_ADC_ERROR;
        word=((uint32_t)p.state<<16)|(s==VOLTAGE ? p.mv : p.ma);
    }
    memcpy(data,&word,4);
    return IQ_OK;
}

/* 已通过长度检查。RGB 单次写三个通道，复位是瞬时命令，读回始终为零。 */
int camera_xu_request(uint8_t s, uint8_t req, uint8_t *data)
{
    if (req==SET_CUR) {
        sc2336_result_t rc;
        if (s==RESET_IQ) {
            if (*data!=1) return IQ_RANGE;
            rc=sc2336_p4_restore();
        } else if (s==RGB_TRIM) {
            sc2336_rgb_t rgb={data[0],data[1],data[2]};
            rc=sc2336_p4_set_rgb(&rgb);
        } else return IQ_BAD_REQUEST;
        return rc==SC2336_OK ? IQ_OK : rc==SC2336_AUTO ? IQ_AUTO : rc==SC2336_RANGE ? IQ_RANGE : IQ_BUSY;
    }
    if (req!=GET_LEN && req!=GET_INFO) memset(data,0,sizes[s]);
    if (req==GET_LEN) { data[0]=sizes[s]; data[1]=0; }
    else if (req==GET_INFO) data[0]=(s==RGB_TRIM || s==RESET_IQ) ? 3 : 1;
    else if (req==GET_CUR) {
        if (s==LAST_SATURATION) { data[0]=camera_last_saturation(); return IQ_OK; }
        if (s==RGB_TRIM) return camera_rgb(data,false);
        if (s!=RESET_IQ) return telemetry(s,data);
    } else if (s==LAST_SATURATION) {
        data[0]=req==GET_MAX ? 255 : req==GET_DEF ? IQ_DEFAULT_SATURATION : 1;
    } else if (s==RGB_TRIM) {
        memset(data,req==GET_MAX ? 100 : req==GET_DEF ? 50 : req==GET_RES ? 1 : 0,3);
    } else if (req==GET_MAX) {
        memset(data,s==RESET_IQ ? 1 : 255,sizes[s]);
    } else if (req==GET_RES) {
        data[0]=1;
        if (s==NOTIFY_COUNTS) data[2]=1;
    }
    return IQ_OK;
}
