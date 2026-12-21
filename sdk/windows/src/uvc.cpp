// 路径由已经取得权限的宿主传入。仅发相机的类控制请求，VC 接口编号来自活动描述符。
#include "wire.h"
#include "allocation.h"
struct Usb { CameraTransfer tx; void *user; uint8_t vc; int32_t last; };
static int request(void *obj,int unit,int sel,int code,uint8_t *buf,int n){
    Usb *u=(Usb*)obj;
    int got=u->tx(u->user,code==1?0x21:0xa1,(uint8_t)code,(uint16_t)(sel<<8),
                  (uint16_t)((unit<<8)|u->vc),buf,(uint16_t)n,1000);
    u->last=got==n?0:got;
    if(got<0)return CAM_E_IO;
    return got==n?0:CAM_E_DATA;
}
static int extension(void *o,int writing,int sel,uint8_t *p,int n){
    return request(o,4,sel,writing?1:0x81,p,n);
}
// 读取 GET_INFO 以识别没有 PTZ 的设备。范围按配套 P4 固件定义，不把自动长快门作为可写档位。
static int range_usb(void *o,int id,CameraRange *r){
    auto &f=wire_specs[id];uint8_t info=0;
    int rc=request(o,f.unit,f.selector,0x86,&info,1);
    if(rc)return rc;
    if(!(info&1))return CAM_E_UNSUPPORTED;
    *r=f.range;return 0;
}
static const int ticks[]={5,10,20,39,78,156,313,625};
// 按接近的 log2 档读回。自动低照长曝光允许显示 -4，手动最多为 -5。
static int exposure_level(uint32_t t){
    int i=0;while(i<7 && t*t>(unsigned)(ticks[i]*ticks[i+1]))++i;
    return i-11;
}
static int get_mode(void *o,int id,int32_t *mode){
    *mode=0;
    if(!wire_specs[id].range.supports_auto)return 0;
    bool ae=id==CAM_EXPOSURE;uint8_t data=0;
    int rc=request(o,ae?1:3,ae?2:11,0x81,&data,1);
    if(rc)return rc;
    if(ae?(data!=1 && data!=8):data>1)return CAM_E_DATA;
    *mode=ae?data==8:data==1;return 0;
}
static int get_usb(void *o,int id,int32_t *v,int32_t *a){
    uint8_t b[8]={};auto &f=wire_specs[id];
    int rc=get_mode(o,id,a);if(rc)return rc;
    rc=request(o,f.unit,f.selector,0x81,b,f.bytes);if(rc)return rc;
    if(f.bytes==8){
        int32_t axis=(int32_t)unpack(b+(id==CAM_TILT?4:0),4);
        if(axis%3600)return CAM_E_DATA;
        *v=axis/3600;
    }else if(id==CAM_EXPOSURE){
        uint32_t t=unpack(b,4);
        if(t<3||t>(*a?665u:331u))return CAM_E_DATA;
        *v=exposure_level(t);
    }else *v=f.bytes==2?(int16_t)unpack(b,2):b[0];
    return 0;
}
static int set_usb(void *o,int id,int32_t v,int32_t a){
    uint8_t b[8]={};auto &f=wire_specs[id];
    if(f.range.supports_auto){
        bool exposure=id==CAM_EXPOSURE;int32_t active;
        int rc=get_mode(o,id,&active);if(rc)return rc;
        if(active!=a){
            b[0]=(uint8_t)(exposure?(a?8:1):a);
            rc=request(o,exposure?1:3,exposure?2:11,1,b,1);if(rc)return rc;
        }
        if(a)return 0;
    }
    if(f.bytes==8){
        // UVC 一次写双轴，必须先取另一轴。GET 失败时绝不以零覆盖。
        int rc=request(o,1,13,0x81,b,8);if(rc)return rc;
        pack(b+(id==CAM_TILT?4:0),4,(uint32_t)(v*3600));
    }else pack(b,f.bytes,(uint32_t)(id==CAM_EXPOSURE?ticks[v+11]:v));
    return request(o,f.unit,f.selector,1,b,f.bytes);
}
static void close_usb(void *o){free(o);}
static int32_t last_usb(void *o){return ((Usb*)o)->last;}
int uvc_open(Transport *t,CameraTransfer tx,void *user,uint8_t vc){
    Usb *u=(Usb*)malloc(sizeof(Usb));if(!u)return CAM_E_MEMORY;
    *u=Usb{tx,user,vc,0};
    // 主机须先核对 VID、PID 和 XU GUID。这里再验证两个只读结果和长度。
    uint8_t reset=1,profile[4]={};
    int rc=extension(u,0,4,&reset,1);
    if(!rc)rc=extension(u,0,5,profile,4);
    if(!rc && (reset || !(profile[0]&4)))rc=CAM_E_DATA;
    if(rc){free(u);return rc;}
    *t=Transport{u,range_usb,get_usb,set_usb,extension,close_usb,last_usb};return 0;
}
#if !defined(_WIN32) && (!defined(__linux__) || defined(__ANDROID__) || defined(SC2336_USB_ONLY))
// 不具备直接枚举后端的平台必须由宿主显式提供已授权连接。
int platform_open(Transport*,const char*,void*){return CAM_E_UNSUPPORTED;}
#endif
