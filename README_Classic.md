# SC2336 经典版 2.4.3 开发说明

本工程配套 P4 Function EV 与 SC2336 220D。经典版源码已放入 pc_tools，使用 .NET Framework 4.x、x86、WPF 和 DirectShow。正式启动会尝试打开相机，下列测试均为离线检查。

## 经典版历史对照及可选预览

当前现场日常方案见 [SDK 接入](sdk/README.md)。原版 AMCAP 两个 EXE 保持不动。经典窗口位于 sdk/bin/02_PC，维护及独立预览的入口为 SC2336.ClassicUi.Example.exe，配套 01_Firmware 有 12 件镜像，新增 07 两档 SDK。下方经典版的单进程预览和处理流程仅描述独立使用该版本的情况。

- 固件目录由 EXE 的实际位置决定，启动快捷方式的工作目录不参与查找。缺件或已知版本的 SHA-256 不符时，目录预读会失败。程序不会自动搜索旧包。工程人员仍可手选文件，升级前需核对版本、来源和校验值。选择场景仅预读，实际写入需另行确认。
- 保留四个 v1.7.1 场景各自的 50 Hz 和 60 Hz 镜像，以及 v1.7.2 口内标准测温版。新增 `06_220D_ISP_v1.7.3.bin`，设备版本为 `sc2336-j15-v1.7.3-dental`。这两款测温版固定为 50 Hz，均可在 F4 查看 P4 片内温度。

## 数据与显示

程序每次启动默认显示相机原图。此处的原图是相机经 ISP 处理后通过 USB 发送的 JPEG，已包含相机端的处理结果。核对固件时，先确认标题栏显示“相机原图（JPEG）”。在主窗口按空格冻结，再按 G 对比同一帧。开启后的标题为“电脑抑制网纹（仅预览）”。G 不写设备设置，保存在相机内的场景参数不会受影响。

- `pc_tools/Studio/Imaging.cs` 从 DirectShow 接收帧。录像分支由 `MjpegRecorder.cs` 保存原始 JPEG 序列，显示线程仅取最新一帧。拍照取当前帧保存的 JPEG 字节。
- `Desk.cs` 分开持有原始 JPEG、原始解码图和可选的显示副本。开启预览滤镜后，`GridPreview.cs` 才会处理显示图。处理逐帧进行，不混合历史帧。`View.cs` 执行缩放、平移和旋转。以上操作只影响预览。
- `Profiles.cs` 的灰卡功能从原始 JPEG 重新解码取样，冻结时拒绝取样，解冻或调参后等待新帧。它只检查中性灰卡，不能判断牙色准确度。
- `Classic.cs` 绑定菜单，`Studio.xaml` 和 `Properties.xaml` 定义窗口。`Power.cs` 校验测温应答，`Voltage.cs` 和 `VoltageRun.cs` 管理电压记录。电压需要外部检测板，片内测温独立工作。
- `SceneCatalog.cs` 固定应用版本和完整文件 SHA-256。`Firmware.cs`、`pc_tools/J15` 实现升级流程。应用固件需用配套 ESP-IDF 源码编译，PC 工程不会编译或写入固件。

## 离线复测

在本 README 所在目录启动 PowerShell。先把交付目录复制到临时目录，将以下 `$release` 改为复制后的包根目录。保留 `01_Firmware` 和 `04_Test\elf` 中的温度模拟应答。示例只在测试副本写入新编译的程序和检查结果。固定入口和便携入口分别检查，避免误读历史目录的镜像。

~~~powershell
$release = 'D:\Test\SC2336_Current'
$entry = 'ClassicCheck.exe'
$portable = Join-Path $release "02_PC\$entry"
$fixed = Join-Path (Split-Path -Parent $release) $entry
.\pc_tools\Studio\Build.cmd
if ($LASTEXITCODE) { throw 'Build failed' }
Copy-Item .\pc_tools\Studio\bin\Classic.exe $portable
if (Test-Path -LiteralPath $fixed) { throw "Use a new scratch path" }
Copy-Item .\pc_tools\Studio\bin\Classic.exe $fixed
.\tests\Check-Classic.ps1 -Release $release
.\tests\Check-Installed.ps1 -Target $portable -Firmware "$release\01_Firmware"
.\tests\Check-Installed.ps1 -Target $fixed -Firmware "$release\01_Firmware"
.\tests\Check-ClassicVoltage.ps1 -Output "$release\04_Test\thermal"
.\tests\Check-MjpegRecorder.ps1
.\tests\Check-GridSafety.ps1 -LineSweep
~~~

`tests/GridReplay.cs` 还可通过反射加载 EXE，在未打开窗口和 USB 的条件下调用解码、显示和冻结流程。它针对四张特定历史 JPEG 的位置及强度编写，原照片不随源码分发。按顺序用两张左上样本（四相亮度差约 53 和 44 级）、一张左下样本和一张右侧样本。程序分别以 30 Hz 注入 300 帧，记录原图模式和滤镜模式的 UI 提交数。此结果不能代替相机实收帧率或新固件实拍验收。

~~~powershell
$fx = "$env:SystemRoot\Microsoft.NET\Framework\v4.0.30319"
& "$fx\csc.exe" /nologo /platform:x86 /codepage:65001 /optimize+ "/lib:$fx\WPF" /r:PresentationCore.dll /r:PresentationFramework.dll /r:WindowsBase.dll /r:System.Xaml.dll /out:replay.exe .\tests\GridReplay.cs
.\replay.exe $portable .\tests .\1.jpg .\2.jpg .\lower.jpg .\right.jpg
~~~
