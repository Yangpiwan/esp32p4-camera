/* SC2336 的 UVC 控制表与 ISP 适配共用接口。成功写入后由独立任务合并保存。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "camera_iq_defaults.h"
typedef enum {
    IQ_LIGHT, IQ_CONTRAST, IQ_SAT, IQ_SHARP, IQ_WB, IQ_AWB, IQ_EXPOSURE, IQ_AE, IQ_HUE, IQ_GAMMA, IQ_GAIN, IQ_COUNT
} iq_control_t;
enum { IQ_OK=0, IQ_BUSY=1, IQ_AUTO=2, IQ_RANGE=4, IQ_ENTITY=5, IQ_SELECTOR=6, IQ_BAD_REQUEST=7 };
/* 独立于原 11 项的 NVS 和 J15 协议。工频使用 UVC 编码，高六位为逆光等级 0～4。 */
#ifndef CAMERA_DEFAULT_HZ
#define CAMERA_DEFAULT_HZ 50
#endif
#define CAMERA_METER_DEFAULT ((CAMERA_DEFAULT_HZ == 60) ? 2 : 1)
#define CAMERA_BACKLIGHT_MAX 4
int camera_low_light(bool write, int32_t *value);
uint8_t camera_meter_read(void);
int camera_meter_apply(uint8_t encoded); /* 写者持有配置锁，或处于 USB 枚举前。 */
void camera_iq_feedback(void);
void camera_uvc_ct_notify(uint8_t selector, int32_t first, int32_t second);
void camera_uvc_mode_notify(bool ae, bool enabled);
void camera_uvc_auto_value_notify(uint8_t entity, uint8_t selector, int32_t value);
int camera_xu_length(uint8_t selector, uint8_t request, uint16_t length);
int camera_xu_request(uint8_t selector, uint8_t request, uint8_t *data);
/* data 是端点 0 交给本次请求的 8 字节缓冲，length 为有效字节数。 */
int iq_request(uint8_t entity, uint8_t selector, uint8_t request, uint16_t length, uint8_t *data);
int iq_length(uint8_t entity, uint8_t selector, uint8_t request, uint16_t length);
/* 当前值只在持有 ISP 管线锁期间访问。写失败向主机返回错误。 */
int camera_iq_access(iq_control_t id, bool write, int32_t *value);
bool camera_iq_start(void);
bool camera_iq_valid(int i,int32_t v);
int32_t camera_iq_default(int i);
int camera_rgb(uint8_t rgb[3],bool write);
/* 上次成功设置的非零饱和度，当前为黑白时仍可通过 XU8 查询。 */
uint8_t camera_last_saturation(void);
void camera_snapshot(int32_t *out,uint8_t rgb[3]);
