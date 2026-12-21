# SC2336.Uvc 1.5 的开流和分页控制

`PageControls` 给自行开发的 Windows 上位机使用。它借用已连接的 `StandardControls`，不会创建窗口、启动额外视频流或修改原版 AMCAP。系统属性页按自身逻辑画滑条、重读数值和下发默认项。此处的显示规则和两个复位按钮由接入 SDK 的宿主实现。

## 打开视频后启用自动曝光

在持有源筛选器的 COM 线程串行调用。先启动视频并加载宿主预设，再调用一次。若 AE 已开，只读当前值。手动白平衡和自动白平衡均保持原模式。用户之后主动改成手动曝光时，刷新读数不应再调用此方法。

```csharp
using SC2336.Uvc;

// controls 是窗口已持有的 StandardControls.Attach(sourceFilter)。
ControlReading started = PageControls.AfterStreamStarted(controls);
SliderState sharp = PageControls.ReadSlider(controls, ControlId.Sharpness);
SliderState exposure = PageControls.ReadSlider(controls, ControlId.Exposure);
```

`SliderState.Position` 是 0～100 的显示位置，`Value` 是原始驱动读数，`Automatic` 是当前自动状态。自动时将滑条禁用并停在 50，单独显示白平衡 K、曝光 log₂ 秒和增益档。增益按曝光模式判断自动状态。自动曝光在低照度下可读到 −4，手动仍限于 −11～−5。连续刷新可用 [LiveControls](README.md)，读取时屏蔽界面手动写回事件。

## 手动滑条

用当前连接的 `GetRange` 取得范围、默认值和步长。默认值位于区间内部时，左右两段分别按比例映射到 0～50 和 50～100。默认值已经位于端点时，整个范围线性映射。以下是口内配置的示例。

| 控件 | 驱动默认值 | 手动默认位置 |
| --- | --- | --- |
| 亮度、色调、水平、垂直、滚动 | 0 | 50 |
| 对比度、饱和度 | 128 | 50 |
| 清晰度 | 52 | 50 |
| 伽马、缩放 | 100 | 50 |
| 白平衡 | 5700 K | 50 |
| 曝光 | −6 | 50 |
| 逆光补偿、增益 | 0 | 0 |

关闭逆光和最小增益都在左端，左侧没有额外可用档位。保留位置小数可以到达所有原始档位。若界面仅支持整数 0～100，建议另设原始数值输入框。曝光、缩放等离散控件须按回读位置重绘。

```csharp
// 仅在用户手动拖动时执行。position 由界面提供，范围 0～100。
var limits = controls.GetRange(ControlId.Sharpness);
int raw = PageControls.FromPosition(limits, position);
var result = controls.SetManual(ControlId.Sharpness, raw);
double displayed = PageControls.ToPosition(limits, result.Value);
```

用户明确调用 `SetManual(ControlId.Gain, 0)` 会先锁定手动曝光，再设置最小增益。两步之间如遇断线或错误，需重新读取曝光模式和增益。若希望保留 AE，请跳过写增益。

## 默认值按钮

| 宿主按钮 | 单次调用 | 生效范围 |
| --- | --- | --- |
| 视频 Proc Amp 默认值 | `PageControls.ResetProcAmp(controls)` | 亮度、对比度、色调、非零饱和度、清晰度、伽马、逆光、手动白平衡、手动曝光下的增益 |
| 照相机控制默认值 | `PageControls.ResetCamera(controls)` | 手动曝光、缩放、水平、垂直、滚动 |

两个页面均保留 AE、AWB、工频、低照度和 RGB 微调。饱和度为 0 时保留黑白模式。缺少的取景属性跳过。复位按顺序写入并回读，末尾复核 AE 和 AWB。写入失败会停止并抛出异常，先前已成功的设置仍生效。建议界面暂时禁用重复提交，结束或异常后都重读两页。请勿将分页复位绑定到全局 `Sc2336Xu.RequestDefaults()`。

## 旧版界面与当前库的区别

- 颜色开关可调用 `SetColorEnabled` 调节饱和度。原版系统页的独立颜色复选框不由本库控制。RGB 微调通过 `Sc2336Xu.SetRgb`，先锁定手动白平衡。
- P4 数字取景会影响输出 JPEG、拍照和录像。仅预览变换及鼠标操作由宿主完成。灰卡检查可参考工作源码中未打包的旧模块 `sdk/host/Gray.cs`，从 1920×1080 的原始 JPEG 中央取 192×108 像素检查亮度、均匀性和 RGB 偏差。当前 UVC DLL 不含该图像分析，单张灰卡也不能完成 VITA 比色验证。
- `GetTemperature` 返回 P4 片内测温状态和可空读数。`GetVoltage` 与 `GetCurrent` 依赖外接检测板。宿主应区分有效、过期、超范围和未连接状态。接线位置、60 秒统计、绘图和 CSV 由宿主实现。

## 开发验证

开发验证需完整 SDK 包中的 `tests` 和 `pc_tools` 源码。仅含 UVC 库的精简包可用 `Build.ps1` 重建 DLL。完整工程用 `Build.ps1 -WithTests` 构建后，`PageControlsOffline.exe` 在内存模拟源上检查滑条双向映射、自动模式、两页隔离、缺少取景能力和写入失败。它不会连接相机。

单独运行 `LiveControlsTest.exe --output NEW_DIRECTORY --color` 验证 XU8。保持同一视频源和视频流，先记录饱和度与设备记忆，再设置 137、关闭颜色、释放并重建标准控制实例。确认设备记忆仍为 137，恢复彩色后回读 137，最终恢复初始档位与颜色状态。这项检查不涉及断电重启。

独占实机的测试程序 `LiveControlsTest.exe --output NEW_DIRECTORY --pages` 仅接受指定 ED6325 相机。程序要求视频开流后 AE 已开启，除饱和度、白平衡、曝光、增益外的滑条均为默认值。测试会临时修改参数，结束时恢复开流后的初始设置并复核。查看生成的 `report.json` 中 `exit_code`、`restoration_verified` 和各页读数。结果只覆盖库调用、属性读回与视频接收，原版系统页的控件刷新及实际画质需另测。
