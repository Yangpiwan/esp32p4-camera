# SC2336 220D 口内标准 v1.8.7 开发说明

本目录是 Function EV V1.6 的固定工程，使用 ESP-IDF 5.5.3。参阅 [UVC 协议](sdk/protocol/UVC.md) 和 [实板记录](sdk/验证记录.md)。

P4 的 J15 同时枚举 UVC 和 WinUSB。图像调节及实时遥测走 UVC，独立维护通道用于双槽应用升级。发布镜像出厂 50 Hz，UVC PU3 选择器 05 可在线切换工频。编译参数只设出厂默认值。切换工频和逆光时持有 ISP 锁，保留两套静态配置，官方 IPA 接口成功后才切换生效值。

## 恢复与读回

上电由 main/camera_profile.c 应用彩色和自动曝光。持久化快照保留最后一次成功设置的非零饱和度。XU8 读恢复档，PU3 读实时值。main/camera_uvc.c 在有效视频 COMMIT 恢复曝光自动，暂停恢复仍走 start_cb。板内保存与界面行为见 [实板记录](sdk/验证记录.md)。

## 采集路径

- SC2336 双通道 RAW10 → ESP Video 的 P4 ISP → RGB565 → 硬件 JPEG 420 → UVC 的 MJPEG。入口 main/main.c，采集和归还缓冲见 main/camera_service.c。
- tools/scenes.py 从锁定的乐鑫 ECO5 源表生成口内档。tools/scene.cmake 核验文件摘要并复制到 cfg/active.json。220D 通过 balance_green 对 31×18 的 Gr/Gb 镜头表做平滑差值与对称限幅，保持平均值。官方 esp_ipa 生成 C 表。tools/isp_camera.cmake 只改构建目录的管线副本，main/camera_isp_controls.inc 在相同的锁中接入 UVC 锐度控制。
- AGC 配置 gain.max 设为 16 倍。P4 交给传感器之前还会对自动增益指令再次限幅。手动设置使用独立通路，保留 0～192 共 193 档。增益菜单的 128 对应 16 倍，174 对应 46 倍。自动曝光期间写入非零 UVC 增益会切手动并保留当前快门。默认增益 0 保留自动，手动曝光后写 0 才固定零档。低照长曝光先回到常规帧长。
- 1/8/12/65 倍节点按距离选取。高阈值依次为 68/68/70/72，低阈值为 2，高频系数依次为 36/32、35/32、34/32、32/32。前两档的 3×3 模板为 [2,1,2]、[1,4,1]、[2,1,2]，中频系数 6/32。后两档的模板为 [1,2,1]、[2,4,2]、[1,2,1]，中频系数 1/32。强边缘仍通过高频分支。两个模板权重均为 16。切换按节点的最近距离，不能把 12 当作精确切换阈值。
- 早期网纹模型只针对对应模板和假定的线性分支，不等同于新配置的实拍改善率。可用 tests/uvc_image_evidence.py 读取实板 JPEG 和验收日志，量化局部两像素周期。
- UVC 锐度默认 52，调节时同时影响中频和高频。灰卡比较保留固定档位。低于 52 联动官方 Bayer Filter，0 档降噪级别 20。回到 52 恢复 IPA 当前增益节点。高于 52 逐步抬高低阈值至 10，降低高阈值，增强中频。1/8 倍节点最高档用 13 和 60/32，12/65 倍节点用 16 和 40/32。极限档仍可增加噪声，比较颜色请保持 52 档。
- 逆光由 ISP 联合调整中央九区权重、亮度目标及暗部响应，每档目标加 6，伽马按用户值的 7% 递增，有效值封顶 500。0 档恢复原曲线。
- 取景由 main/camera_ptz.c 在采集任务调用官方 PPA SRM，独占一块对齐的 PSRAM 输出缓冲，JPEG 编码完成前不可复用。横向 175 档向右补一列，末行裁去一行。缩放 0～200，每档 25，100 是全幅。滚动 ±90° 时等比旋转，倍率按硬件的 1/16 步长取整，两侧留黑。默认直通。滚动范围 ±180°、步长 1°。非直角由 P4 按块逆向采样，取景参数变化的首帧用 2×2 块预览，随后逐像素采样，斜线可能有锯齿。拖动中允许合并请求，不能要求每个写入都有单独的 JPEG。如分配失败，设备描述符隐藏 PTZ，基础采集保留。
- 低照度由 main/camera_low_light.inc 将 ISP 伽马倍率增加 0.38，叠加逆光系数后封顶 500。手动快门和增益保持原档。自动曝光另调整 IPA 快门上限。tools/isp_camera.cmake 仅在锁定版本的 SC2336 构建副本挂接 main/camera_vts.inc。两张官方 1080p 双通道 RAW10 30/15 表仅帧长两字节不同。超过 1194 行时先扩到 2400 行，恢复时先缩短快门再切回 1200 行，VTS 写后读回。应用层没有任意寄存器写入口。
- 温度由 main/chip_temperature.c 约每秒采样，J15 健康字低 12 位保留，主机独立核验 CRC 和过期状态。回退到 v1.7.2 保留测温，v1.7.1 不提供温度。

- 自动白平衡、曝光切换时在 ISP 锁内更新模式并投递实际值，之后每 100 ms 从与 GET_CUR 相同的数据源采样。VC 端点合并重复事件。扩展单元第 7 项统计 USB 完成的两类数值通知。白平衡是由红蓝增益反推的近似色温，曝光是驱动成功提交的快门行数换算值。主机是否同步刷新由属性页实现决定。
- 测试源码 WindowsPropertyPageTest.cs 仅加载本测试进程的系统页。WindowsUvcSceneTest.cs 记录独立驱动读数与原始 JPEG。两者均先限定设备身份和空闲状态，不依赖原版 AMCAP 进程。

## 离线编译与复核

Windows 使用 ESP-IDF 5.5.3。Python 3.11 或 3.12 需支持 pyelftools、Unicorn 2.1.4、NumPy 及 Pillow。开发路径宜短且不含空格。下列脚本不打开设备。若重新构建改变 APP 摘要，需重新核对上位机镜像清单。

~~~powershell
./tools/Build-Flash-Camera.ps1 -BuildOnly -Scene dental
python -B tools/scenes.py
python -B tools/archive_scene.py dental build/scene-checks
python -B tests/run_offline.py build/offline
python -B tests/run_linked_elf.py build/offline
python -B tests/uvc_native_elf.py build/offline
python -B tests/vts_sensor_test.py build/vts
python -B tests/isp_parameters_elf.py . build/offline
python -B tests/chip_temperature_elf.py build build/thermal
python -B tests/power_elf.py build build/power
python -B tests/j15_boot.py build/bootloader/bootloader.elf
python -B tests/test_grid_metrics.py
python -B tests/grid_model.py cfg/sc2336_dental_standard.json
python -B tests/grid_quantization.py cfg/sc2336_default.json cfg/sc2336_dental_standard.json
~~~

- tests/isp_parameters_elf.py 先确认 APP、ELF、输入与离线控制表一致。在 RISC-V 模拟器执行增益选表、元数据过滤、ESP Video、官方锐化驱动和 HAL 写寄存器指令。寄存器映射是内存，帧切换由脚本模拟。其余模块在驱动入口截获。实机帧同步和像素不在模拟范围内。
- tests/grid_model.py 可追加原始 JPEG 路径，仅以旧图 Y 分量作压力输入。tests/grid_quantization.py 的前两个参数是对照和新配置，后续可带一组量化表相同的 JPEG 来指定亮度量化表。采用合成灰面验证 8×8 DCT，未仿真光学、真实 RAW、RGB565 取整、硬件编码误差和时序。
- tests/early_samples.py 仅复算开发机保存的首测与后续镜头实验样本。实拍文件不进入源码包。通用 JPEG 评分工具在 tests 下。
- tests/j15_roundtrip.py 用独立模拟目录作参数。在其中的 v10 与 v11 子目录分别放置旧、新版本的 function_ev_sc2336.bin、同名 ELF、对应 offline.json 和同一份合成 synthetic.jpg。在目录顶层用 .NET Framework 的 x86 csc 单独编译 pc_tools/J15/Updater.cs 为 J15Offline.exe，不定义 BOARD_LAB。不要使用历史的实机探测脚本作离线验证。
