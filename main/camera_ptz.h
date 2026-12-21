/* UVC 提交数字取景设置，采集任务从完整 RGB565 帧取景，交硬件 JPEG。
 * 仅改变板端取景，没有机械运动。原画面直通，主机协商的输出尺寸不变。 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 启动时准备一次对齐输出区，失败时仍可使用默认全画幅。 */
esp_err_t camera_ptz_start(void);
bool camera_ptz_available(void);

/* zoom 0～200，步长 25。横屏 0/25/50/75 显示全幅的 50/62.5/75/87.5%，100 为原画幅，
 * 125～200 为等比放大。pan、tilt 为 ±36000 角秒，步长 3600，向右、向上选取原图区域。
 * 设置 zoom≤100 时上层同时传入零平移。此时若单独请求非零平移，自动进入 125 档。
 * roll 为 -180～180 度，步长 1，正值顺时针。选区旋转后等比居中，余处填黑。
 * 整直角使用 PPA，其他角度在取景变化的首帧按 2×2 块取样，下一帧起逐像素取样。
 * 成功表示下一次开始处理的帧使用新设置，GET 返回请求档位和方向。 */
esp_err_t camera_ptz_set(int zoom, int pan, int tilt, int roll);
void camera_ptz_get(int *zoom, int *pan, int *tilt, int *roll);

/* 只由采集任务调用，src 归 CSI 所有且尚未 QBUF。成功时 out 借给 JPEG 使用，
 * 直通时与 src 同寿命，变换区在下一次 process 时复用。失败时 out 为空，必须归还原帧。 */
esp_err_t camera_ptz_process(const uint8_t *src, size_t n, const uint8_t **out);

#ifdef __cplusplus
}
#endif
