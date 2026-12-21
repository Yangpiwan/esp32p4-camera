# UVC、Windows 7 与虚拟机兼容依据

核对日期：2026-11-30。下列内容是接口选择依据，不能替代对应机器测试。

Microsoft的[USB Video Class driver overview](https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/usb-video-class-driver-overview)列明：Windows 7系统驱动支持UVC1.0/1.1、MJPEG、Bulk和Isochronous，支持DirectShow；不支持UVC1.5。因此fix1当前默认选择标准UVC1.1 + MJPEG + Bulk，使用系统 `usbvideo.sys`，无需私有摄像头驱动。Bulk与ISO都是该系统驱动支持的UVC传输方式，选择Bulk不改变标准摄像头接口。

Microsoft的[UVC1.0与1.1差异](https://learn.microsoft.com/en-us/windows-hardware/drivers/stream/differences-between-uvc-1-0-and-uvc-1-1)要求1.1设备的bcdUVC=0x0110，Probe/Commit控制长度为34字节。上游UVC组件原为0x0150、TinyUSB内部控制结构48字节；本地同时修正描述符、标准接口协议字段0、视频驱动协议校验和线上控制长度，没有只更改版本标志。

当前默认Bulk描述符为USB2.0 High-Speed，VS alt0直接提供一个Bulk IN端点0x81，wMaxPacketSize=512；没有ISO模式的alt1开流要求，Bulk端点的bInterval不能解释为ISO固定微帧周期。最终ELF应同时核验该布局、bcdUVC=0x0110、标准接口协议0、MJPEG 1920×1080及333333个100ns的帧周期。

历史ISO对照为wMaxPacketSize=1023、bInterval=1、VS alt1提供ISO端点，已经不是fix1默认配置。两种模式都不使用H.264或高带宽多事务ISO端点。是否能稳定达到1080p30仍取决于JPEG大小、传感器时序、总线与主机；220KiB预算每秒约6.76MB的JPEG数据，需由实板端到端测量核对。

2026-11-30的同板对照中，ISO预检450包有39个截断JPEG，均为1021字节有效载荷的整数倍，严格解码失败；默认Bulk的15秒预检451包全部严格解码为451帧、实测30.0fps且无连续重复图，板端预检transfer_failed为0。档案证据在 `evidence/camera_fix_soak_20261130/preflight_15s` 和 `bulk_preflight_15s`。该对照用于选择当前默认传输模式，较长持续运行及配套固件的最终验收见整机报告。

Oracle的[VirtualBox USB配置](https://docs.oracle.com/en/virtualization/virtualbox/7.0/user/BasicConcepts.html)和[故障排查](https://docs.oracle.com/en/virtualization/virtualbox/7.0/user/Troubleshooting.html)说明客体需支持所选虚拟USB控制器；Windows 7未装额外控制器驱动时不能直接使用xHCI。该客体优先选择USB2.0/EHCI，将板上USB2.0数据口对应的整个物理UVC设备直通给客体，宿主释放相机占用。USB1.1/OHCI不足以承担本模式。

VirtualBox的[webcam passthrough](https://docs.oracle.com/en/virtualization/virtualbox/7.0/user/AdvancedTopics.html)是另一条宿主摄像头转接路径，会在宿主读取后由虚拟相机提供给客体。固件/描述符验收优先用物理USB直通，以免把宿主重新编码或模拟摄像头行为当成本板USB行为。其他虚拟机厂商和版本分别测试，不能用一项模拟测试承诺所有虚拟机通用。

Microsoft的[.NET历史安装表](https://learn.microsoft.com/en-us/dotnet/framework/install/on-windows-and-server)显示Windows 7自带.NET3.5，.NET4并非默认已装。若使用随包.NET4预览器，需安装对应运行时；UVC设备本身与应用运行时是独立条件。原FFmpeg预览器还依赖具体FFmpeg构建，不应仅凭C#编译成功宣称其支持Win7。

## Bulk生命周期说明

Bulk视频端点位于alt0，应用关闭不一定出现ISO的alt1→alt0过程；验收须覆盖同一固件运行期间连续关开、不同接收应用交接及挂起恢复。当前取消候选采用固定P4/CPU0同核约束，在旧IN停止并flush成功后才归还transport，事件屏障按token排空旧完成。该软件故障注入结果与真实主机重开测试分别留证，不能只用一次30fps持续采集判定生命周期通过。

## Probe与Commit的活动状态边界

[USB-IF UVC1.1文档集](https://www.usb.org/document-library/video-class-v11-document-set)中，4.3.1.1将Probe定义为参数检索/协商，表4-48定义Probe SET_CUR设置协商状态，表4-49定义Commit SET_CUR设置活动设备状态。因此PROBE GET不应停流；流中Probe SET也不能在新Commit成功前应用候选硬件参数。当前实现保留独立成功Commit快照，并以实际生成控制分支回归这些边界。

约12分55秒的一次实际长测仍记失败；当时缺少控制请求日志，不能断言是此Probe缺陷触发。后续新增控制请求、USB总线复位与停止原因日志，用于分辨具体来源；修正静态缺陷不等于该次硬件失败已经验收通过。

## 待执行矩阵

- 原生Windows 7 SP1 x86/x64：设备枚举、系统驱动、MJPEG 1920x1080/30能力、持续30分钟预览、20轮停开、拔插、挂起恢复、照片与保存。
- Windows 10/11宿主 + Windows 7客体：记录VM厂商/版本、虚拟控制器、USB直通方式，执行同样测试并保存客体日志。
- 用户实际使用的其他客体/虚拟机：分别留报告；不能继承上一行结论。
- 每项同时记录板端CAMERA_STATS/UVC_STATS及PC实际接收/解码率；板端完成不等于PC归档。

本轮状态：已完成接口适配、离线故障注入及同板ISO/Bulk真实1080p30预检；最终持续运行结果以整机报告为准。Windows 7和指定虚拟机本轮尚未实测，上述官方支持表与现代Windows预检不等于这些环境已经验收。
