# macOS 通过 libusb 复用 P4 控制会话

`OpenP4Camera` 将已获授权的 libusb 句柄转换成可复用的 `CameraHandle`。`ReadP4Temperature` 使用相同入口演示一次性测温。宿主传入活动配置中的 VideoControl 接口号，示例核对 VID、PID、视频控制接口、XU 4 的 GUID 和所需选择器，再发起只读探测。不采集视频，不枚举、不解绑驱动、不切换配置。

## 在 Mac 离线复验

需要 Apple Clang、pkg-config 和 libusb 1.0 的开发头文件。在本目录执行，使用与当前进程对应的 arm64 或 x86_64 归档。

```sh
sdk=../..
lib="$sdk/09_跨平台/macOS/$(uname -m)/libSC2336_Camera.a"
clang++ -std=c++17 -I"$sdk/03_Include" $(pkg-config --cflags libusb-1.0) \
  SC2336_libusb.cpp offline.cpp "$lib" -o offline
./offline
```

`offline.cpp` 提供五个模拟函数，离线测试不能再链接真实 libusb。测试使用合成的 36.7 °C 数据，同时校验 PID 不符、错误 VC、错误 GUID、描述符截断和短包拒收。在同一个模拟会话中写入亮度 24、回读并测温，再确认关闭后的句柄失效。离线结果不能证明 Mac 已取得相机控制权限。

## 接入已有应用

仅添加 `SC2336_libusb.cpp` 和 `SC2336_libusb.h`，设置 `03_Include` 与 libusb 头文件搜索路径，链接上面的静态归档和 `pkg-config --libs libusb-1.0` 返回的库。务必将 `offline.cpp` 排除在产品目标之外。

```cpp
#include "SC2336_libusb.h"
#include <cstdio>

// 可在同一会话中查询图像参数、自动状态和遥测。此例不改动设备。
int readControls(libusb_device_handle *authorizedHandle, uint8_t vcInterface)
{
    CameraHandle camera = nullptr;
    int rc = OpenP4Camera(authorizedHandle, vcInterface, &camera);
    if (rc != CAM_OK) return rc;

    int32_t value = 0, automatic = 0, state = 0;
    rc = Camera_Get(camera, CAM_BRIGHTNESS, &value, &automatic);
    if (rc == CAM_OK) {
        std::printf("Brightness %d\n", value);
        rc = Camera_GetTemperature(camera, &value, &state);
        if (rc == CAM_OK && state == 1) std::printf("P4 %.1f C\n", value / 10.0);
    }
    int closed = Camera_Close(camera);
    return rc == CAM_OK ? closed : rc;
}

// 只需一次测温时可直接用此函数。不要在已有会话上另开连接。
void showTemperature(libusb_device_handle *authorizedHandle, uint8_t vcInterface)
{
    int32_t tenths = 0;
    int rc = ReadP4Temperature(authorizedHandle, vcInterface, &tenths);
    if (rc == CAM_OK) std::printf("P4 %.1f C\n", tenths / 10.0);
    else std::fprintf(stderr, "P4 unavailable (%d)\n", rc);
}
```

- `OpenP4Camera` 在本示例源码中实现。成功后可将 `camera` 传给 `SC2336_Camera.h` 中的会话接口。写入前用 `Camera_GetRange` 核对范围，用户明确调整后调用 `Camera_Set`、`Camera_SetAuto` 或 `Camera_SetRGB` 并检查返回码。设备能力取决于配套固件，应用必须处理不支持和传输失败。
- 宿主负责系统权限、应用沙盒配置、设备选择、取得 VC 访问权及最终释放句柄。视频预览权限不能保证可以直接进行 USB 控制传输。系统或其他进程占用接口时停止操作并提示用户。
- 调用期间保持 USB 连接、活动配置和接口号稳定。使用同一工作线程串行控制，避免在 libusb 事件回调中同步调用或与其他控制端同时写参数。定期采样时可在工作线程复用 `OpenP4Camera` 返回的会话，退出时先关闭 SDK 会话，再释放 USB 资源。
- 仅在返回 `CAM_OK` 时使用输出。设备拔出或读数失效时清除显示值。实际产品需在目标 Mac 验证签名、权限、与视频采集并用及重连。
