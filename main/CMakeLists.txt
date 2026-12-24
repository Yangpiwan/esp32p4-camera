# 从 main.c 开始。按顺序列出按键与诊断、采集与画质、USB 维护和板内 SDK。
# ISP 片段由 tools/isp_camera.cmake 交给 esp_video 驱动副本，不单独编译。
set(camera_sources
    "main.c"
    "camera_keys.c" "camera_shot.c" "camera_detail.c"
    "camera_board.c" "camera_sensor_mode.c" "camera_ptz.c"
    "camera_frame_policy.c" "camera_service.c" "camera_uvc.c"
    "camera_iq.c" "camera_xu.c" "camera_profile.c"
    "chip_temperature.c" "j15_update.c" "j15_device.c" "j15_sdk.c"
    "../sdk/p4/sc2336_p4.c")

# 默认编入可选的调焦与电源监测接口。启用光学测试代码不代表现场已经安装调焦驱动。
option(SC2336_OPTICAL_SEARCH "Build the optional lens search and its board adapter" ON)
option(SC2336_POWER_MONITOR "Build external voltage and current monitoring" ON)
if(SC2336_OPTICAL_SEARCH)
    list(APPEND camera_sources "camera_af.c" "liquid_lens.c")
else()
    list(APPEND camera_sources "camera_af_unavailable.c")
endif()
# 板内 SDK 始终需要 power_valid() 校验记录。开关只控制采样硬件和后台任务。
list(APPEND camera_sources "power_log.c")
if(SC2336_POWER_MONITOR)
    list(APPEND camera_sources "power_board.c" "power_service.c")
else()
    list(APPEND camera_sources "power_unavailable.c")
endif()

idf_component_register(SRCS ${camera_sources}
                       INCLUDE_DIRS "." "../sdk/p4"
                       PRIV_REQUIRES esp_driver_tsens esp_adc nvs_flash esp_wifi esp_http_client esp_netif esp_event espressif__esp_hosted espressif__esp_wifi_remote app_update esp_partition mbedtls espressif__tinyusb esp_driver_gpio esp_driver_jpeg esp_timer
                                     espressif__esp_video espressif__esp_cam_sensor esp_driver_ppa
                                     espressif__usb_device_uvc)
# 电脑调画质时，USB 驱动才会调用 iq_request。这里用 -u 明确要求链接器把这个入口保留在固件内。
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u iq_request")

# 选用标准 USB 摄像头控制，并把出厂防闪烁频率（50 或 60 Hz）传给代码。
target_compile_definitions(${COMPONENT_LIB} PRIVATE SC2336_NATIVE_UVC=1 CAMERA_DEFAULT_HZ=${SC2336_HZ})
