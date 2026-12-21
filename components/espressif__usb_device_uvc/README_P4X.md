# P4X-EYE UVC 本地适配

本目录源自 Espressif `usb_device_uvc 1.2.0~1`，保留 `license.txt` 及各源文件版权。fix1当前默认使用单路 MJPEG、标准UVC1.1、USB 2.0 High-Speed Bulk。视频流在VS alt0直接提供Bulk IN端点0x81，wMaxPacketSize=512；不需要ISO的alt1开流。组件保留ISO对照配置及其测试，这不是面向所有UVC模式的通用组件分支。

主要差异：

- `tusb/usb_descriptors.h` 将 bcdUVC 声明为1.1；`patch_tinyusb_video.py` 对锁定的 TinyUSB `0.21.0~6` 生成视频类副本，Probe/Commit线上长度与GET_LEN均为34字节，内部结构仍48字节。标准VC/VS接口协议字段也同步改为0，生成版 `videod_open` 接受该协议。Payload头设置EOH。
- 生成过程核对上游完整源文件SHA-256及替换点数量；上游升级时拒绝套用。`CMakeLists.txt` 将TinyUSB的视频类、USB core和DWC2三个编译单元替换为build目录的生成副本；原文件及三个摘要均核对后才生成。不会改写 `managed_components`。
- 原任务用毫秒节拍，会把333333个100ns截断成33ms；本地 `uvc_stream_clock.*` 保留100ns周期，不追赶过期节拍。每轮给RTOS让出一个tick，失败与空帧也不会忙循环。
- 初次USB提交拒绝时清理TinyUSB已占用的帧状态；异步端点失败与后续分包拒绝也归还缓冲并单独报告失败，避免永久busy或把失败帧计为完成。
- 2026-12-04分离Bulk端点最大包长与UVC传输容量：HS描述符仍512字节，UVC payload及实际发送缓冲由ENOMEM修复时的1024字节提高为16KiB；FS分别为64/128，ISO保持原值。Ubuntu 5.4.0-216.236的`uvc_alloc_urb_buffers`只尝试大于一个USB包的分配，旧512/512配置会在调用分配器前直接返回0，继而开流返回ENOMEM。16KiB对应该驱动单URB最多32个HS包，220KiB JPEG的设备传输/回调数由221降至14；这是静态传输几何改进，不代表已在VMware上测得30FPS。payload缓冲多占15360字节内部RAM，端点FIFO不随它扩为16KiB。尾payload若小于协商容量且长度恰为USB最大包长整数倍，生成版补ZLP结束主机URB；直到ZLP完成才报告整帧发送完成，拒绝/异步失败仍走失败归还。
- 每次提交前记录本次payload长度，完成回调即使返回SUCCESS也必须核对`xferred_bytes`。短/超长完成会把整帧按失败归还，不能跳过未发送字节后报告成功。该fail-open缺陷已通过故障注入先RED再GREEN；尚无用户坏帧原JPEG或USB回调证据，不能据此断言历史坏JPEG就是由该缺陷产生。传感器时序和JPEG质量不因本次传输优化改变，真实Ubuntu及Windows板测由整机验收另行确认。
- `uvc_sync_input` 用互斥锁串行开停采集输入，视频任务按实际USB状态同步。对保留的ISO对照模式，生成版 `_open_vs_itf` 在alt0保留有效COMMIT与最大payload，重新alt1时不需要主机再次COMMIT；没有有效提交时拒绝alt1，避免0字节payload不推进。该alt0/alt1切换规则不应当成当前Bulk端点布局。
- Bulk应用关闭后可能没有alt切换，重新COMMIT不能只清软件busy。`compat/` 分别在DWC2取消旧IN/flush FIFO、USB core归还busy、视频类排空旧完成事件；成功后才用带token的barrier放开reset gate。新COMMIT保留SNAK停止后硬件数据toggle，SET_INTERFACE才重置DATA0；已分配的固定512字节端点FIFO继续复用。任一确认超时或barrier排队失败，都拒绝本次请求并保留gate关闭，不能把仍在途的transport归还给采集任务。
- 本候选固定ESP32-P4：main与TinyUSB任务均CPU0，DWC2还核验USB中断句柄所属核与当前核一致。取消临界区屏蔽同核IRQ，配合事件队列barrier排空旧完成。视频复制/提交与reset gate共用input_lock，锁内复核epoch，防止另一核在取消后用旧clock提交。
- 任务创建结果逐项检查；失败返回NO_MEM并收尾，只等待实际创建的任务，所有等待有界。收尾失败不会伪造READY。
- `video_task` 独占transport拷贝和调度状态。USB真正接受整帧后，直到完成/失败事件才允许复用；停流/重开排空旧通知。suspend保留在途帧所有权，resume对仍活动的协商流重新启动采集输入，不要求主机再次COMMIT。

`UVC_STATS`每约5秒打印累计submitted/completed/submit_failed/transfer_failed、空帧、超限和旧事件；`dt_us`及`completed_delta`用于核对实际USB完成率。completed仅表示TinyUSB整帧发送回调成功，不能证明PC已解码或归档。统计来自真实发送路径，不把get_cb调用数当USB完成数。

## Bulk默认模式与ISO对照

2026-11-30的ISO预检收到450个包，其中39个短包全部是1021字节的整数倍，对应板端39次transfer_failed；严格解码失败。1021为ISO端点1023字节减去2字节UVC头的有效载荷。该结果证明30fps包时间戳不能代替完整JPEG验收，ISO保留作问题对照，不再作为fix1默认模式。

切到标准UVC1.1 Bulk后，同日15秒预检收到451包并严格解码451帧，实测30.0fps、无连续重复图、无解码错误；板端预检未见transfer_failed。证据分别保存在项目档案 `evidence/camera_fix_soak_20261130/preflight_15s` 与 `bulk_preflight_15s`。较长持续运行及应用关闭后重开的最终计数、配套固件身份和结论见整机报告；单次持续运行不能替代生命周期验收，本节只陈述上述预检。

Windows 7官方驱动支持UVC1.1的Bulk和ISO两种传输；选择Bulk仍使用系统摄像头接口，并非改为专用USB协议。Windows 7与具体虚拟机本轮尚未实测，不能从现代Windows预检推定其兼容验收完成。配置依据及待测矩阵见 [UVC兼容性依据](docs/UVC兼容性依据.md)。

## 流中PROBE与停止诊断

一次后续长测在约12分55秒出现UVC_STREAM_STOP，随后传感器仍采集、视频不再发布；该次长测保留失败。此前未记录触发时的USB控制请求，不能把本次停流确定归因于某一主机操作。

静态核对发现独立的确定缺陷：上游PROBE分支连GET_CUR/GET_LEN/GET_INFO等只读请求也会把活动state置为PROBING，足以造成相同STOP现象。依据 [USB-IF UVC1.1规范](https://www.usb.org/document-library/video-class-v11-document-set) 4.3.1.1及表4-48/4-49，Probe用于协商，成功Commit才设置active device state。本地修正后，PROBE GET/SET均不改活动流状态或在途缓冲；Probe候选与最后成功Commit快照分开，GET_CUR(COMMIT)不会回读未提交候选。无效Commit返回实际错误并保留成功快照。

新增日志只记录控制和生命周期事件，不记录视频包：UVC_CONTROL含请求/阶段/原状态/新状态/错误/在途长度；UVC_BUS_EVENT记录BUS_RESET、CONFIG_RESET、Bulk取消和队列失败；UVC_INPUT_STOP记录mounted、suspended、streaming、committed、gate/token/epoch。它们用于下一轮区分只读探测、重新协商、USB总线复位与真实停流，不把CPU未重启当成USB未复位。

## 可重跑的主机检查

先准备可运行Windows程序的C编译器（TinyCC/GCC），再在本目录运行：

```powershell
python tests/run_host_tests.py --cc C:/path/to/tcc.exe
python tests/test_tinyusb_transport.py --cc C:/path/to/tcc.exe --source ../../managed_components/espressif__tinyusb/src/class/video/video_device.c
python tests/test_suspend_resume.py --cc C:/path/to/tcc.exe
python tests/test_tinyusb_altsettings.py --cc C:/path/to/tcc.exe --source ../../managed_components/espressif__tinyusb/src/class/video/video_device.c
python tests/test_task_creation.py --cc C:/path/to/tcc.exe
python tests/test_bulk_reopen.py --cc C:/path/to/tcc.exe --source ../../managed_components/espressif__tinyusb/src/class/video/video_device.c
python tests/test_bulk_dwc2_cancel.py --cc C:/path/to/tcc.exe
python tests/test_bulk_gate.py --cc C:/path/to/tcc.exe
python tests/test_probe_state.py --cc C:/path/to/tcc.exe --source ../../managed_components/espressif__tinyusb/src/class/video/video_device.c
python tests/test_bulk_payload.py --cc C:/path/to/tcc.exe
```

第一项运行产品的纯C调度策略，模拟108000个节拍、提交拒绝、异步失败、停止和重开。第二项从真实TinyUSB源提取被修改函数，使用可控端点故障注入，先证明原版缺少清理，再验证生成版恢复；并验证依赖变更被拒绝。第三项执行产品回调和输入同步函数，验证挂起恢复、alt0后无新COMMIT的alt1恢复、已停止流不重启以及恢复失败保持暂停。第四项编译/执行完整TinyUSB `_open_vs_itf`，先重现原版丢失COMMIT的失败，再验证修复。第五项注入两处任务创建失败，核对错误结果和有界收尾。接下来三项补充Bulk真实COMMIT/SET_INTERFACE分支的101/100轮重开、DWC2/core三阶段超时/同核/PID故障注入，以及barrier token和epoch交错的提交准入；MMIO边界由主机夹具模拟，不等于真实控制器验收。最后一项编译实际生成的PROBE/COMMIT分支，覆盖7类GET在SETUP/DATA/ACK阶段、已提交/已开流两种状态，以及Probe SET和失败/成功Commit的快照边界。

这些主机测试不包含真实DMA/USB控制器，也不替代实板耐久、Windows 7或虚拟机验证。编译后的默认Bulk描述符应由工程工具从最终ELF核对：UVC1.1、接口协议0、1920×1080、333333个100ns、VS alt0的Bulk IN端点0x81/MPS512；ISO对照才使用alt1/1023。实板结果与离线测试分别留证，未执行项目保留待验收状态。

`test_bulk_payload.py`编译当前配置与实际生成的TinyUSB协商/打包/完成函数。HS Bulk执行420帧的字节重组，长度覆盖1至225280字节、16KiB及64KiB边界，另查EOF/FID、尾USB整包ZLP、短/超长SUCCESS、ZLP提交/claim/异步失败及取消后的旧完成事件。夹具显式使用P4 GCC实际32位的`uint_fast16_t`，避免某些Windows宿主16位类型产生虚假生产溢出。FS Bulk与两种ISO配置只核对协商值。可额外传入`--kernel-source <验收证据中的ubuntu_5.4.0-216.236_uvc_video.c>`，经SHA256核验后临时编译该发行版实际URB分配函数；Linux源码不进入固件或接收器，内核及USB边界仍为替身。

另有手工验收工具`tests/verify_bulk_jpeg_roundtrip.py`，需传`--cc`、`--kernel-source`、`--jpeg-fixture`和`--output`，以及可导入Pillow的Python。夹具是64..200KiB的SYNTHETIC 1920×1080 JPEG；工具用合法COM段填充到USB尾包边界及220KiB上限，编译实际TinyUSB发送函数与Ubuntu的`uvc_video_decode_start/data/end/bulk`四函数，在1024/8192/16384字节URB下逐字节核对完整JPEG，再做Pillow完整解码。`--omit-zlp`是应失败的故障注入。该工具不进常规`test_*.py`自动批次，因为需要外部的锁定内核源码及Pillow。

中途丢失首USB包的故障场景单独计入不完整帧；测试在显式短payload分界后才要求重新同步。Ubuntu5.4可能在`skip_payload=1/header_size=0`时忽略ZLP，不能据此宣称任意中途开流立即恢复，当前固件也未自动增加该测试同步包。协议往返不模拟真实IRQ、DMA、内核异步队列调度或VMware延迟，不能替代物理USB和30FPS长测。
