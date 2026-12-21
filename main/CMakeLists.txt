idf_component_register(SRCS "main.c" "chip_temperature.c" "power_board.c" "power_log.c" "power_service.c" "camera_board.c" "camera_sensor_mode.c" "camera_ptz.c"
                            "camera_frame_policy.c" "camera_service.c" "camera_uvc.c" "camera_iq.c" "camera_xu.c" "camera_profile.c" "j15_update.c" "j15_device.c" "j15_sdk.c" "../sdk/p4/sc2336_p4.c"
                       INCLUDE_DIRS "." "../sdk/p4"
                       PRIV_REQUIRES esp_driver_tsens esp_adc nvs_flash esp_wifi esp_http_client esp_netif esp_event espressif__esp_hosted espressif__esp_wifi_remote app_update esp_partition mbedtls espressif__tinyusb esp_driver_gpio esp_driver_jpeg esp_timer
                                     espressif__esp_video espressif__esp_cam_sensor esp_driver_ppa
                                     espressif__usb_device_uvc)
# TinyUSB 的控制回调稍后才进入链接，明确保留同一对象里的请求入口。
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u iq_request")

target_compile_definitions(${COMPONENT_LIB} PRIVATE SC2336_NATIVE_UVC=1 CAMERA_DEFAULT_HZ=${SC2336_HZ})
