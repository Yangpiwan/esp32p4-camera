cmake_minimum_required(VERSION 3.16)
include(tools/scene.cmake)
set(SDKCONFIG_DEFAULTS sdkconfig.defaults)
set(COMPONENTS main)
# 每次配置先修正唯一的本地 UVC 锁路径，换目录不会回读原实验工程。
# idf.py 已把选中 SDK 的 Python 传给 CMake；不依赖发送电脑的安装路径。
if(NOT PYTHON)
    message(FATAL_ERROR "Use ESP-IDF 5.5.3 idf.py so the selected SDK Python is available")
endif()
execute_process(COMMAND "${PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/prepare_project.py"
                RESULT_VARIABLE camera_prepare_result)
if(NOT camera_prepare_result EQUAL 0)
    message(FATAL_ERROR "Camera local component preparation failed; no hardware action was taken")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(function_ev_sc2336)
include(tools/isp_camera.cmake)

# 只接受本实验明确验证的 SC2336 / USB HS 配置，防止旧 EYE 的缓存混入。
if(NOT CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE OR NOT CONFIG_PARTITION_TABLE_FILENAME STREQUAL "partitions_j15.csv"
   OR NOT CONFIG_CACHE_L2_CACHE_256KB OR NOT CONFIG_CACHE_L2_CACHE_SIZE EQUAL 262144
   OR NOT CONFIG_CAMERA_SC2336 OR CONFIG_CAMERA_OV2710
   OR NOT CONFIG_CAMERA_SC2336_MIPI_DEFAULT_FMT_RAW10_1920X1080_30FPS
   OR NOT CONFIG_TINYUSB_RHPORT_HS OR NOT CONFIG_UVC_MODE_BULK_CAM1
   OR CONFIG_UVC_CAM1_MULTI_FRAMESIZE OR NOT CONFIG_FORMAT_MJPEG_CAM1
   OR NOT CONFIG_ESP_VIDEO_ENABLE_ISP_PIPELINE_CONTROLLER
   OR NOT CONFIG_UVC_CAM1_FRAMERATE EQUAL 30
   OR NOT CONFIG_UVC_CAM1_FRAMESIZE_WIDTH EQUAL 1920
   OR NOT CONFIG_UVC_CAM1_FRAMESIZE_HEIGT EQUAL 1080)
    message(FATAL_ERROR "Function EV SC2336 profile mismatch; use a fresh build and sdkconfig for this experiment")
endif()

# 相机在未配网时照常预览。仅在请求无线维护后调用官方 esp_hosted_init。
idf_component_get_property(wifi_host espressif__esp_hosted COMPONENT_LIB)
get_target_property(wifi_sources ${wifi_host} SOURCES)
list(FILTER wifi_sources EXCLUDE REGEX "port_esp_hosted_host_init[.]c$")
set_property(TARGET ${wifi_host} PROPERTY SOURCES ${wifi_sources})
