# ESP32-P4 · SC2336 220D 相机

固件源码 **1.9.15**，ESP-IDF 5.5.3。版本选择见 [scene.cmake](tools/scene.cmake)。

## 从上电开始读

1. [main.c](main/main.c) 给出启动顺序和失败处理。
2. [camera_board.c](main/camera_board.c) 初始化相机，[camera_service.c](main/camera_service.c) 管理采集。
3. [camera_uvc.c](main/camera_uvc.c) 把图像送到电脑，[camera_keys.c](main/camera_keys.c) 处理按键。
4. [camera_iq.c](main/camera_iq.c) 接收画质请求，[camera_isp_controls.inc](main/camera_isp_controls.inc) 应用参数。
5. [j15_device.c](main/j15_device.c) 管理维护接口，[power_service.c](main/power_service.c) 管理电源监测。

这是供代码阅读和二次开发的源码快照。历史文档按各自标明的版本阅读。未上传本机构建缓存、现场记录和托管依赖。依赖版本见 dependencies.lock，工程配置时会重定位本地组件。
