/* 将 UVC 1.1 终端和处理单元的控制请求转给图像驱动。本模块不持有图像。 */
#include "camera_iq.h"
#ifdef SC2336_NATIVE_UVC
#include "camera_ct.h"
#endif
#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "camera_profile.h"
#endif
/* 新镜像试运行期间，主机至少成功读过一次锐度当前值。 */
atomic_bool j15_read_sharp;
enum { SET_CUR=1, GET_CUR=0x81, GET_MIN, GET_MAX, GET_RES, GET_LEN, GET_INFO, GET_DEF };
typedef struct {
    uint8_t entity, selector, bytes;
    int32_t min, max, step, initial;
} iq_spec_t;

/* 亮度有符号。色温用 K，曝光用 100 µs。AE 的 RES 是支持模式的位图。 */
static const iq_spec_t spec[IQ_COUNT] = {
    [IQ_LIGHT]    = {3, 0x02, 2, -128,127,   1, IQ_DEFAULT_BRIGHTNESS},
    [IQ_CONTRAST] = {3, 0x03, 2,   0, 255,   1, IQ_DEFAULT_CONTRAST},
    [IQ_SAT]      = {3, 0x07, 2,   0, 255,   1, IQ_DEFAULT_SATURATION},
    [IQ_SHARP]    = {3, 0x08, 2,   0, 255,   1, IQ_DEFAULT_SHARPNESS},
    [IQ_WB]       = {3, 0x0a, 2,2600,10000, 100, IQ_DEFAULT_WB_K},
    [IQ_AWB]      = {3, 0x0b, 1,   0,   1,   1, IQ_DEFAULT_AWB},
    [IQ_EXPOSURE] = {1, 0x04, 4,   3, 331,   1, IQ_DEFAULT_EXPOSURE},
    [IQ_AE]       = {1, 0x02, 1,   1,   8,   9, IQ_DEFAULT_AE_MODE},
    /* UVC 色调单位为 0.01°。P4 每步 1°。Gamma 100 保持原曲线。增益值为驱动菜单序号。 */
    [IQ_HUE]      = {3, 0x06, 2,-18000,18000,100,0},
    [IQ_GAMMA]    = {3, 0x09, 2, 1, 500, 1, 100},
    [IQ_GAIN]     = {3, 0x04, 2, 0, 192, 1, 0}
};

/* 工频和逆光用同一份已成功生效的配置，自动算法重建失败时保留旧读数。 */
static atomic_uint meter = CAMERA_METER_DEFAULT;
uint8_t camera_meter_read(void) { return (uint8_t)atomic_load(&meter); }
int camera_meter_apply(uint8_t encoded)
{
    if ((encoded >> 2)>CAMERA_BACKLIGHT_MAX || (encoded & 3)==3) return IQ_RANGE;
    if (camera_meter_read()==encoded) return IQ_OK;
#ifdef SC2336_NATIVE_UVC
    extern int camera_isp_meter_set(int frequency, int backlight);
    const int hz[] = {0,50,60};
    if (camera_isp_meter_set(hz[encoded & 3],encoded >> 2)!=0) return IQ_BUSY;
#else
    return IQ_BUSY;
#endif
    atomic_store(&meter,encoded);
    return IQ_OK;
}

static const iq_spec_t metering[2]={
    {3,1,2,0,CAMERA_BACKLIGHT_MAX,1,0}, {3,5,1,0,2,1,CAMERA_METER_DEFAULT}
};
static const iq_spec_t *control_spec(int i)
{
    return i<IQ_COUNT ? &spec[i] : &metering[i-IQ_COUNT];
}

/* 设备端恢复和主机写入共用 UVC 原始值规则。 */
int32_t camera_iq_default(int i) {return spec[i].initial;}
bool camera_iq_valid(int i,int32_t v)
{
    if (i<0 || i>=IQ_COUNT || v<spec[i].min || v>spec[i].max) return false;
    return i==IQ_AE ? (v==1 || v==8) : (v-spec[i].min)%spec[i].step==0;
}

/* 查找后只用本地已知的字节数，错误的主机长度不能扩大缓冲。 */
static int lookup(uint8_t e, uint8_t s)
{
    for (int i=0; i<IQ_COUNT; i++) if (spec[i].entity==e && spec[i].selector==s) return i;
    if (e==3 && s==1) return IQ_COUNT;
    if (e==3 && s==5) return IQ_COUNT+1;
    return -1;
}

/* 在接收 OUT 数据包前验证实体、方向对应的请求和精确负载长度。 */
int iq_length(uint8_t e, uint8_t s, uint8_t request, uint16_t length)
{
#ifdef SC2336_NATIVE_UVC
    if (camera_ct_handles(e,s)) return camera_ct_length(s,request,length);
    if (e==4) return camera_xu_length(s,request,length);
#endif
    int i=lookup(e,s);
    if (i<0) return (e==1 || e==3) ? IQ_SELECTOR : IQ_ENTITY;
    if (request!=SET_CUR && (request<GET_CUR || request>GET_DEF)) return IQ_BAD_REQUEST;
    int bytes=request==GET_INFO ? 1 : request==GET_LEN ? 2 : control_spec(i)->bytes;
    return length==bytes ? IQ_OK : IQ_BAD_REQUEST;
}

/* 按 USB 小端序读写，绝不把未处理的 SET_CUR 回显为成功。 */
int iq_request(uint8_t e, uint8_t s, uint8_t request, uint16_t length, uint8_t *data)
{
    int err=iq_length(e,s,request,length);
    if (err) return err;
    if (!data) return IQ_BAD_REQUEST;
#ifdef SC2336_NATIVE_UVC
    if (camera_ct_handles(e,s)) return camera_ct_request(s,request,data);
    if (e==4) return camera_xu_request(s,request,data);
#endif
    int id=lookup(e,s);
    const iq_spec_t *item=control_spec(id);
    int32_t v=0;
    switch (request) {
    case SET_CUR: {
        uint32_t u=0;
        for (int j=0; j<length; ++j) u |= (uint32_t)data[j] << (8*j);
        v=(id==IQ_LIGHT || id==IQ_HUE) ? (int16_t)u : (int32_t)u;
        if (id>=IQ_COUNT) {
            if (v<item->min || v>item->max) return IQ_RANGE;
#ifdef ESP_PLATFORM
            if (!profile_begin_edit()) return IQ_BUSY;
#endif
            uint8_t old=camera_meter_read();
            uint8_t next=s==1 ? (old&3)|((unsigned)v<<2) : (old&~3u)|(unsigned)v;
            err=camera_meter_apply(next);
#ifdef ESP_PLATFORM
            profile_end_edit(err==IQ_OK && old!=next);
#endif
            return err;
        }
        if (!camera_iq_valid(id,v)) return IQ_RANGE;
        if (id==IQ_EXPOSURE || id==IQ_WB) {
            int32_t mode;
            err=camera_iq_access(id==IQ_WB ? IQ_AWB : IQ_AE,false,&mode);
            if (err) return err;
            if (id==IQ_WB ? mode!=0 : mode!=1) return IQ_AUTO;
        }
#ifdef ESP_PLATFORM
        if (!profile_begin_edit()) return IQ_BUSY;
#endif
        /* Windows 图像页恢复默认时会单独写增益 0。自动时保留 AGC 和低照许可，
         * 读回仍给实际档位。需要固定在零档时，先切手动曝光再写零。 */
        if (id==IQ_GAIN && v==0) {
            int32_t mode;
            err=camera_iq_access(IQ_AE,false,&mode);
            if (err || mode!=1) {
#ifdef ESP_PLATFORM
                profile_end_edit(false);
#endif
                return err;
            }
        }
        err=camera_iq_access((iq_control_t)id,true,&v);
#ifdef ESP_PLATFORM
        profile_end_edit(err==IQ_OK);
#endif
        return err;
    }
    case GET_CUR:
        if (id>=IQ_COUNT) {
            uint8_t live=camera_meter_read();
            v=s==1 ? live>>2 : live&3;
            break;
        }
        err=camera_iq_access((iq_control_t)id,false,&v);
        if (err) return err;
        if (id==IQ_SHARP) atomic_store(&j15_read_sharp,true);
        break;
    case GET_MIN: v=item->min;break;
    case GET_MAX:
        v=item->max;
#ifdef SC2336_NATIVE_UVC
        /* 低照度只在自动时允许跨越 30 fps 快门上限。 */
        if (id==IQ_EXPOSURE) {
            int32_t enabled;
            int32_t mode=1;
            if (camera_low_light(false,&enabled)==IQ_OK && enabled &&
                camera_iq_access(IQ_AE,false,&mode)==IQ_OK && mode!=1) v=665;
        }
#endif
        break;
    case GET_RES: v=item->step;break;
    case GET_DEF: v=item->initial;break;
    case GET_LEN: v=item->bytes;break;
    case GET_INFO:
        v=id==IQ_AE ? 11 : 3; /* D0 允许读，D1 允许写，D2 表示自动模式正在接管。 */
        if (id==IQ_EXPOSURE || id==IQ_GAIN || id==IQ_WB) {
            int32_t mode;
            err=camera_iq_access(id==IQ_WB ? IQ_AWB : IQ_AE,false,&mode);
            if (err) return err;
            v|=8; /* D3 配合 VC 中断端点，自动值和模式变化可通知主机。 */
            if (id==IQ_WB ? mode!=0 : id==IQ_EXPOSURE && mode!=1) v|=4;
        }
        break;
    default:return IQ_BAD_REQUEST;
    }
    for (int j=0; j<length; ++j) data[j]=(uint8_t)((uint32_t)v >> (j*8));
    return IQ_OK;
}
