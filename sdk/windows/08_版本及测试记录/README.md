# SDK 1.6.0 离线记录与现场验收

2026-12-21。配套 P4 sc2336-j15-v1.8.7-dental。保留原有 .NET 库。新增 C ABI、8 种平台与架构组合的库、语言绑定和无硬件测试入口。测试中不打开设备，不操作原版 AMCAP。

| 检查项 | 本轮结果 |
| --- | --- |
| Windows 预编译库 | Zig 0.13.0 构建 x86 和 x64，C11、C++17、C# P/Invoke 对应位数各自链接或加载并运行合成测试。CMake 与 MinGW 11.2.0 x64 从源码重建并运行通过 |
| Windows 系统适配 | 两种位数的模拟 COM 各通过 230 次断言。覆盖路径、多设备保护、标准控制、属性集、XU、短包、错误传播和引用释放 |
| GUI、脚本 | Windows x64 Qt 6.5.3 Widgets 离屏模拟测试、Python ctypes 模拟和错误注入通过。原有 .NET 自动刷新、分页、色彩记忆和温度离线回归通过 |
| P4 控制通路 | 新 DLL 通过自定义传输回调向 RISC-V 模拟器中执行的现有 P4 ELF 发出 291 次控制传输，覆盖 16 个 ID、AE、AWB、XU 选择器 1～8。执行真实固件的 USB 分发，系统服务、寄存器和遥测输入模拟。未经过 Windows 实机驱动 |
| Linux | x86_64、aarch64 两个 glibc .so 校验架构与导出，示例交叉链接。x86_64 模拟内核调用测试通过 |
| macOS | Intel 和 Apple Silicon 静态库交叉链接通过。用 Windows 模拟 libusb 复测描述符、共用会话、温度和短包 |
| Android | 两种架构 JNI C++ 交叉编译通过。模拟 JNI 与 USB 边界测试通过 982 次断言。未用 Android SDK 编译 Java 或生成 APK |
| 非 Windows 的 6 份库 | 每份均校验 26 个公开 C 接口。Linux 直接加载 .so，Android、macOS 归档重链接后模拟 CPU，各通过 51 次 SDK 调用。内存与线程使用测试替身，无实际系统驱动 |

## 如何复验

从包内原生 SDK 根目录执行 [离线自测](../01_开发接入说明/README.md)。[offline_test.py](offline_test.py) 覆盖 32 会话限制、失效句柄、回调重入、跨线程误用、16 项滑条、短包、失效读数与写入未确认。Windows 的 [win_mock.cpp](win_mock.cpp) 单独包含后端源码，用 Zig 编译时包含 03_Include 和 src，链接 ole32、oleaut32。Qt、Linux、Android、macOS 各自的步骤在示例目录。

完整工程另含 tests/host_sdk_elf.py。复用与本版 P4 镜像严格配套的 build/function_ev_sc2336.elf 和 offline.json，需要 Python、pyelftools、Unicorn，可传入离线数据目录及宿主 SDK 路径。小包不含 ESP-IDF、ELF 或模拟环境。Windows 预编译库无须安装 Zig 才能调用。

## 上板前仍需验证

1. 在目标系统使用真实授权和驱动，核对设备型号、接口和权限。验证无权限、重复设备、拔出重连。并行预览和调参，关注长时间运行时是否占用、失联或卡住。
2. 核对曝光、增益、白平衡、低照、逆光、工频、取景的读回值及真实图像变化。切换亮暗与不同色温，检查上位机主动刷新。数值变更不能替代画面验收。
3. 饱和度设 137 后关闭和恢复颜色，再手动曝光。等待提交后做物理断电，确认开机彩色、AE、记忆档和取景复位。此步骤会改参数，应记录并按现场要求恢复原设置。
4. 片温应随板子运行回读，供电按有无外接检测板分别验。未接时禁止把空读数当作 0 V。持续视频和重连期间确认读数时效。
5. 当前不包含目标 Mac、Linux 或 Android 系统实测，也未做新库与真机的 Windows 联调。网纹、灰卡和 VITA 比色另需固定机位、实际 LED 及标靶。本轮离线数据不支持任何新画质结论。
