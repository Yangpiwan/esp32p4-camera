// 固件 1.8.7 的标量和 USB 小端编码，由通用 USB 适配和离线模型共用。
#pragma once
#include "transport.h"
struct WireSpec { uint8_t unit, selector, bytes; CameraRange range; };
static const WireSpec wire_specs[CAM_CONTROL_COUNT]={
    {3,2,2,{-128,127,1,0,0}}, {3,3,2,{0,255,1,128,0}},
    {3,6,2,{-18000,18000,100,0,0}}, {3,7,2,{0,255,1,128,0}},
    {3,8,2,{0,255,1,52,0}}, {3,9,2,{1,500,1,100,0}},
    {3,10,2,{2600,10000,100,5700,1}}, {3,1,2,{0,4,1,0,0}},
    {3,4,2,{0,192,1,0,0}}, {1,4,4,{-11,-5,1,-6,1}},
    {1,11,2,{0,200,25,100,0}}, {1,13,8,{-10,10,1,0,0}},
    {1,13,8,{-10,10,1,0,0}}, {1,15,2,{-180,180,1,0,0}},
    {3,5,1,{0,2,1,1,0}}, {1,3,1,{0,1,1,0,0}}
};
// 按小端从已校验长度的 UVC 字段读取 n 个字节，最多 4 字节。
static inline uint32_t unpack(const uint8_t *p,int n){
    uint32_t v=0;for(int i=n-1;i>=0;--i)v=v*256+p[i];return v;
}
// 按描述表给出的宽度写入低 n 字节，目标缓冲由调用方提供。
static inline void pack(uint8_t *p,int n,uint32_t v){
    for(int i=0;i<n;++i){p[i]=(uint8_t)v;v>>=8;}
}
