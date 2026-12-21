# 同一固件面对四种系统

把图像算法、传感器、保存规则放在 P4。把设备选择、权限、驱动和应用窗口留在宿主。业务代码依赖 SC2336_Camera.h 或对应语言的绑定，避免按系统复制整套参数定义。

| 系统 | 交付组件 | 现场前提 |
| --- | --- | --- |
| Windows | 02_Dll 与 04_Lib，x86、x64。DirectShow 和 KS | 使用系统 UVC 驱动。自研程序按 [微软扩展单元架构](https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/extension-unit-plug-in-architecture) 访问设备扩展。库在拓扑中找节点 |
| 桌面 Linux | Linux 下的 glibc .so，x86_64 和 aarch64。详见 [Linux 示例](../05_Examples/Linux/README.md) | 需要可读 sysfs、视频设备权限及 [uvcvideo 扩展查询](https://www.kernel.org/doc/html/latest/userspace-api/media/drivers/uvcvideo.html)。部分内核没有映射滚转 |
| macOS | macOS 下 Intel 与 Apple Silicon .a 和 [libusb 示例](../05_Examples/macOS/README.md) | 系统和宿主需允许访问 VC。[沙盒 USB 权限](https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.device.usb) 和 [libusb 同步调用](https://libusb.sourceforge.io/api-1.0/group__libusb__syncio.html) 需要在目标环境核实。不能保证与视频驱动同时占用 |
| Android | Android 下 arm64-v8a、x86_64 .a 和 [Java/JNI 示例](../05_Examples/Android/README.md) | 依赖 [USB Host 与用户授权](https://developer.android.com/develop/connectivity/usb/host)。通过 [controlTransfer](https://developer.android.com/reference/android/hardware/usb/UsbDeviceConnection) 传输。手机、平板支持情况不同 |

## 对接自有 USB 连接

宿主先核对 VID/PID 303A/8000、SC2336 型号、活动 VideoControl 接口、CT1、PU3 和 XU4。扩展 GUID 为 29A47C80-E6F3-4EB1-9A82-15C598FE3541。Windows 节点号动态分配。只在身份确定且具备权限时打开，接口被占用时提示并退出。禁止强制解绑驱动，勿误用 J15 的维护接口。

向 Camera_OpenUvc 提供同步回调。按传入的方向、请求号、wValue、wIndex、长度及单次超时原样发送。GET 填充本次数据缓冲，SET 读取缓冲，成功返回实际字节数，失败返回负值。不可吞掉异常或把短包当成功。回调不跨线程保存这些指针。库在打开阶段只读 XU4 的选择器 4 和 5 复核，宿主仍应自行核验设备。macOS 和 Android 静态库使用该入口，不会自行枚举设备。

## 构建和演进

- 以可移植源码为准。Windows 可运行 Build-Windows.ps1 并用 Zig 0.13.0 生成 DLL 和导入库。Linux 构建参数见示例。Build-Portable.ps1 用同版本 Zig 生成两种回调平台的静态归档。Android 交叉归档使用最小的 libc 声明，ARM64 链接需要编译器运行库。正式产品需用实际目标的 NDK 或 Xcode、部署版本及签名配置重新构建。Android 示例 CMake 默认从源码构建。
- 从 CMake 构建时可用 -DBUILD_SHARED_LIBS=OFF 请求静态库。桌面 Linux 若外部已取得 USB 连接，可用 -DSC2336_USB_ONLY=ON 省去 V4L2 枚举。Windows 预编译包只含 x86 和 x64。
- 后续版本保留现有 ID、单位、返回码、调用约定与结构体字段顺序。增加功能先做能力探测。改变现有语义需提升接口主版本并保留旧协议兼容策略。交付前核对头文件、各目标导出、语言绑定以及配套固件行为。
- 取流与调参分别验收。若只能取流，界面应明确标出不可用的控制和读数。模拟模式独立标注，绝不把合成值写入实测记录。
