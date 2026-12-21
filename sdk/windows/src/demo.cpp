// 显式模拟设备，供无板开发验证控制逻辑。所有数值均为合成，绝不打开硬件。
#include "wire.h"
#include "allocation.h"
struct Demo {int32_t value[CAM_CONTROL_COUNT]; bool ae,awb;uint8_t rgb[3],saved;uint16_t wb_count,ae_count;};
static void reset_demo(Demo *d){
    for(int i=0;i<CAM_CONTROL_COUNT;++i)d->value[i]=wire_specs[i].range.default_value;
    d->ae=true;d->awb=false;d->saved=128;d->rgb[0]=d->rgb[1]=d->rgb[2]=50;
}
static int demo_range(void*,int i,CameraRange *r){*r=wire_specs[i].range;return 0;}
static int demo_get(void *o,int i,int32_t *v,int32_t *a){
    auto d=(Demo*)o;*v=d->value[i];*a=i==CAM_EXPOSURE?d->ae:i==CAM_WB?d->awb:false;return 0;
}
static int demo_set(void *o,int i,int32_t v,int32_t a){
    auto d=(Demo*)o;
    if(i==CAM_EXPOSURE || i==CAM_GAIN){
        if(d->ae!=bool(a))d->value[CAM_LOW_LIGHT]=0;
        d->ae=bool(a);if(a)++d->ae_count;
    }
    if(i==CAM_WB){d->awb=bool(a);if(a)++d->wb_count;}
    if(i==CAM_SATURATION && v>0)d->saved=(uint8_t)v;
    if(i==CAM_ZOOM && v<=100)d->value[CAM_PAN]=d->value[CAM_TILT]=0;
    if((i==CAM_PAN||i==CAM_TILT)&&v && d->value[CAM_ZOOM]<=100)d->value[CAM_ZOOM]=125;
    d->value[i]=v;return 0;
}
static int demo_xu(void *o,int w,int id,uint8_t *p,int n){
    auto d=(Demo*)o;
    if(w && id!=3 && id!=4)return CAM_E_UNSUPPORTED;
    switch(id){
    case 1:pack(p,n,(1u<<16)|367u);break;
    case 2:pack(p,n,(2u<<16)|5010u);break;
    case 3:for(int j=0;j<3;++j){if(w)d->rgb[j]=p[j];else p[j]=d->rgb[j];}break;
    case 4:if(w)reset_demo(d);else *p=0;break;
    case 5:pack(p,n,100);break;
    case 6:pack(p,n,(2u<<16)|350u);break;
    case 7:pack(p,2,d->wb_count);pack(p+2,2,d->ae_count);break;
    case 8:*p=d->saved;break;
    default:return CAM_E_UNSUPPORTED;
    }
    return 0;
}
static void demo_close(void *p){free(p);}
int demo_open(Transport *out){
    Demo *d=(Demo*)calloc(1,sizeof(Demo));if(!d)return CAM_E_MEMORY;
    reset_demo(d); *out=Transport{d,demo_range,demo_get,demo_set,demo_xu,demo_close,0};return 0;
}
