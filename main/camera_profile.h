/**
 * @file  camera_profile.h
 * @brief 管理图像参数存档。画面可以立即变化，写入断电后仍保留数据的 Flash 存储器需要等待。
 *
 * 【新人导读】例如把亮度从 0 调到 5，再调到 10，板子会等最后一次修改后至少 1.2 秒，
 * 再尝试保存最后的设置。这样拖动滑块时不用每动一下就写一次 Flash。
 * 刚看到亮度变化就断电，重启后可能还是原来的值。
 *
 * 修改参数前先调用 profile_begin_edit()。成功后，即使改参数失败也要调用 profile_end_edit()，
 * 让其他任务可以继续修改参数。升级前调用 profile_pause()，检查还有没有修改需要保存。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
/* 每个状态占一位，可以同时出现。检查某项用 flags & PROFILE_DIRTY 这样的写法。
 * PRESENT 已开始初始化。DIRTY 有改动等待保存。ERROR 初始化、恢复或保存中发生了错误。
 * LOADED 开机时成功应用了主存档。STORED 曾有可用的主存档。
 * 例如 STORED 和 DIRTY 同时出现，说明之前有存档，但最新改动还没有确认存好。 */
enum { PROFILE_PRESENT=4, PROFILE_DIRTY=8, PROFILE_ERROR=16, PROFILE_LOADED=32, PROFILE_STORED=64 };

/**
 * @brief 上电时打开 Flash 上的键值存储区（NVS），恢复参数并创建后台保存任务。异常看 profile_flags()。
 */
void profile_start(void);

/**
 * @brief 读取上面几项状态。
 * @return 当前所有状态位组合成的数值，不能只用等号判断单个状态。
 */
uint32_t profile_flags(void);

/**
 * @brief 修改一组图像参数前先申请独占访问。只有成功时才需要配对调用 profile_end_edit()。
 * @return true=可以改参数；false=锁未创建、等待超时或正在维护，放弃本次修改
 */
bool profile_begin_edit(void);

/**
 * @brief 结束编辑。成功且保存任务可用时才标记待保存。无论是否修改成功，都在这里释放编辑锁。
 * @param success 本次参数修改是否真正生效
 */
void profile_end_edit(bool success);

/**
 * @brief 进入"维护暂停"（固件升级前调用）：拒绝新的编辑和保存。
 * @return true 表示本次成功暂停。若已暂停、有改动待保存或拿不到锁，返回 false，暂缓升级。
 */
bool profile_pause(void);

/**
 * @brief 退出维护暂停，恢复编辑和保存。
 */
void profile_resume(void);
