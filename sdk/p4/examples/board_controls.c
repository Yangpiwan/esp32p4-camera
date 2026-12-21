/* 二次开发示例。由业务任务在收到明确指令时调用，不注册 USB 回调，不在上电时改图像参数。 */
#include "sc2336_p4.h"

/* 先关闭自动再指定值。第二步失败时白平衡可能已经是手动，界面应重新读取。 */
sc2336_result_t example_manual_white_balance(int32_t kelvin)
{
    sc2336_result_t rc = sc2336_p4_set(SC2336_AUTO_WB, 0);
    return rc == SC2336_OK ? sc2336_p4_set(SC2336_WB_K, kelvin) : rc;
}

/* 手动曝光和增益由同一个自动模式开关接管。这里的 100 表示 10.0 ms。 */
sc2336_result_t example_exposure_10ms(void)
{
    sc2336_result_t rc = sc2336_p4_set(SC2336_AE_MODE, SC2336_MANUAL);
    if (rc == SC2336_OK) rc = sc2336_p4_set(SC2336_EXPOSURE, 100);
    if (rc == SC2336_OK) rc = sc2336_p4_set(SC2336_GAIN, 4);
    return rc;
}

/* 稍后在任务中查询，不能阻塞 USB 设备任务等待。若还有写入，结果属于最新整组参数。 */
bool example_profile_saved(void)
{
    uint32_t flags = sc2336_p4_profile_flags();
    return (flags & SC2336_PROFILE_STORED) && !(flags & (SC2336_PROFILE_DIRTY | SC2336_PROFILE_ERROR));
}
