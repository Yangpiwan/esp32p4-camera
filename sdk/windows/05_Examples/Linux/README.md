# Linux 桌面相机控制

P4 固件处理图像。Linux 宿主从 V4L2 取视频，用本库读写相机参数。示例只做只读查询，不启动预览。普通 Linux 桌面或工控机使用系统的 `uvcvideo`，无需另外安装内核驱动。

## 先在无设备环境运行

在开发包根目录执行。预编译库支持 glibc x86_64 和 aarch64。musl 需在目标环境从源码编译，Android 使用单独的 USB 授权接口。

```sh
arch=$(uname -m)
libdir="$PWD/09_跨平台/Linux/$arch"
c++ -std=c++17 -I03_Include 05_Examples/Linux/read_controls.cpp \
    -L"$libdir" -lSC2336_Camera -o read_controls
LD_LIBRARY_PATH="$libdir" ./read_controls
```

不带参数时入口调用 `Camera_OpenDemo`，输出 `DEMO (simulated)`。模拟数值只能验证接入代码。实机模式不会自动切到模拟模式。

```sh
# 接板后再执行。把 video2 换成系统中本相机的视频采集节点。
LD_LIBRARY_PATH="$libdir" ./read_controls /dev/video2
```

## 实机约束

- `Camera_Open("/dev/video2", &h)` 限制为 `/dev/videoN` 真实采集节点。传空指针时要求恰好一台可识别且可访问的目标设备。多台相机时建议由宿主选择节点，拔插后重新识别。SDK 不会把任意第一台摄像头作为目标。
- 需要当前账户拥有节点读写权限，并能读取 `/sys/class/video4linux` 下关联的 USB 身份和描述符。SDK 核对 `303a:8000`、产品名 `Function EV SC2336 USB Camera`、活动配置的视频控制接口及扩展 GUID `29A47C80-E6F3-4EB1-9A82-15C598FE3541`。系统未暴露 sysfs、旧固件缺少扩展或产品名变更时会拒绝打开。容器内仅挂载视频节点可能不够。
- 标准控制使用 [V4L2 相机控制](https://docs.kernel.org/userspace-api/media/v4l/ext-ctrls-camera.html)，扩展控制按发现的单元号使用 [UVCIOC_CTRL_QUERY](https://docs.kernel.org/userspace-api/media/drivers/uvcvideo.html)。内核对 UVC 选择器的映射随版本而异，尤其是滚转角。先调用 `Camera_GetRange`。返回 `CAM_E_UNSUPPORTED` 时隐藏对应控件，切勿把该状态显示成当前值 0。若必须覆盖未映射的控制，可评估宿主自行提供的 `Camera_OpenUvc` 传输回调。不要在预览过程中强行解绑内核驱动。
- 曝光按 log₂ 秒整数读取，手动可写 −11 到 −5。启用自动低照长曝光后，可能读到 −4。平移和俯仰用整度，内核的角秒由库换算。色调沿用固件的百分之一度。自动曝光和自动白平衡的实时数值由宿主定期读取，内核缓存和取流状态可能影响刷新。打开、查询、关闭在同一工作线程上依次执行。写入失败后重读当前模式与数值，有可能已经切换至手动。
- 电压及电流取决于外接检测硬件。读取温度、电压或电流需要同时核对返回码和状态，不能把无效读数画为零。控制接口不会向视频、照片或录像叠字。
- 当前验收覆盖 Linux ELF 交叉编译、动态示例链接、26 个导出核对、两个架构的实际交付库各 51 次模拟设备 API 调用和 x86_64 离线 ioctl 测试。执行采用 Unicorn CPU 模拟，线程与内存由测试桩提供。尚未在实体 Linux 系统验证 uvcvideo、权限、自动模式数值、流控并发和实机读数。接板后需结合实际取流、控制回读及画面变化复核。

## 从源码复现

从开发包根目录编译离线测试。测试包含 Linux 后端源码，请勿重复链接 `linux_transport.cpp`。该测试使用合成的描述符和 ioctl 响应，覆盖错误设备标识、截断、单元选择、控制换算、自动模式、权限和设备断开。

```sh
c++ -std=c++17 -O2 -Wall -Wextra -Werror -I03_Include \
    05_Examples/Linux/linux_transport_test.cpp -o linux_transport_test
./linux_transport_test
```

交付库采用 Zig 0.13.0。下列命令在 `out` 下重建两个目标，保留原交付件。以本机 C++ 编译器编译时，去掉 `-target` 及其参数，使用 `c++` 取代 `zig cc`。

```sh
for cpu in x86_64 aarch64; do
    mkdir -p "out/$cpu"
    zig cc -target "$cpu-linux-gnu" -O2 -fno-exceptions -fno-rtti -std=c++17 \
        -Wall -Wextra -Werror -I03_Include -fvisibility=hidden -fPIC -shared -s \
        src/core.cpp src/demo.cpp src/uvc.cpp src/linux_transport.cpp \
        -Wl,-soname,libSC2336_Camera.so -lc -lpthread \
        -o "out/$cpu/libSC2336_Camera.so"
    zig cc -target "$cpu-linux-gnu" -std=c++17 -I03_Include \
        05_Examples/Linux/read_controls.cpp -L"out/$cpu" -lSC2336_Camera \
        -o "out/$cpu/read_controls"
    readelf -Ws "out/$cpu/libSC2336_Camera.so" | grep ' Camera_'
done
```
