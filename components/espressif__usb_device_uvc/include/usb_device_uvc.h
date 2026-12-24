/*
 * SPDX-FileCopyrightText: 2022-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file  usb_device_uvc.h
 * @brief 定义相机服务交给 USB 组件的配置、取帧回调和发送区。
 *
 * 【新人导读】camera_uvc.c 借出一帧 JPEG。组件复制后归还取帧区，USB 发送结束后才可覆盖发送区。
 */

#pragma once

#include <stdint.h>
#include <sys/time.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief UVC format
 */
typedef enum {
    UVC_FORMAT_JPEG,            /*!< JPEG format */
    UVC_FORMAT_H264,            /*!< H264 format */
} uvc_format_t;

/**
 * @brief Frame buffer structure
 */
typedef struct {
    uint8_t *buf;               /*!< Pointer to the frame data */
    size_t len;                 /*!< Length of the buffer in bytes */
    size_t width;               /*!< Width of the image frame in pixels */
    size_t height;              /*!< Height of the image frame in pixels */
    uvc_format_t format;        /*!< Format of the frame data */
    struct timeval timestamp;   /*!< Timestamp since boot of the frame */
} uvc_fb_t;

/**
 * @brief type of callback function when host open the UVC device
 */
typedef esp_err_t (*uvc_input_start_cb_t)(uvc_format_t format, int width, int height, int rate, void *cb_ctx);

/**
 * @brief type of callback function when host request a new frame buffer
 */
typedef uvc_fb_t* (*uvc_input_fb_get_cb_t)(void *cb_ctx);

/**
 * @brief type of callback function when the frame buffer is no longer used
 */
typedef void (*uvc_input_fb_return_cb_t)(uvc_fb_t *fb, void *cb_ctx);

/**
 * @brief type of callback function when host close the UVC device
 */
typedef void (*uvc_input_stop_cb_t)(void *cb_ctx);

/**
 * @brief Configuration for the UVC device
 */
typedef struct {
    uint8_t *uvc_buffer;                   /*!< UVC transfer buffer */
    uint32_t uvc_buffer_size;              /*!< UVC transfer buffer size, should bigger than one frame size */
    uvc_input_start_cb_t start_cb;         /*!< callback function of host open the UVC device with the specific format and resolution */
    uvc_input_fb_get_cb_t fb_get_cb;       /*!< callback function of host request a new frame buffer */
    uvc_input_fb_return_cb_t fb_return_cb; /*!< callback function of the frame buffer is no longer used */
    uvc_input_stop_cb_t stop_cb;           /*!< callback function of host close the UVC device */
    void *cb_ctx;                          /*!< callback context, for user specific usage */
    uvc_input_start_cb_t commit_cb;       /*!< 可选，仅新 COMMIT 代替 start_cb，恢复传输仍走 start_cb */
} uvc_device_config_t;

/**
 * @brief 登记指定相机的回调和发送区，调用时尚未启动 USB。
 * @param index 相机编号。本工程为单相机，只能填 0。
 * @param config 组件保存配置副本。调用方须确保其中指向的内存持续有效。
 * @return ESP_OK 表示已登记。编号、回调或缓冲无效时返回 ESP_ERR_INVALID_ARG。
 */
esp_err_t uvc_device_config(int index, uvc_device_config_t *config);

/**
 * @brief 在 CPU0 依次准备 USB 物理接口、协议栈和后台任务。
 * @return ESP_OK 仅表示板端已启动，电脑还需枚举和选定视频格式。
 *         调用条件不符返回 ESP_ERR_INVALID_STATE，物理接口申请失败返回驱动错误。
 *         互斥锁或任务创建失败返回 ESP_ERR_NO_MEM，事件组或协议栈启动失败返回 ESP_FAIL。
 */
esp_err_t uvc_device_init(void);

/**
 * @brief Deinitialize the UVC device
 *
 * @return ESP_OK on success
 *         ESP_ERR_INVALID_STATE if the UVC device is not initialized, or event group is NULL
 *
 */
esp_err_t uvc_device_deinit(void);

#ifdef __cplusplus
}
#endif
