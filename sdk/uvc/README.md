# SC2336 的 Windows UVC 标准控制与扩展接口

使用配套的 v1.8.x 固件。DLL 中的 `StandardControls` 提供 18 项 Windows 控制，包括 14 个图像及取景属性、两个自动开关、工频和低照度。底层 UVC 共 17 个标准选择器，水平和垂直移动共用一个选择器。`Sc2336Xu` 提供温度、供电、RGB、保存状态和恢复默认。上位机提供现有 DirectShow 视频源筛选器，SDK 不另开视频图表，不调用 WinUSB，也不需要启动器、注册 COM 组件或安装扩展插件。

SDK 1.5 新增 [开流自动曝光、滑条映射和分页复位](PageControls.md)。这些接口供宿主自行接入。原版 AMCAP 使用系统属性页，无需加载此 DLL。

## 接入

引用 `SC2336.Uvc.dll`。在持有筛选器的 COM 线程内创建、串行调用和释放两个对象。也可只使用其中之一。传入源筛选器的 COM 对象，例如实现 `IBaseFilter` 的相机源。请勿传视频渲染器、窗口句柄或另一个进程的对象。原版 AMCAP 不向外部程序直接提供它内部的筛选器。宿主自行选择相机与管理图表，SDK 释放时仅解除引用。

## 自动值和颜色显示

宿主在自己的 STA 界面线程打开设备，使用 Windows 消息循环。界面关闭或换设备时先释放 live，再释放 controls。每次采样顺序读白平衡、曝光和增益，不能当作某张 JPEG 的元数据。默认间隔 250 ms，实际间隔受线程和驱动忙闲影响。回调中只更新显示，避免触发滑块事件回写手动值。读数或界面回调异常会停表并通知一次，重新连接后再启动。

```csharp
// 这两个引用由窗口保存到关闭时。下列标签均由上位机提供。
var controls = SC2336.Uvc.StandardControls.Attach(sourceFilter);
var live = SC2336.Uvc.LiveControls.Start(controls, s => {
    wbLabel.Text = s.WhiteBalance.Value + " K";
    exposureLabel.Text = s.Exposure.Value.ToString();
    gainLabel.Text = s.Gain.Value.ToString();
    wbModeLabel.Text = s.WhiteBalance.Automatic ? "自动" : "手动";
    aeModeLabel.Text = s.Exposure.Automatic ? "自动" : "手动";
}, error => statusLabel.Text = error.Message, 250);
```

`controls.GetColorEnabled()` 检查当前饱和度非零。`controls.SetColorEnabled(false)` 记住原非零饱和度并写 0，从黑白恢复彩色时传 true，优先读取设备保留的非零档位。XU8 不可用、报文错误或不在控制范围时，回退到本次连接的非零档位，无记录时取驱动默认值 128。该操作会影响相机 JPEG 和可保存的图像设置，不会启用 Windows 灰色的 ColorEnable 复选框。

`Sc2336Xu.GetNotificationCounts()` 用于诊断固件 v1.8.2 的第 7 项扩展，低 16 位 WhiteBalance，高 16 位 Exposure，仅计 USB 完整传输，按会话清零。旧固件可跳过此项。Windows 的 [自动更新事件](https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/ksevent-vidcap-auto-update) 需要客户端自行注册并重新读取。设备通知无法指示另一程序修改编辑框，原版 AMCAP 无需加载本库。

## 标准控制

```csharp
using SC2336.Uvc;

// 以下只读。主机可根据设备实际能力隐藏缺少的属性。
using (var controls = StandardControls.Attach(sourceFilter))
{
    foreach (ControlId id in System.Enum.GetValues(typeof(ControlId)))
    {
        ControlRange limits;
        if (!controls.TryGetRange(id, out limits)) continue;
        ControlReading current = controls.Get(id);
        // 驱动的 Minimum、Maximum、Step、DefaultValue、SupportsAuto 用于构建控件。
        // current.Value 为实际读数，current.Automatic 为该属性的模式。
    }
    PowerLineFrequency frequency = controls.GetPowerLine();
    bool? lowLight = null;
    try { lowLight = controls.GetLowLight(); }
    catch (System.NotSupportedException) { /* 旧固件未提供此开关 */ }
}
```

下表列出 v1.8.x 对应的 Windows 档位。每次连接都应查询 `GetRange`，请按实际暴露的范围和步长传值。`ControlId` 仅供此 SDK 使用，不能当作 USB 选择器。

| 控制 | 方法参数 | 取值与单位 |
| --- | --- | --- |
| 亮度 | `ControlId.Brightness` | −128～127 |
| 对比度、饱和度、锐度 | `Contrast`、`Saturation`、`Sharpness` | 各 0～255 |
| 色调 | `Hue` | −18000～18000，每格 100，100 表示 1° |
| 伽马 | `Gamma` | 1～500，100 表示 1.00 |
| 白平衡与自动白平衡 | `WhiteBalance` | 2600～10000 K，每格 100 K，`Automatic` 表示自动状态 |
| 曝光与自动曝光 | `Exposure` | 手动 −11～−5，单位为 log₂ 秒，−5 对应 31.25 ms。低照度下自动读数可达 −4。不能传固件的 100 µs 计数 |
| 增益 | `Gain` | 0～192。显式调用 `SetManual` 调整增益时，自动曝光随之转为手动 |
| 逆光补偿 | `BacklightCompensation` | 0 关闭，1～4 分级增强 |
| 水平、垂直取景 | `Pan`、`Tilt` | 各 −10～10，每格 1。正数分别向右、向上，0 居中 |
| 旋转 | `Roll` | v1.8.2 支持 −180～180° 每步 1°，v1.8.0 和 v1.8.1 步长 90°，正值顺时针。−180 与 180 方向相同，回读保留指定的符号 |
| 数字变焦 | `Zoom` | 0～200，步长 25。100 为原画幅。向左缩小并居中补黑，向右裁切放大 |
| 防闪烁工频 | `PowerLineFrequency` | `Off`、`Hz50`、`Hz60`，通过标准 KS 属性 13 读取和设置 |
| 低照度补偿 | `GetLowLight()`、`SetLowLight(bool)` | 相机控制 KS 属性 19。允许自动曝光在暗处降低采集帧率 |

写入示例中的每一行都会改变相机参数。由宿主根据用户操作选择调用，保存原值便于恢复。

```csharp
using (var controls = StandardControls.Attach(sourceFilter))
{
    var wb = controls.SetManual(ControlId.WhiteBalance, 5700);
    var gain = controls.SetManual(ControlId.Gain, 20);
    var hz = controls.SetPowerLine(PowerLineFrequency.Hz50);
    var ae = controls.SetAutomatic(ControlId.Exposure, true);
    var lowLight = controls.SetLowLight(true);
    var zoom = controls.SetManual(ControlId.Zoom, 150);
    var pan = controls.SetManual(ControlId.Pan, -2);
    var tilt = controls.SetManual(ControlId.Tilt, 1);
    var roll = controls.SetManual(ControlId.Roll, -90);
}
```

- `SetManual` 检查范围与步长。对白平衡和曝光，该方法同时选择手动模式。对 v1.7.7 及后续版本，调用 `SetManual` 调整增益会锁定快门并退出自动曝光，之后应刷新曝光模式与低照度。新版固件在 AE 下会忽略系统页的默认增益 0。SDK 1.5 明确设置手动增益 0 时先锁定曝光。更早的固件须先锁定曝光再写增益。
- 低照度在 v1.8.2 下开启暗部提亮，自动曝光还允许延长快门。手动下只提亮暗部，是本机扩展。旧版在手动下可能拒绝。切换曝光模式自动清除此开关。低照度下 Windows 可能仍报告 −11～−5 的范围。SDK 仅在曝光为自动且低照度已确认开启时接受 −4 的读数，对应约 62.5 ms。手动传入 −4 会被拒绝。用 `SetAutomatic(ControlId.Exposure, false)` 锁定时，−4 会落在手动上限 −5。亮场不保证降帧。
- 取景由板端在 JPEG 编码前完成，输出仍为 1920×1080。用 `IAMCameraControl` 的驱动档位，ED6325 上平移和俯仰每格 1 对应 USB 的 3600 角秒，实际执行数字裁切。启动时若未分配到取景资源，四个取景属性都不可用。取景和低照度只在本次上电期间有效。
- 工频和低照度各自通过 `IKsPropertySet` 查询，首次 GET 不可用时尝试 `IKsControl`。本机 SET 使用手动标志 2，GET 可返回标志 0。工频可在 50/60 Hz 间切换。原生独立颜色属性在本机不可用，应用可通过 SetColorEnabled 走饱和度。
- 同步写入最多轮询 5 次，图像及取景属性每次间隔 100 ms，工频和低照度间隔 120 ms，另计驱动调用时间。返回值来自实际 GET。自动模式核对模式位，手动模式同时核对档位。SDK 不重发 SET。遇异常时应重读，单次失败仍可能已经改变设备。持久化状态通过 `Sc2336Xu.GetPersistence()` 查询。

### 缩放与旋转

`Zoom` 是滑块档位。横向全幅在 100 档占满画面。0 档保留完整视场，图像宽高均为原来的一半，四周补黑。

| `Zoom` 档位 | 0 | 25 | 50 | 75 | 100 | 125 | 150 | 175 | 200 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 相对倍率 | 0.5× | 0.625× | 0.75× | 0.875× | 1× | 1.25× | 1.5× | 1.75× | 2× |

`Roll` 为 ±90° 时，竖向全幅按比例置于 1920×1080 画布中央，两侧补黑。此时倍率以竖向全幅为基准，硬件缩放按 1/16 量化。属性回读表示相机已接受的档位，像素效果需检查后续 JPEG。

- 设置 `Zoom` ≤100 会将 `Pan` 和 `Tilt` 回中。在这些档位写入任一非零偏移会自动放大到 125 档，随后应重新读取三个相关值。
- 恢复带偏移的取景时先放大，再写两轴，最后恢复原倍率和旋转。仅需回到全幅时设置 `Zoom=100` 与 `Roll=0`。
- v1.7.7～v1.7.9 的 `Zoom` 为 100～200，`Roll` 仅有 0 和 180°。升级后若宿主仍报告旧范围，先释放原筛选器并重新连接，再次查询范围。

## 扩展控制

```csharp
using SC2336.Uvc;

// sourceFilter 由宿主创建并加入自己的视频图表。
using (var xu = Sc2336Xu.Attach(sourceFilter))
{
    var temp = xu.GetTemperature();
    string temperature = temp.IsValid
        ? temp.Celsius.Value.ToString("F1") + " °C"
        : temp.Status.ToString();

    var voltage = xu.GetVoltage();
    var current = xu.GetCurrent();
    var rgb = xu.GetRgb();
    ProfileFlags save = xu.GetPersistence();
}
```

`Attach` 在当前源筛选器上枚举 KS 节点，按 GUID `29A47C80-E6F3-4EB1-9A82-15C598FE3541` 查询。USB 描述符中的实体号 4 与 Windows 拓扑节点编号分别由两端管理。可用 `NodeId` 记录运行时匹配的节点号。构造与读取只使用 GET。宿主断开图表前应先释放 `Sc2336Xu`，再自行释放源筛选器。重新插拔后需重新取得筛选器并调用 `Attach`。

## 数据与状态

多字节字段使用小端序。每次调用独立读取，不保证多项采样在同一时刻。测量值无效时返回 `null`，同时保留设备状态。读取接口、报文长度或 RGB 范围异常时抛出异常，宿主应清除旧数值。

| 选择器 | 公开方法 | 返回内容 |
| --- | --- | --- |
| 1 | `GetTemperature()` | P4 片内温度。状态为 1 且在 0～100 °C 范围时 `IsValid` 为真。0.1 °C 为协议刻度。不能代表人体、环境或镜头温度。 |
| 2 | `GetVoltage()` | 供电检测板电压。状态 2、7 或 8 且读数在 3500～5700 mV 时有效。 |
| 3 | `GetRgb()`、`SetRgb(red, green, blue)` | 三个通道均为 0～100，50 居中。SET 后自动 GET 验证三通道。 |
| 4 | `GetResetCode()`、`RequestDefaults()` | GET 固定返回 0。只有显式调用后者才发送写入值 1。 |
| 5 | `GetPersistence()` | 返回 `ProfileFlags` 位图。存在、待提交、保存错误、已加载、已有存档分别为 4、8、16、32、64。 |
| 6 | `GetCurrent()` | 供电检测板电流。状态 2 且读数在 0～3000 mA 时有效。 |
| 7 | `GetNotificationCounts()` | 可选只读通知计数。 |
| 8 | `GetLastSaturation()` | 可选只读，1 字节，1～255。黑白时仍可读上次彩色档位，无历史时设备返回 128。 |

请先检查 `IsValid`，再显示 `Celsius`。状态无效或载荷越界时 `Celsius` 为空，不能用 0 替代。状态 1 的 0 °C 是有效数据。早期固件会将低于 20 °C 的值报告为状态 5，新库同样隐藏该状态。

设备缺少 XU8 时仍可使用标准接口。直接读取 `GetLastSaturation()` 时请处理不支持、读失败及无效数据。标准颜色接口只在由黑白恢复彩色时尝试读取扩展，实际写入仍走标准饱和度，并对写后读数进行检查。

### RGB 与恢复默认

通过宿主已有的 `IAMVideoProcAmp` 白平衡控制先选择手动模式并确认读回，再调用 `xu.SetRgb(51, 50, 50)` 等操作。此例将 R 上调到 51。建议先保留 `GetRgb()` 返回的三个值，便于恢复。

`RequestDefaults()` 会改变图像参数并触发相机保存。应由用户明确确认后调用。口内 50 Hz 固件会恢复到白平衡手动 5700 K、自动曝光、中性 RGB、逆光关闭及 50 Hz。USB 写入成功、图像参数已回读和相机已完成保存是三个独立结果。复位过程可能仅部分生效，调用后应重新读取标准图像属性、工频和 RGB。读取复位码始终为 0，不能用来判定操作成功。

检查持久化状态时优先看 `Error` 与 `Dirty`。含有 `Stored` 的同时仍可能有新参数待保存。需要等待待提交位和错误位均清除，并确认 `Stored`。通信异常时先重新读取，不自动重发写入。回读不等于已经验证过断电恢复。

## 编译与验收

类库用 .NET Framework 4.x 编译为 AnyCPU，可由 x86 或 x64 宿主加载。验收程序使用 x86。重编 SDK 需要 `Build.ps1` 和同目录全部 `.cs` 文件。编译验收程序还需要完整工程中的 `pc_tools` 和 `tests`。离线程序 `UvcTemperatureOffline.exe` 调用实际 DLL 检查温度报文，`PageControlsOffline.exe` 和 `LiveControlsOffline.exe` 以模拟数据验证分页和回读，均不打开相机。

```powershell
# 在完整工程根目录执行。去掉 -WithTests 可只编译 DLL。
powershell -NoProfile -ExecutionPolicy Bypass -File .\sdk\uvc\Build.ps1 -Output .\out -WithTests

# 以下命令会访问真实设备。使用新的输出目录，先关闭占用相机的其他程序。
.\out\UvcSdkTest.exe --output .\read-result --read
.\out\StandardControlsTest.exe --output .\standard-read --read
```

`StandardControlsTest.exe --output .\standard-write --exercise` 先保存 `before.json`，将亮度临时改变一档，轮流设置 60 Hz 和 50 Hz，再分别恢复原始工频和亮度并回读。初始为 60 Hz 时先切至 50 Hz。`report.json` 记录结果。标准测试仅核对驱动回读，不验证断电保存或画面防闪效果。

`StandardControlsTest.exe --output .\camera-write --camera` 需初始为自动曝光且四项取景和低照度均可用。程序保存初始状态，按驱动范围逐档检查缩放、回中、非零偏移自动放大、双轴联动与旋转，再切换低照度。退出时尝试恢复五项并核对。`report.json` 中，v1.8.2 应记录 `zoom_steps=9`、`roll_steps=361`，v1.8.0 和 v1.8.1 为 9、5。若为 5、2，则仅覆盖旧范围。`--read` 和 `--exercise` 允许旧设备缺少新增属性，`unavailable` 记录缺项。`--camera` 遇缺项会在写入前停止。

下列写入选项针对 `UvcSdkTest.exe`。

`--read` 是默认操作，不写设备。以下两种写入测试在完整工程下分别运行，结束会尝试恢复原值。测试程序仅接受单台 SC2336-ED6325 的 UVC 接口，生成 `report.json`。写入前另保存 `before.json`。

- `--exercise` 在手动白平衡下将 R 暂改一档并回读。初始为自动时先临时锁定 5700 K，结束时恢复原 RGB 和原白平衡模式。
- `--defaults` 只在口内默认值、自动白平衡、自动曝光、RGB 全 50、逆光关闭且能读取当前工频时执行。自动项依据模式与设备声明的默认档判断，允许读数随场景变化。随后检查口内 50 Hz 复位结果，再恢复原模式与原工频。

退出码 0 表示所选检查通过，1 表示未满足前置条件或测试失败，2 表示恢复、参数或文件异常。写入操作中不要强行终止进程或拔线。标准测试检查属性回读，扩展写入测试另外等待相机提交，异常时以报告和重新读取的实际状态为准。
