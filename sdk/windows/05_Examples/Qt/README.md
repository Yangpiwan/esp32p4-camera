# Windows Qt 控制示例

解压整包，保留相对位置。Qt Creator 可直接打开本目录的 CMakeLists.txt。选用与 Qt 匹配的 MSVC 或 MinGW 套件，构建全部目标。CMake 会从 `02_Dll/x64` 或 `02_Dll/x86` 将原生 DLL 复制到程序旁。程序使用 QLibrary 按 C ABI 加载它，接口签名来自 `03_Include/SC2336_Camera.h`，不依赖 .NET 或导入库。

## 构建和自测

在配好 CMake、Ninja 和 MinGW 的 PowerShell 中进入本目录。把示例中的 Qt 路径替换为本机目录。

```powershell
$qt = 'C:/Qt/6.5.3/mingw_64'
$env:Path = "$qt/bin;$env:Path"
cmake -S . -B build -G Ninja "-DCMAKE_PREFIX_PATH=$qt" -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build -V
.\build\Sc2336Qt.exe
```

自测使用 Qt 的 offscreen 平台插件，验证控件、定时器、模拟读写、状态显示和关闭。自测和无参数启动均不访问摄像头。已验证 Windows x64、Qt 6.5.3、MinGW 11.2.0。其他 Qt 工具链需要各自复验。将程序交给未安装 Qt 的电脑时还要随应用部署匹配的 Qt、平台插件和编译器运行库。

| 启动参数 | 行为 |
| --- | --- |
| 无参数或 `--demo` | 打开模拟面板，读数和保存状态均为合成数据 |
| `--self-test` | 执行离线测试，退出码为 0 表示通过 |
| `--device` | 仅当唯一匹配的 SC2336 可用时打开 |
| `--device "完整的 DevicePath"` | 按 DirectShow 完整设备路径选择真机，失败直接退出 |

## 接入自己的窗口

- 面板演示相机控制。若已有 DirectShow 视频源，可在同一 COM 线程解析并调用 `Camera_AttachDirectShow` 复用源，宿主负责预览、录像及逐帧处理。不要同时开两个控制端写入同一设备。
- 在一个线程内完成打开、读写和关闭。示例每秒主动读取曝光、增益、白平衡和遥测。自动项滑条回中并锁定，旁边显示读回的值。无有效读数时显示横线。同步访问可能等待设备，产品可把整段控制逻辑放入独立工作线程，再将结果发给界面线程。
- 手动拖动松开后才提交。RGB 需先关闭自动白平衡，改完三个值按“应用 RGB”。“本页手动项复位”不切换自动模式。真机的设置会影响 P4 出图，看到回读值后仍需按保存状态判断可持久化的项目是否已提交。
- 片温来自 P4 内部。电压和电流依赖外接采样硬件。模拟读数、模拟保存和离线通过都不能用于判定真实成像、供电或断电保持。
