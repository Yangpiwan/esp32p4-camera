// 相机控制公共层。校验参数、管理线程归属及控制回读。这里不持有 JPEG 或窗口。
#include "transport.h"
#ifdef _WIN32
#include <windows.h>
static uintptr_t self_id(){return GetCurrentThreadId();}
static void pause_read(){Sleep(60);}
static volatile LONG gate;
static void lock_sessions(){while(InterlockedExchange(&gate,1)) Sleep(0);}
static void unlock_sessions(){InterlockedExchange(&gate,0);}
#else
#ifdef SC2336_BARE_HEADERS
extern "C" long pthread_self(void);
extern "C" int usleep(unsigned);
#else
#include <pthread.h>
#include <unistd.h>
#endif
static uintptr_t self_id(){return (uintptr_t)pthread_self();}
static void pause_read(){usleep(60000);}
static int gate;
static void lock_sessions(){while(__atomic_exchange_n(&gate,1,__ATOMIC_ACQUIRE)){}}
static void unlock_sessions(){__atomic_store_n(&gate,0,__ATOMIC_RELEASE);}
#endif

// 句柄是带代次的标记。验证身份后才访问后端，关闭、回调重入和跨线程误用均返回错误。
struct CameraSession {
    Transport io;
    uintptr_t owner;
    CameraHandle token;
    int saved;
    bool busy, demo;
};
static CameraSession slots[32];
static uintptr_t next_token;
struct Guard {
    CameraSession *s;
    int result;
    explicit Guard(CameraHandle h):s(0),result(CAM_E_ARGUMENT){
        if(!h)return;
        uintptr_t caller=self_id();
        lock_sessions();
        for(auto &item:slots) if(item.token==h){
            if(item.owner!=caller)result=CAM_E_THREAD;
            else if(item.busy)result=CAM_E_BUSY;
            else{s=&item; s->busy=true; result=0;}
            break;
        }
        unlock_sessions();
    }
    ~Guard(){if(s){lock_sessions();s->busy=false;unlock_sessions();}}
};
#define TAKE(h) Guard guard(h); if(guard.result)return guard.result; CameraSession &s=*guard.s
#define TRY(c) do{int outcome=(c);if(outcome)return outcome;}while(0)
static int publish(Transport io,CameraHandle *out,bool demo){
    auto owner=self_id();
    lock_sessions();
    for(auto &s:slots) if(!s.token){
        do{++next_token;}while(!next_token);
        s=CameraSession{io,owner,(CameraHandle)next_token,128,false,demo};
        *out=s.token;
        unlock_sessions();return 0;
    }
    unlock_sessions();io.close(io.ctx);return CAM_E_BUSY;
}
uint32_t CAM_CALL Camera_Version(){return 0x00010600;}
const char* CAM_CALL Camera_ErrorText(int32_t e){
    static const char *const msg[]={"OK","Invalid argument or closed handle","No matching SC2336",
        "Specify a unique device path","Unsupported feature","Transport failure","Invalid range or step",
        "Switch off automatic mode first","Invalid or short response","Use the owner thread",
        "Busy or reentrant call","Allocation failed","No valid reading","Write not confirmed","Permission denied"};
    return e>0 || e<=-(int)(sizeof(msg)/sizeof(msg[0]))?"Unknown error":msg[-e];
}
int32_t CAM_CALL Camera_LastNativeError(CameraHandle h){TAKE(h);return s.io.error?s.io.error(s.io.ctx):0;}
int32_t CAM_CALL Camera_IsDemo(CameraHandle h){TAKE(h);return (int)s.demo;}
int32_t CAM_CALL Camera_Open(const char *path,CameraHandle *out){
    if(!out)return CAM_E_ARGUMENT;
    *out=0;
    if(path && !*path)return CAM_E_ARGUMENT;
    Transport io={};TRY(platform_open(&io,path,0));return publish(io,out,false);
}
int32_t CAM_CALL Camera_AttachDirectShow(void *source,CameraHandle *out){
    if(!out)return CAM_E_ARGUMENT;
    *out=0;if(!source)return CAM_E_ARGUMENT;
#ifdef _WIN32
    Transport io={};TRY(platform_open(&io,0,source));return publish(io,out,false);
#else
    return CAM_E_UNSUPPORTED;
#endif
}
int32_t CAM_CALL Camera_OpenDemo(CameraHandle *out){
    if(!out)return CAM_E_ARGUMENT;
    *out=0;Transport io={};TRY(demo_open(&io));return publish(io,out,true);
}
int uvc_open(Transport *,CameraTransfer,void *,uint8_t);
int32_t CAM_CALL Camera_OpenUvc(CameraTransfer fn,void *user,uint8_t vc,CameraHandle *out){
    if(!out)return CAM_E_ARGUMENT;
    *out=0;if(!fn)return CAM_E_ARGUMENT;
    Transport io={};TRY(uvc_open(&io,fn,user,vc));return publish(io,out,false);
}
int32_t CAM_CALL Camera_Close(CameraHandle h){
    TAKE(h);
    s.io.close(s.io.ctx);
    lock_sessions();s=CameraSession{};guard.s=0;unlock_sessions();return 0;
}

static bool legal(const CameraRange &r,int v){
    return v>=r.min_value && v<=r.max_value && ((int64_t)v-r.min_value)%r.step==0;
}
// 从系统驱动获取实际能力，防止错误范围用于滑条映射和写入。
static int limits(CameraSession &s,int id,CameraRange &r){
    if((unsigned)id>=CAM_CONTROL_COUNT)return CAM_E_ARGUMENT;
    TRY(s.io.range(s.io.ctx,id,&r));
    if(r.step<=0 || r.max_value<=r.min_value || !legal(r,r.default_value) ||
        !legal(r,r.max_value) || (unsigned)r.supports_auto>1)return CAM_E_DATA;
    return 0;
}
int32_t CAM_CALL Camera_GetRange(CameraHandle h,int32_t id,CameraRange *out){
    if(!out)return CAM_E_ARGUMENT;
    *out=CameraRange{};TAKE(h);CameraRange r={};TRY(limits(s,id,r));*out=r;return 0;
}
static int read_value(CameraSession &s,int id,int &v,int &a){
    CameraRange r={};TRY(limits(s,id,r));
    int32_t val=0,mode=0;
    TRY(s.io.get(s.io.ctx,id,&val,&mode));
    if((unsigned)mode>1 || (mode && !r.supports_auto))return CAM_E_DATA;
    if(!legal(r,val) && !(id==CAM_EXPOSURE && mode && val==-4))return CAM_E_DATA;
    if(id==CAM_SATURATION && val)s.saved=val;
    v=val;a=mode;return 0;
}
int32_t CAM_CALL Camera_Get(CameraHandle h,int32_t id,int32_t *v,int32_t *a){
    if(!v||!a||v==a)return CAM_E_ARGUMENT;
    *v=*a=0;TAKE(h);int val,mode;TRY(read_value(s,id,val,mode));
    *v=val;*a=mode;return 0;
}
// SET 只发一次，后续仅重读。手动模式检查值，自动只检查控制权。
static int write_value(CameraSession &s,int id,int v,int a){
    TRY(s.io.set(s.io.ctx,id,v,a));
    for(int i=0;i<6;++i){
        if(i)pause_read();
        int actual,mode;TRY(read_value(s,id,actual,mode));
        if(mode==a && (a || actual==v))return 0;
    }
    return CAM_E_VERIFY;
}
static int auto_mode(CameraSession &s,int id,int enabled){
    if((unsigned)enabled>1)return CAM_E_ARGUMENT;
    if(id!=CAM_WB && id!=CAM_EXPOSURE)return CAM_E_UNSUPPORTED;
    CameraRange r={};TRY(limits(s,id,r));
    if(!r.supports_auto)return CAM_E_UNSUPPORTED;
    int v,a;TRY(read_value(s,id,v,a));
    if(a==enabled)return 0;
    if(v>r.max_value)v=r.max_value;
    return write_value(s,id,v,enabled);
}
static int manual(CameraSession &s,int id,int v){
    CameraRange r={};TRY(limits(s,id,r));
    if(!legal(r,v))return CAM_E_RANGE;
    // 手动零增益也要显式退出 AE，保证与系统页恢复默认时的 0 区分。
    if(id==CAM_GAIN)TRY(auto_mode(s,CAM_EXPOSURE,0));
    return write_value(s,id,v,0);
}
int32_t CAM_CALL Camera_Set(CameraHandle h,int32_t id,int32_t v){TAKE(h);return manual(s,id,v);}
int32_t CAM_CALL Camera_SetAuto(CameraHandle h,int32_t id,int32_t enabled){TAKE(h);return auto_mode(s,id,enabled);}
static int last_sat(CameraSession &s,int32_t *v){
    uint8_t b=0;TRY(s.io.xu(s.io.ctx,0,8,&b,1));if(!b)return CAM_E_DATA;
    *v=b;return 0;
}
int32_t CAM_CALL Camera_GetLastSaturation(CameraHandle h,int32_t *level){
    if(!level)return CAM_E_ARGUMENT;
    *level=0;TAKE(h);return last_sat(s,level);
}
int32_t CAM_CALL Camera_SetColorEnabled(CameraHandle h,int32_t enabled){
    if((unsigned)enabled>1)return CAM_E_ARGUMENT;
    TAKE(h);int v,a;TRY(read_value(s,CAM_SATURATION,v,a));
    if((v!=0)==enabled)return 0;
    int32_t level=0;
    if(enabled){
        int rc=last_sat(s,&level);
        if(rc==CAM_E_UNSUPPORTED)level=s.saved;
        else if(rc)return rc;
    }
    return manual(s,CAM_SATURATION,level);
}
static int word(const uint8_t *b){return b[0]+256*b[1];}
static int get_rgb(CameraSession &s,uint8_t *b){
    TRY(s.io.xu(s.io.ctx,0,3,b,3));
    return b[0]>100||b[1]>100||b[2]>100?CAM_E_DATA:0;
}
int32_t CAM_CALL Camera_GetRGB(CameraHandle h,int32_t *r,int32_t *g,int32_t *b){
    if(!r||!g||!b||r==g||g==b||r==b)return CAM_E_ARGUMENT;
    *r=*g=*b=0;TAKE(h);uint8_t d[3]={};TRY(get_rgb(s,d));
    *r=d[0];*g=d[1];*b=d[2];return 0;
}
int32_t CAM_CALL Camera_SetRGB(CameraHandle h,int32_t r,int32_t g,int32_t b){
    if((unsigned)r>100||(unsigned)g>100||(unsigned)b>100)return CAM_E_RANGE;
    TAKE(h);int wb,a;TRY(read_value(s,CAM_WB,wb,a));
    if(a && (r!=50||g!=50||b!=50))return CAM_E_AUTO;
    uint8_t d[3]={(uint8_t)r,(uint8_t)g,(uint8_t)b};
    TRY(s.io.xu(s.io.ctx,1,3,d,3));
    TRY(get_rgb(s,d));return d[0]==r && d[1]==g && d[2]==b?0:CAM_E_VERIFY;
}
// 将断开、过期和超量程与真实的零度、零电流分开。
static int reading(CameraHandle h,int selector,int32_t *value,int32_t *state){
    if(!value||!state||value==state)return CAM_E_ARGUMENT;
    *value=*state=0;TAKE(h);uint8_t b[4]={};
    TRY(s.io.xu(s.io.ctx,0,selector,b,4));int st=word(b+2),v=word(b);
    *state=st;
    if(selector==1){
        if(st<1||st>5)return CAM_E_DATA;
        if(st!=1)return CAM_E_UNAVAILABLE;
        if(v>1000)return CAM_E_DATA;
    }else{
        if(st>8)return CAM_E_DATA;
        if(st!=2 && !(selector==2 && (st==7||st==8)))return CAM_E_UNAVAILABLE;
        if(selector==2 ? (v<3500||v>5700) : v>3000)return CAM_E_DATA;
    }
    *value=v;return 0;
}
int32_t CAM_CALL Camera_GetTemperature(CameraHandle h,int32_t *v,int32_t *st){return reading(h,1,v,st);}
int32_t CAM_CALL Camera_GetVoltage(CameraHandle h,int32_t *v,int32_t *st){return reading(h,2,v,st);}
int32_t CAM_CALL Camera_GetCurrent(CameraHandle h,int32_t *v,int32_t *st){return reading(h,6,v,st);}
int32_t CAM_CALL Camera_GetPersistence(CameraHandle h,uint32_t *flags){
    if(!flags)return CAM_E_ARGUMENT;
    *flags=0;TAKE(h);uint8_t b[4]={};TRY(s.io.xu(s.io.ctx,0,5,b,4));
    *flags=word(b)|((uint32_t)word(b+2)<<16);return 0;
}
int32_t CAM_CALL Camera_GetNotificationCounts(CameraHandle h,int32_t *wb,int32_t *ae){
    if(!wb||!ae||ae==wb)return CAM_E_ARGUMENT;
    *wb=*ae=0;TAKE(h);uint8_t b[4]={};TRY(s.io.xu(s.io.ctx,0,7,b,4));
    *wb=word(b);*ae=word(b+2);return 0;
}
int32_t CAM_CALL Camera_RestoreDefaults(CameraHandle h){
    TAKE(h);uint8_t b=1;TRY(s.io.xu(s.io.ctx,1,4,&b,1));
    // XU4 的 GET 固定为 0。重读模式及饱和度，NVS 提交须另查 XU5。
    int v,a;TRY(read_value(s,CAM_EXPOSURE,v,a));if(!a)return CAM_E_VERIFY;
    TRY(read_value(s,CAM_SATURATION,v,a));return v==128?0:CAM_E_VERIFY;
}
int32_t CAM_CALL Camera_ResetPage(CameraHandle h,int32_t page){
    if((unsigned)page>1)return CAM_E_ARGUMENT;
    TAKE(h);int v,ae,awb;TRY(read_value(s,CAM_EXPOSURE,v,ae));TRY(read_value(s,CAM_WB,v,awb));
    for(int id=page?CAM_EXPOSURE:CAM_BRIGHTNESS;id<=(page?CAM_ROLL:CAM_GAIN);++id){
        if((ae&&(id==CAM_EXPOSURE||id==CAM_GAIN))||(awb&&id==CAM_WB))continue;
        CameraRange r={};int rc=limits(s,id,r);if(rc==CAM_E_UNSUPPORTED)continue;
        if(rc)return rc;
        int mode;TRY(read_value(s,id,v,mode));
        if(mode||v==r.default_value||(id==CAM_SATURATION && !v))continue;
        TRY(manual(s,id,r.default_value));
    }
    int mode;TRY(read_value(s,CAM_EXPOSURE,v,mode));if(mode!=ae)return CAM_E_VERIFY;
    TRY(read_value(s,CAM_WB,v,mode));return mode==awb?0:CAM_E_VERIFY;
}
// 按离散档位计算，默认位于端点时保留整个行程。
static int scale(CameraHandle h,int id,int z,int32_t *out,bool inverse){
    if(!out)return CAM_E_ARGUMENT;
    *out=0;TAKE(h);CameraRange r={};TRY(limits(s,id,r));
    int64_t n=((int64_t)r.max_value-r.min_value)/r.step;
    int64_t m=((int64_t)r.default_value-r.min_value)/r.step;
    bool middle=m>0 && m<n;
    if(inverse){
        if((unsigned)z>100)return CAM_E_RANGE;
        int64_t level=!middle?(n*z+50)/100:z<=50?(m*z+25)/50:m+((n-m)*(z-50)+25)/50;
        *out=(int32_t)(r.min_value+level*r.step);
    }else{
        if(!legal(r,z))return CAM_E_RANGE;
        int64_t k=((int64_t)z-r.min_value)/r.step;
        *out=(int32_t)(!middle?(k*100+n/2)/n:k<=m?(k*50+m/2)/m:50+((k-m)*50+(n-m)/2)/(n-m));
    }
    return 0;
}
int32_t CAM_CALL Camera_ToSlider(CameraHandle h,int32_t id,int32_t v,int32_t *out){return scale(h,id,v,out,false);}
int32_t CAM_CALL Camera_FromSlider(CameraHandle h,int32_t id,int32_t v,int32_t *out){return scale(h,id,v,out,true);}
