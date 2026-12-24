/**
 * @file  camera_ptz.h
 * @brief 控制图像的缩放、水平移动、上下移动和旋转，镜头本身保持不动。
 *
 * 【新人导读】PTZ 是平移、俯仰和缩放的英文缩写。本机用数字取景实现这些动作。
 * 例如放大到 200 档并向右移，就是选取原图靠右的一块区域，再把它放大。
 * camera_uvc.c 接收电脑的设置，camera_service.c 在压缩 JPEG 前调用这里处理图像。
 * 发给电脑的图始终为 1920×1080 像素。缩小或转动后，画面未占用的部分会显示为黑色。
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 上电时在片外内存（PSRAM）准备存放处理结果的区域，下面称为画布。
 * @return ESP_OK 表示可以调取景。申请内存或注册硬件失败时，仍可直接使用整张原图。
 */
esp_err_t camera_ptz_start(void);

/**
 * @brief 检查像素处理加速器（PPA）和画布是否都已准备好。
 * @return true=可以做非直通取景
 */
bool camera_ptz_available(void);

/**
 * @brief 一次交给采集任务一整组设置。已经开始处理的图像仍会沿用旧值。
 *
 * @param zoom 0～200，步长 25。横屏 0/25/50/75 显示全幅的 50/62.5/75/87.5%，100 为原画幅，
 *             125～200 为等比放大。
 * @param pan  平移 ±36000 角秒，步长 3600，正值向右选取原图区域。
 * @param tilt 俯仰 ±36000 角秒，步长 3600，正值向上。
 *             设置 zoom≤100 时上层同时传入零平移。此时若单独请求非零平移，自动进入 125 档。
 * @param roll 旋转 -180～180 度，步长 1，正值顺时针。选区旋转后等比居中，余处填黑。
 *             直角变换使用 PPA。其他角度在参数刚变化时每 2×2 个像素取一次颜色，参数稳定后逐点取色。
 * @return ESP_OK 表示请求已接收。拍照前还要看实际画面是否已经稳定。
 *         ESP_ERR_INVALID_ARG 参数越界/不对齐；ESP_ERR_INVALID_STATE 非直通但硬件未就绪
 */
esp_err_t camera_ptz_set(int zoom, int pan, int tilt, int roll);

/**
 * @brief 一次读出最近接收的整组设置。电脑正在显示的图像可能仍用上一组设置。
 * @param zoom/pan/tilt/roll 出参，可传 NULL 表示不关心该项
 */
void camera_ptz_get(int *zoom, int *pan, int *tilt, int *roll);

/**
 * @brief 采集任务专用：对一帧做取景处理，返回交给 JPEG 的图像指针。
 *
 * @param src 从摄像头采集队列借出的原图。RGB565 用两个字节记录一个像素，红、绿、蓝分别占 5、6、5 位。
 * @param n   原图有效字节数，必须等于 1920 × 1080 × 2。
 * @param out 接收图像地址。直接用原图时，归还原帧后地址就不能再用。画布也会在后续变换时被覆盖。
 *            所以要先完成 JPEG 压缩再归还原帧，失败时跳过压缩也要归还。
 * @return ESP_OK 表示图像可供压缩。失败时丢弃本帧。若硬件变换失败且期间没有不同的新请求，下次用默认全图。
 */
esp_err_t camera_ptz_process(const uint8_t *src, size_t n, const uint8_t **out);

#ifdef __cplusplus
}
#endif
