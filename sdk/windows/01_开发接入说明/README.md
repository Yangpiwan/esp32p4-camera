# 上位机开发接入

## 数据与控制分开

1. P4 采集 SC2336 数据，经 ISP 和板内取景处理，向 J15 发布 UVC MJPEG。用系统视频源或客户已有视频框架接收。上位机承担画面显示、原帧保存、录像、采样框、灰卡统计和曲线导出。SDK 1.6 是控制库，没有绑定取流框架。若要求不重编码的 JPEG，需在宿主中保留压缩帧。
2. 相机参数、自动模式和遥测走同一设备的 UVC 控制。先打开会话，查询能力、当前值和自动标志，随后只在用户操作时发写请求。热拔插后停止读写并关闭，重连后重新选机、重读。初始化 UI 不要触发滑条写回。
3. 接收和显示读数由宿主安排。可从 250 毫秒一次开始，串行轮询自动白平衡、快门和增益。片内温度约一秒更新一次。驱动忙时跳过重复轮询，勿长时间堵塞界面。收到模式变更或恢复默认后立即重读。连续调参合并中间值，只保留最新目标。
4. 视频格式重新提交时固件启用 AE。要求每次开始预览都为自动时，在视频打开和加载预设后调用一次 Camera_SetAuto(h,CAM_EXPOSURE,1)。之后尊重操作者的手动选择。模式与显示的刷新独立，系统属性页是否主动更新由软件决定。

## Windows 新项目

- **C/C++、MFC**。包含 03_Include/SC2336_Camera.h。链接 04_Lib 下同位数的 SC2336_Camera.lib，将 02_Dll 下同位数的 SC2336_Camera.dll 放到程序目录。已有 DirectShow 视频源时在其 COM 线程传入有效的 IBaseFilter 指针给 Camera_AttachDirectShow，避免二次打开设备。宿主继续持有自己的引用。独立控制可用 Camera_Open。
- **C# WinForms/WPF**。将 05_Examples/CSharp/Camera.cs 加入项目。按进程位数复制原生 DLL 到应用输出目录，使用 IntPtr 句柄和 Cdecl 调用。保留现有托管库的项目仍能引用 SC2336.Uvc.dll，无需同时使用两个控制库。原有 Build.ps1 的 WithTests 依赖完整工程。
- **Qt**。在 Qt Creator 打开 [示例工程](../05_Examples/Qt/README.md)。它按绝对路径动态加载库，演示模拟控制和定时回读。本例是 Windows 窗口。其他平台可复用业务逻辑，需替换动态库加载、打开方式和视频框架。
- **Python**。Python 3 运行 [main.py](../05_Examples/Python/main.py)，仅用标准库。sc2336.py 默认按目录及进程位数找到库，移动文件时传 API 的绝对路径参数。
- 旧应用仍通过 Windows 系统属性操作。安装本包不会给 AMCAP 增加按钮或温度页，也无需把 DLL 放进 AMCAP 目录。

## 无设备自测

以下仅供开发者构建或自动测试。日常相机使用没有脚本依赖。示例无参数时使用合成数据。C++、C#、Python 的 --device 打开真机且只读取，Qt 的 --device 允许主动写入，C 示例只有模拟入口。真机打开失败会直接报错。

从开发包本目录的上一级构建 C++ 示例并自测。另可直接用匹配位数的导入库链接，跳过库的源码构建。

```sh
cmake -S . -B build-host
cmake --build build-host --config Release
ctest --test-dir build-host -C Release --output-on-failure
python -B 05_Examples/Python/main.py --self-test
python -B 08_版本及测试记录/offline_test.py
```

使用 MSVC 开发者环境时，下面的命令以 x64 为例，x86 需同时切换编译器环境、库与进程。MSVC 本轮未实编。

```bat
cl /std:c++17 /EHsc /utf-8 /I03_Include 05_Examples\Cpp\main.cpp 04_Lib\x64\SC2336_Camera.lib /Fe:Example.exe
copy 02_Dll\x64\SC2336_Camera.dll .
Example.exe --self-test
csc /codepage:65001 /platform:x64 /out:ExampleCs.exe 05_Examples\CSharp\Camera.cs 05_Examples\CSharp\Program.cs
ExampleCs.exe --self-test
```

运行示例前完整解压到独立目录。若曾修改源文件或重新编译，请区分自行构建的产物与原始发布包。版本、测量有效性与错误处理见 [接口说明](../07_接口说明/README.md)。
