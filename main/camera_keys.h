/**
 * @file  camera_keys.h
 * @brief 声明按键任务、按键状态和单帧诊断接口。
 *
 * 【新人导读】上电入口调用 camera_keys_start()，实际按键动作在 camera_keys.c 中处理。
 * 跟踪 SW2 可先查实体短按计数，再查 UVC 通知和传输结果。分片与确认专供 SHOT 诊断，实现见 camera_shot.c。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/**
 * @brief 启动实体按键扫描任务。由 app_main() 在采集任务启动后、USB 服务启动前调用一次。
 * @return true 表示已创建任务。引脚配置或任务创建失败时返回 false，视频仍能工作。
 */
bool camera_keys_start(void);

/**
 * @brief 让采集任务判断是否有台架诊断在等一张新图。
 * @return true 表示有 SHOT 请求，即使电脑未开预览也需要编码。
 */
bool camera_keys_waiting(void);

/**
 * @brief 填写 KEY2 中的诊断统计，查看统计不会取走照片。
 * @param[out] out 依次写入已分配槽数、待确认张数、已完成张数和保留的零值。
 * @return 无返回值。正常使用 SW2 或 F3 时，这四项都不会增加。
 */
void camera_keys_queue(uint32_t out[4]); /* 诊断容量、待确认、完成数、保留零。 */

/**
 * @brief 让采集任务把符合时间条件的一帧交给 SHOT 诊断。
 * @param jpeg 编码器持有的完整 JPEG，调用结束后可以复用。
 * @param bytes 本帧的有效字节数，上限为 CAMERA_USB_JPEG_BUDGET。
 * @param sequence 原始图像从驱动出队时分配的序号。
 * @param dequeued_us 原帧出队时刻，单位为上电后的微秒。
 * @return 无返回值。请求前出队的帧会被跳过，继续等新帧或超时。
 */
void camera_keys_offer(const uint8_t *jpeg, size_t bytes, uint32_t sequence, int64_t dequeued_us);

/**
 * @brief 读取同一轮按压内两键都达到消抖条件的冲突次数。两键稳定松开才结束一轮，读取不清零。
 * @return 本次上电以来累计的冲突数，超过 255 后从 0 继续。
 */
uint8_t camera_keys_conflicts(void);

/**
 * @brief 整理 KEY1 状态页，供 J15 控制端点查询。
 * @param[out] data 调用者提供 16 个 32 位整数。下标 3 记录实体短按次数，14 记录长按次数。
 * @return 无返回值。只有诊断帧就绪后，下标 5 至 8 才给出帧号、长度、票号和校验值。
 */
void camera_keys_status(uint32_t data[16]);

/**
 * @brief 从已就绪的诊断图定位一段数据，由 USB 控制端点顺序读取。
 * @param ticket 本张诊断图的票号。
 * @param index 从 0 开始的分片编号，每片最多 4096 字节。
 * @param length 请求的字节数，末片只允许读取剩余长度。
 * @return 成功时借出诊断槽中的地址，确认前有效。票号、长度或状态不符时返回 NULL。
 */
const uint8_t *camera_keys_chunk(uint16_t ticket, uint16_t index, uint16_t length);

/**
 * @brief 核对电脑发回的诊断图确认，避免旧确认释放新图。
 * @param boot 本次启动号，设备重启后应重新查询。
 * @param ticket 已读取的诊断图票号。
 * @param crc 电脑按 JPEG 有效字节计算的 CRC32 校验值。
 * @return true 表示槽位可重新使用。核对失败返回 false，原有状态不变。
 */
bool camera_keys_ack(uint32_t boot, uint32_t ticket, uint32_t crc);

/**
 * @brief 区分模拟快门通知与独立取图诊断，不增加实体按键次数。
 * @param boot 本次启动号，用于拒绝重启前的命令。
 * @param marker UVCT 模拟一次快门通知，SHOT 才会申请诊断槽并等待新图。
 * @return UVCT 返回 true 仅表示已调用通知接口，停流或队满时仍会丢弃。SHOT 返回 true 表示诊断请求获准。
 */
bool camera_keys_test_shot(uint32_t boot, uint32_t marker);

/**
 * @brief 接收电脑的清晰增强或光学调焦测试请求。
 * @param boot 从 KEY1 读取的启动号。
 * @param marker CLAR 申请一次图像增强切换，FOCS 请求光学调焦测试。
 * @return true 只表示请求已接受。实际执行情况要另查状态页。
 */
bool camera_keys_test_focus(uint32_t boot, uint32_t marker);
