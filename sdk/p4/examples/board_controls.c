/**
 * @file  board_controls.c
 * @brief 在板上的业务任务里调颜色、设快门、检查参数保存状态。下面的示例不会在上电时自动运行。
 *
 * 【新人导读】先确认相机服务已经就绪，再根据用户操作调用相应示例。
 * 1) 调色温要先关闭自动白平衡，否则相机会继续自己调颜色。
 * 2) 固定曝光先切到手动，再依次写快门和增益。建议在电脑开始预览后设置，主机重新提交视频格式（COMMIT）会恢复自动曝光，仅恢复传输则保留原设置。
 * 3) 设置立即生效和写入掉电后仍能保留的存储器（Flash）分两步完成，稍后再查保存状态。
 */
#include "sc2336_p4.h"

/**
 * @brief 示例 1：手动白平衡——先把自动白平衡关掉，再指定色温。
 * 例如传入 5700，第二步才会将色温固定在 5700 K。第一步失败就跳过第二步。
 * @param kelvin 色温（2600~10000 K，步长 100）
 * @return SC2336_OK 成功；其他值表示失败。第二步失败时可能已切到手动，应重读当前设置。
 */
sc2336_result_t example_manual_white_balance(int32_t kelvin)
{
    sc2336_result_t rc = sc2336_p4_set(SC2336_AUTO_WB, 0);
    return rc == SC2336_OK ? sc2336_p4_set(SC2336_WB_K, kelvin) : rc;
}

/**
 * @brief 示例 2：手动曝光 10ms + 增益 4 档。
 * 曝光每单位 100 微秒，所以 100 表示 10 毫秒。增益 4 是从 0 开始编号的菜单下标，实际放大倍数要查驱动表。
 * @return SC2336_OK 表示三步全成功。遇错就停，前面已生效的设置不会自动撤销。
 */
sc2336_result_t example_exposure_10ms(void)
{
    sc2336_result_t rc = sc2336_p4_set(SC2336_AE_MODE, SC2336_MANUAL);
    if (rc == SC2336_OK) rc = sc2336_p4_set(SC2336_EXPOSURE, 100);
    if (rc == SC2336_OK) rc = sc2336_p4_set(SC2336_GAIN, 4);
    return rc;
}

/**
 * @brief 查看最近一组可保存设置是否已提交，不在 USB 任务里循环等待。
 * 停止修改约 1.2 秒后再查询。旧存档存在时也可能还有新改动，所以要同时检查三个标志。
 * 手动快门和增益在下次开机时交回自动控制，即使这里返回 true 也不会恢复成手动。
 * @return true 表示已有有效存档且没有待保存或错误标志。false 时应区分仍在等待保存和发生错误。
 */
bool example_profile_saved(void)
{
    uint32_t flags = sc2336_p4_profile_flags();
    return (flags & SC2336_PROFILE_STORED) && !(flags & (SC2336_PROFILE_DIRTY | SC2336_PROFILE_ERROR));
}
