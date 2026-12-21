# SC2336 上位机 SDK 1.6.0

适配 Function EV SC2336 220D 和 P4 固件 1.8.7。开发先读 [接入指南](01_开发接入说明/README.md)，再看 [C 接口](03_Include/SC2336_Camera.h)、[参数及错误码](07_接口说明/README.md)、[UVC 线协议](06_通信协议/UVC.md) 和 [离线记录及实机验收表](08_版本及测试记录/README.md)。

| 上位机 | 开始位置 | 本版验证范围 |
| --- | --- | --- |
| Windows x86、x64 | [C](05_Examples/C/main.c) · [C++](05_Examples/Cpp/main.cpp) · [C#](05_Examples/CSharp/Program.cs) · [Qt](05_Examples/Qt/README.md) · [Python](05_Examples/Python/main.py) | 两位宽 DLL 已在 Windows 运行。Qt 和 Python 验证 x64 |
| Linux x86_64、aarch64 | [V4L2 示例](05_Examples/Linux/README.md) | glibc 共享库交叉编译和 CPU 模拟 |
| macOS Intel、Apple Silicon | [已有 USB 连接接入示例](05_Examples/macOS/README.md) | 回调静态库、交叉链接、模拟传输 |
| Android arm64-v8a、x86_64 | [Java 与 JNI 示例](05_Examples/Android/README.md) | 回调静态库、JNI 交叉编译、模拟传输 |

固定小包仍叫 SC2336_Windows.zip，包含本目录和原有 SC2336_UVC 托管库目录。完整包 SC2336_SDK.zip 在 sdk/windows 下提供同一套文件，原托管库在 sdk/uvc。选一个包保持目录结构解压即可。无须改动或替换 AMCAP。

**本轮没有连接相机。** 真机画面、设备权限和并发取流仍需验证。示例模拟读数不能作为测量记录。若产品只需要 Windows 开发，请按应用进程位数选用 02_Dll 中的库。其他系统请读 [平台接入与维护约定](09_跨平台/README.md)。
