/**
 * @file  j15_update.h
 * @brief 电脑通过 J15 数据线查询相机、传送新固件时，双方遵守的命令格式和处理顺序。
 *
 * 【新人导读】同一根线有两种用途。看画面走 USB 摄像头接口（UVC），
 * 更新程序走另一条维护通道。这里的“固件镜像”指要写进相机的程序文件。
 * 电脑先问状态，再分块传文件。相机先写备用区并校验，再按指令选下次启动的程序。
 *   1) STATUS 查状态 → BEGIN 报文件大小、摘要和文件头 → 多次 DATA 发送文件。
 *   2) VERIFY 检查写入内容 → BOOT 指定下次启动的分区，随后重启。
 *   3) 新程序开始试运行。120 秒内由电脑发 CONFIRM 确认，也可用 REVERT 请求退回。
 * 查报文格式看 j15_update.c，查收发、写入和超时回退看 j15_device.c。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
/* 批量通道每次收 4096 字节、回 96 字节。每块最多放 4000 字节数据，余下留给包头和填充。
 * J15_LIMIT 按 partitions_j15.csv 中一个升级分区的容量限定，单位都是字节。 */
enum { J15_RECORD=4096, J15_ACK=96, J15_BLOCK=4000, J15_LIMIT=0x1e0000 };
enum { J15_POWER=17 }; /* 电源查询。序号 0 读最近一次采样，其他序号查历史。 */
/* 这些编号也写在电脑端协议中，顺序不能随意调整。ABORT 只取消还没选作启动程序的这次上传。 */
enum { J15_STATUS=1, J15_BEGIN, J15_DATA, J15_VERIFY, J15_BOOT, J15_ABORT, J15_CONFIRM, J15_REVERT };
/* 电脑从应答里读到的进度。收到 VERIFIED 后，旧程序仍在运行，需另发 BOOT 才能安排重启。 */
enum { J15_IDLE, J15_RECEIVING, J15_VERIFIED, J15_RESTART, J15_TRIAL };
/* 错误码（应答带回）：OK=0，FORMAT 格式错，STATE 状态不对，IMAGE 镜像不符，SEQUENCE 顺序错，
 * WRITE 写入失败，INTEGRITY 完整性错，BOOT_ERROR 启动切换失败，PROOF 试运行凭证不足 */
enum { J15_OK, J15_FORMAT, J15_STATE, J15_IMAGE, J15_SEQUENCE, J15_WRITE, J15_INTEGRITY, J15_BOOT_ERROR, J15_PROOF };

/**
 * @brief 启动或取消上传时，清空这笔升级的进度，记住当前运行的固件信息。
 * @param description 当前程序描述区的地址。只保存指针，调用后仍要能读取版本和摘要。
 * @param pending 为 true 时等待电脑确认试运行，否则可以接收新升级。
 */
void j15_open(const uint8_t *description, bool pending);

/**
 * @brief 取消还在接收或刚通过校验的上传，清除进度并安排重启。
 * 不会擦除已经写入备用区的字节。已选好启动分区或已进入试运行时，这里不做改动。
 */
void j15_cancel(void);

/**
 * @brief 收齐一次请求后解析命令，把结果写入应答区，发送由调用方负责。
 * @param packet 本次请求的起始地址。
 * @param n 实际收到的字节数，必须等于 J15_RECORD，否则回报格式错误。
 * @param reply 调用方提供的 J15_ACK 字节缓冲区。第 12 字节偏移处是命令结果。
 */
void j15_packet(const uint8_t *packet, uint32_t n, uint8_t *reply);

/**
 * @brief 协议检查通过后，由 j15_device.c 执行具体的写入、校验或启动操作。
 * @param command 本步要执行的命令，例如 J15_DATA 写一块程序。
 * @param data DATA 传文件块，VERIFY 传 32 字节文件摘要，其他命令传 NULL。
 * @param size 单位为字节。DATA 传本块长度，BEGIN 和 VERIFY 传整个文件大小。
 * @return 0 表示当前步骤已执行，非 0 表示失败。BOOT 成功还需重启和试运行。
 */
int j15_io(int command, const uint8_t *data, uint32_t size);

/**
 * @brief 把发帧、锐度读取、参数保存、运行分区和芯片温度放进一个 32 位数。
 * @return 位的分配见 j15_device.c。电脑要按位查看各项，不能用整个数判断是否正常。
 */
uint32_t j15_health(void);

/**
 * @brief app_main 第一步调用。先识别运行分区，再创建处理电脑请求的后台任务。
 * @return true 仅表示任务已创建。USB 服务启动后还需调用 j15_usb_ready 才能收发。
 *         分区未知、试运行状态读取失败或任务创建失败会返回 false。
 */
bool j15_start(void);

/**
 * @brief 电脑查询实时参数或取快照前，检查当前能否处理这类请求。
 * @return USB 服务已启动，且既没有待确认的新固件、采集也未因升级暂停时返回 true。
 */
bool j15_live_allowed(void);

/**
 * @brief 为升级暂停采集时返回 true，视频端据此拒绝开始或继续提供画面。
 */
bool j15_busy(void);

/**
 * @brief 采集任务每取下一帧前调用。若升级要求暂停，先停采集，再等设备重启。
 * @param fd 已打开的摄像头设备编号，用于通知驱动停止送图。
 */
void j15_capture_checkpoint(int fd);

/**
 * @brief camera_uvc_start 成功后通知升级任务可以检查 USB 连接，电脑仍需识别设备。
 */
void j15_usb_ready(void);

/**
 * @brief 板端 USB 驱动发完一帧时通知升级任务。电脑是否收到并显示仍要在电脑端核实。
 */
void j15_frame_sent(void);

/**
 * @brief USB 断开时只记录事件，后续由升级任务丢弃残包并取消尚未选定启动区的上传。
 */
void j15_detached(void);
