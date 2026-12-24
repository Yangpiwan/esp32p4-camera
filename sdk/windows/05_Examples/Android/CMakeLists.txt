# 用 Android NDK 编译调用示例。目标平台的库与头文件由上位机 SDK 提供。
cmake_minimum_required(VERSION 3.18)
project(sc2336_android LANGUAGES CXX)
if(NOT ANDROID)
    message(FATAL_ERROR "Use the Android NDK toolchain")
endif()
set(SDK "${CMAKE_CURRENT_LIST_DIR}/../..")
add_library(sc2336_jni SHARED sc2336_jni.cpp
    "${SDK}/src/core.cpp" "${SDK}/src/uvc.cpp" "${SDK}/src/demo.cpp")
target_compile_features(sc2336_jni PRIVATE cxx_std_17)
target_include_directories(sc2336_jni PRIVATE "${SDK}/03_Include")
target_compile_definitions(sc2336_jni PRIVATE SC2336_USB_ONLY=1)
