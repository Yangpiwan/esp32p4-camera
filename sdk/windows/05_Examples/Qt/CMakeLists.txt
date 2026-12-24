# 在 Windows 下生成 Qt 演示程序。运行时加载同架构的相机动态库。
cmake_minimum_required(VERSION 3.16)
project(Sc2336Qt LANGUAGES CXX)
if(NOT WIN32)
  message(FATAL_ERROR "This example loads the Windows DLL. Other platforms need a native build and USB transport.")
endif()
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets)
add_executable(Sc2336Qt main.cpp)
target_compile_features(Sc2336Qt PRIVATE cxx_std_17)
target_link_libraries(Sc2336Qt PRIVATE Qt${QT_VERSION_MAJOR}::Widgets)
if(MSVC)
  target_compile_options(Sc2336Qt PRIVATE /utf-8)
endif()

# 如其他语言的示例也在使用 SDK 目录，可以复用同一份 DLL。
get_filename_component(SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(SDK_ARCH x64)
else()
  set(SDK_ARCH x86)
endif()
target_include_directories(Sc2336Qt PRIVATE "${SDK_ROOT}/03_Include")
set(SDK_DLL "${SDK_ROOT}/02_Dll/${SDK_ARCH}/SC2336_Camera.dll")
# 每次构建都同步 DLL，避免调试时加载构建树里过期的版本。
add_custom_target(stage_sdk ALL
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SDK_DLL}" "$<TARGET_FILE_DIR:Sc2336Qt>"
  DEPENDS Sc2336Qt
  VERBATIM)

enable_testing()
add_test(NAME offline_qt COMMAND Sc2336Qt --self-test)
set_tests_properties(offline_qt PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)
