# 本地固定UVC1.1适配；第三方原始文件及许可证保留，差异见README_P4X.md。
idf_component_register(SRCS usb_device_uvc.c uvc_stream_clock.c
                       INCLUDE_DIRS "include" "."
                       REQUIRES usb esp_timer)

if(CONFIG_UVC_SUPPORT_TWO_CAM OR NOT CONFIG_FORMAT_MJPEG_CAM1 OR
   (NOT CONFIG_UVC_MODE_ISOC_CAM1 AND NOT CONFIG_UVC_MODE_BULK_CAM1))
    message(FATAL_ERROR "P4X local UVC compatibility override requires single-camera ISO/BULK MJPEG")
endif()

idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
idf_component_get_property(tusb_dir espressif__tinyusb COMPONENT_DIR)
target_include_directories(${tusb_lib} PUBLIC "${COMPONENT_DIR}/tusb")
target_include_directories(${tusb_lib} PRIVATE "${PROJECT_DIR}/main")
target_sources(${tusb_lib} PUBLIC "${COMPONENT_DIR}/tusb/usb_descriptors.c")

# 固定P4同核约束：初始化分配的USB IRQ与TinyUSB取消任务均在CPU0。
if(NOT IDF_TARGET STREQUAL "esp32p4" OR NOT CONFIG_ESP_MAIN_TASK_AFFINITY_CPU0 OR
   NOT CONFIG_UVC_TINYUSB_TASK_CORE EQUAL 0)
    message(FATAL_ERROR "P4 Bulk rearm requires ESP32-P4, main CPU0, and UVC TinyUSB task core 0")
endif()

# 生成副本只改固定0.21.0~6：视频类、core busy归还与DWC2硬件取消各守自己的边界。
set(p4x_video_source "${CMAKE_CURRENT_BINARY_DIR}/video_device_uvc11.c")
set(p4x_usbd_source "${CMAKE_CURRENT_BINARY_DIR}/usbd_p4x.c")
set(p4x_dwc2_source "${CMAKE_CURRENT_BINARY_DIR}/dcd_dwc2_p4x.c")
execute_process(COMMAND "${PYTHON}" "${COMPONENT_DIR}/patch_tinyusb_video.py"
                        "${tusb_dir}/src/class/video/video_device.c" "${p4x_video_source}"
                RESULT_VARIABLE p4x_patch_result ERROR_VARIABLE p4x_patch_error)
if(NOT p4x_patch_result EQUAL 0)
    message(FATAL_ERROR "P4X UVC1.1 patch failed: ${p4x_patch_error}")
endif()
foreach(p4x_kind IN ITEMS usbd dwc2)
    if(p4x_kind STREQUAL "usbd")
        set(p4x_original "${tusb_dir}/src/device/usbd.c")
        set(p4x_generated "${p4x_usbd_source}")
    else()
        set(p4x_original "${tusb_dir}/src/portable/synopsys/dwc2/dcd_dwc2.c")
        set(p4x_generated "${p4x_dwc2_source}")
    endif()
    execute_process(COMMAND "${PYTHON}" "${COMPONENT_DIR}/patch_tinyusb_video.py"
                            "--${p4x_kind}" "${p4x_original}" "${p4x_generated}"
                    RESULT_VARIABLE p4x_patch_result ERROR_VARIABLE p4x_patch_error)
    if(NOT p4x_patch_result EQUAL 0)
        message(FATAL_ERROR "P4X ${p4x_kind} patch failed: ${p4x_patch_error}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${p4x_original}")
endforeach()
get_target_property(p4x_tusb_sources ${tusb_lib} SOURCES)
list(LENGTH p4x_tusb_sources p4x_source_count_before)
list(FILTER p4x_tusb_sources EXCLUDE REGEX "(^|/)(video_device|usbd|dcd_dwc2)\\.c$")
list(LENGTH p4x_tusb_sources p4x_source_count_after)
math(EXPR p4x_removed_sources "${p4x_source_count_before}-${p4x_source_count_after}")
if(NOT p4x_removed_sources EQUAL 3)
    message(FATAL_ERROR "Expected three TinyUSB P4 source units, found ${p4x_removed_sources}")
endif()
set_property(TARGET ${tusb_lib} PROPERTY SOURCES ${p4x_tusb_sources})
target_sources(${tusb_lib} PRIVATE "${p4x_video_source}" "${p4x_usbd_source}" "${p4x_dwc2_source}")
target_include_directories(${tusb_lib} PRIVATE "${tusb_dir}/src/class/video"
                                             "${tusb_dir}/src/portable/synopsys/dwc2"
                                             "${COMPONENT_DIR}/compat")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${COMPONENT_DIR}/patch_tinyusb_video.py" "${tusb_dir}/src/class/video/video_device.c")

include(package_manager)
cu_pkg_define_version(${CMAKE_CURRENT_LIST_DIR})
