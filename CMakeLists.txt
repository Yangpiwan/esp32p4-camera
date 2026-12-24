# 220D 相机固件。VS Code 的编译任务最终会让 ESP-IDF 读取这个文件。
#
# 【新人导读】要知道“哪些源码编进固件”，看 main/CMakeLists.txt。要看拍摄流程，打开 main/main.c。
# 如果还没编到 main.c 就报错，可以按下面的顺序看构建时做了什么。
#   1. tools/scene.cmake 核对口内标准标定文件，生成这次编译读取的 cfg/active.json。
#   2. tools/prepare_project.py 核对本地组件路径。换了工程目录，也要使用这份工程里的组件。
#   3. project() 让 ESP-IDF 查找组件、读取配置并准备编译。Windows 中文路径另有兼容处理。
#   4. tools/isp_camera.cmake 在构建目录生成两份驱动副本，把图像调节和曝光控制代码接进去。
#   5. 核对摄像头型号、分辨率和 USB 模式等选项，避免误用为其他板子生成的配置。
cmake_minimum_required(VERSION 3.16)
include(tools/scene.cmake)
set(SDKCONFIG_DEFAULTS sdkconfig.defaults)
set(COMPONENTS main)
# 修正 UVC 和无线组件的本地路径，换目录后仍使用本工程的组件。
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
# Windows 版 ccache 4.12.1 会把中文路径传错给 GCC。仅在这类目录直接调用编译器。
if(CMAKE_HOST_WIN32 AND NOT CMAKE_SOURCE_DIR MATCHES "^[ -~]+$")
    message(STATUS "Non-ASCII project path on Windows: compiling without ccache")
    set(CCACHE_ENABLE OFF)
    set(CAMERA_WINDOWS_NATIVE_PATHS ON)
    # 将 GCC 生成的头文件依赖表转为 Ninja 读取的 UTF-8，避免无改动也重编全部文件。
    set(CMAKE_C_COMPILER_LAUNCHER "${PYTHON};-S;${CMAKE_CURRENT_SOURCE_DIR}/tools/windows_paths.py;compile")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_C_COMPILER_LAUNCHER}")
    # CMake 3.30 的编译器启动器不覆盖汇编文件。沿用默认汇编命令，同样修正 .d 的编码。
    set(CMAKE_ASM_COMPILE_OBJECT
        "\"${PYTHON}\" -S \"${CMAKE_CURRENT_SOURCE_DIR}/tools/windows_paths.py\" compile <CMAKE_ASM_COMPILER> <DEFINES> <INCLUDES> <FLAGS> -o <OBJECT> -c <SOURCE>")
endif()
project(function_ev_sc2336)
if(CAMERA_WINDOWS_NATIVE_PATHS)
    include(tools/windows_paths.cmake)
endif()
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

# 相机通过 USB 预览，不需要先连接无线网络。
# 这里把开机就启动无线通信的源文件排除在编译列表之外，保留组件中的其他代码。
idf_component_get_property(wifi_host espressif__esp_hosted COMPONENT_LIB)
get_target_property(wifi_sources ${wifi_host} SOURCES)
list(FILTER wifi_sources EXCLUDE REGEX "port_esp_hosted_host_init[.]c$")
set_property(TARGET ${wifi_host} PROPERTY SOURCES ${wifi_sources})
