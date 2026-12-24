// 私有后端。每个打开的设备对应一个上下文，调用者在创建线程串行调用。
#pragma once
#include "SC2336_Camera.h"
struct Transport {
    void *ctx;
    int (*range)(void*, int id, CameraRange*);
    int (*get)(void*, int id, int32_t *value, int32_t *automatic);
    int (*set)(void*, int id, int32_t value, int32_t automatic);
    // 1 写 0 读。成功必须完整传输 n 字节，失败返回 CAM_E_*。
    int (*xu)(void*, int write, int selector, uint8_t *data, int n);
    void (*close)(void*);
    int32_t (*error)(void*); // 当前后端原始错误码，如 HRESULT 或 errno
};
// device 为 NULL 时只允许恰好一台，非空表示明确的设备路径。source 仅供 Windows 既有 DirectShow 源。
int platform_open(Transport *out, const char *device, void *source);
// 打开内存中的演示会话，只验证命令行为，不读取摄像头。
int demo_open(Transport *out);
