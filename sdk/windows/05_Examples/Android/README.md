# Android USB Host 接入

本例面向支持 USB Host 的 Android 设备，按 API 21 及以上编写。使用配套 1.8.7 固件的 SC2336。提供 Java 参数控制和遥测接口，视频预览、录像及授权界面由宿主实现。

## 放入已有应用

1. 保持 SDK 的 `03_Include`、`src`、`05_Examples/Android` 相对位置。把 `Sc2336.java` 复制到应用的 `app/src/main/java/example/sc2336/`。类名、包名与 JNI 导出符号配套。启用混淆时在应用规则中加入 `-keep class example.sc2336.Sc2336 { *; }`。
2. 使用 Android Studio 的 NDK、CMake 构建。若 SDK 根目录放在 `app/sc2336/`，在模块 `build.gradle.kts` 加入下方配置。已有原生项目可直接在主 CMake 文件中 `add_subdirectory` 此目录。示例从源码编译，无需加载 Windows DLL。
3. 在应用清单声明 USB Host 和相机权限。在宿主界面完成运行时相机授权、用户选机和 USB 授权，确认回调对应同一台设备后交给工作线程。目标 SDK 28 及以上访问 USB 视频类设备还需要 CAMERA 权限。参阅 [Android USB Host](https://developer.android.com/develop/connectivity/usb/host) 和 [UsbManager 权限说明](https://developer.android.com/reference/android/hardware/usb/UsbManager#hasPermission(android.hardware.usb.UsbDevice))。

```kotlin
android {
    externalNativeBuild {
        cmake { path = file("sc2336/05_Examples/Android/CMakeLists.txt") }
    }
}
```

```xml
<uses-feature android:name="android.hardware.usb.host" android:required="true" />
<uses-permission android:name="android.permission.CAMERA" />
```

## 单线程读数

以下 Java 代码放在已经获得授权的工作线程，调用方处理 IOException 和 SecurityException。示例默认只读。

```java
// import example.sc2336.Sc2336;
int[] wb = Sc2336.read(manager, device, Sc2336.WHITE_BALANCE);
int[] ae = Sc2336.read(manager, device, Sc2336.EXPOSURE);
double chipC = Sc2336.temperatureC(manager, device);
// wb[0] 为 K，ae[0] 为 log2 秒。下标 1 等于 1 表示自动。
// 用户明确点击后才调用以下写接口，写入会改变相机设置。
// Sc2336.setAuto(manager, device, Sc2336.EXPOSURE, true);
// Sc2336.setManual(manager, device, Sc2336.WHITE_BALANCE, 5700);
```

- 按设备 VID/PID、单配置、唯一 VC、CT1、PU3 和 XU4 的 GUID 及控制位核对。SDK 再只读探测 XU4、XU5。若接口忙、描述符不符或权限不足，停止操作。只以 `claimInterface(vc,false)` 申请控制接口，不强制卸载驱动，不占用视频流或升级接口。
- 每次操作都在同一线程打开、调用、关闭。仅适合低频单次演示。连续调参时可将多个 C 调用合并在一次 JNI 会话内，禁止跨线程或跨调用缓存此处的 JNIEnv、局部引用或栈上 Bridge。宿主已有视频连接时应协调独占权，复用已验证连接并由原所有者负责关闭。
- [controlTransfer](https://developer.android.com/reference/android/hardware/usb/UsbDeviceConnection) 使用 SDK 指定的单次超时，目前 1000 ms。一次逻辑操作含多次 USB 请求。负值返回 CAM_E_IO，短包返回 CAM_E_DATA，失败不自动重发写请求。温度暂不可用时状态随异常返回。拔线后停止任务，重新连接并授权。
- 设备返回错误时可捕获 `Sc2336.Failure`，读取 `code` 和 `state`。非遥测状态为 −1，遥测须先看错误码，传输失败时没有可信状态。授权失败或连接失败按前文处理。离线编译及模拟传输无法证明手机 USB Host 支持、应用授权或实机效果。

## 业务接口

每个方法的前两个参数都是已授权设备对应的 `UsbManager` 和 `UsbDevice`，表格仅列出其余参数。控制编号使用类内的 16 个常量。

| Java 方法 | 结果或使用边界 |
| --- | --- |
| `range(id)` | 最小、最大、步长、默认、支持自动标志，依次数组返回 |
| `read(id)`、`setManual(id,value)`、`setAuto(id,enabled)` | 读取实际值与自动标志。自动切换仅支持白平衡和曝光。显式写增益会关闭自动曝光 |
| `toSlider(id,value)`、`fromSlider(id,position)` | 原生数值与 0～100 的离散映射。档位经舍入，往返可能损失精度。仅转换，不写参数 |
| `setColorEnabled(enabled)`、`lastSaturation()` | 色彩开关与板端记忆档。读 SATURATION 为 0 表示黑白 |
| `rgb()`、`setRgb(r,g,b)` | R/G/B 为 0～100，50 居中。自动白平衡下仅允许全归中 |
| `temperatureC()` | P4 芯片温度，摄氏度。读数无效时抛出异常 |
| `voltage()`、`current()` | 分别返回 [mV,状态]、[mA,状态]，需对应检测硬件。状态 2 均有效，7 和 8 仅电压有效 |
| `persistence()` | 无符号 32 位标志，以 long 返回。位掩码 4 支持保存状态、8 待提交、16 异常、32 开机曾加载、64 存在已核对记录，可能是旧记录。接收成功与断电保存分开判断 |
| `notificationCounts()` | 白平衡和自动曝光通知次数，16 位回绕。无法证明 UI 已刷新 |
| `resetPage(page)` | IMAGE_PAGE 或 CAMERA_PAGE，仅重置对应页手动滑条，保持自动状态。多项写入失败后须重读 |
| `restoreDefaults()` | 设备级恢复会影响两页和自动模式，仅在用户确认后显式调用。随后用 persistence 检查保存状态 |

```java
int[] limits = Sc2336.range(manager, device, Sc2336.SHARPNESS);
int position = Sc2336.toSlider(manager, device, Sc2336.SHARPNESS, limits[3]);
int[] rgb = Sc2336.rgb(manager, device);
long flags = Sc2336.persistence(manager, device);
try {
    int[] voltage = Sc2336.voltage(manager, device);
    // voltage[0] 为毫伏，voltage[1] 为检测状态。
} catch (Sc2336.Failure failure) {
    // code == -12 表示读数不可用，按 state 展示未接、过期等状态。
    if (failure.code != -12) throw failure;
}
```

示例不会自动执行写入或复位。若需连续读电压或实时拖动，应用应在单独的工作线程上合并会话和请求，并正确处理断开。
