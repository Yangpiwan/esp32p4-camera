/**
 * @file  camera_isp_exposure.inc
 * @brief 处理传感器曝光时间和增益。
 * 手动曝光由电脑档位换算为行数。增益按传感器菜单序号选择，写入后要读回确认。
 */
/**
 * @brief 把指定曝光时间换成扫描行数，向 SC2336 驱动写入并读回核对。
 * @param isp 已锁定的设备信息，包含传感器每行所需的时间。
 * @param tick 手动曝光值，单位 100 微秒。常规范围为 3～331。
 * @return 行数超出范围返回 IQ_RANGE。没有行时间或驱动操作失败返回 IQ_BUSY。
 *         IQ_OK 表示驱动设置一致，不能证明电脑已收到采用新曝光的那一帧。
 */
static int iq_exposure(esp_video_isp_t *isp, int tick)
{
    if (!isp->sensor_tline_ns)
        return IQ_BUSY;
    /* 电脑的一格是 100 微秒，即 100000 纳秒。加半行时间后取整，得到最接近的行数。 */
    uint32_t rows = (tick * 100000u + isp->sensor_tline_ns / 2) / isp->sensor_tline_ns;
    if (rows < 8 || rows > 1194)
        return IQ_RANGE;
    struct v4l2_ext_control c = {.id = V4L2_CID_EXPOSURE, .value = rows};
    if (iq_ioctl(isp->cam_fd, true, V4L2_CID_CAMERA_CLASS, &c))
        return IQ_BUSY;
    c.value = 0;
    if (iq_ioctl(isp->cam_fd, false, V4L2_CID_CAMERA_CLASS, &c) || c.value != (int32_t)rows)
        return IQ_BUSY;
    /* 核对成功后同时更新微秒值和行数。自动算法使用微秒，下次写快门时要比较行数。 */
    isp->sensor.cur_exposure = REG_TO_US(rows, isp);
    isp->prev_exposure_val = rows;
    return IQ_OK;
}

/**
 * @brief 把当前曝光时间换成电脑使用的单位。加 50 微秒再除以 100，四舍五入到最接近的档。
 * @param isp 已锁定的设备信息，cur_exposure 的单位是微秒。
 * @return 每单位 100 微秒。通常限制在 3～331，允许慢快门时上限为 665。
 */
static int iq_ticks(esp_video_isp_t *isp)
{
    int ticks = (isp->sensor.cur_exposure + 50) / 100;
    return MAX(3, MIN(tuning.slow_allowed ? 665 : 331, ticks));
}

#ifndef CAMERA_ISP_TEST
#include "camera_ct.h"
#include "camera_low_light.inc"
#endif

/**
 * @brief 向传感器驱动读取当前增益档号。档号用于查表，不能直接当作放大倍数。
 * @param isp 经由 cam_fd 访问 SC2336 的设备信息。
 * @param index 成功后接收 0～192 的档号。
 * @return 读到有效档号返回 IQ_OK。通信失败或档号越界返回 IQ_BUSY。
 */
static int iq_gain_index(esp_video_isp_t *isp, int32_t *index)
{
    struct v4l2_ext_control c = {.id = V4L2_CID_GAIN};
    if (iq_ioctl(isp->cam_fd, false, V4L2_CID_USER_CLASS, &c) || (unsigned)c.value >= IQ_GAIN_MENU_SIZE)
        return IQ_BUSY;
    *index = c.value;
    return IQ_OK;
}

/**
 * @brief 设置传感器的信号放大程度。读回档号一致后，同步更新自动算法需要的实际倍数。
 * @param isp 已锁定的设备信息。
 * @param index 增益档号，0～192。例如档号 0 对应 1 倍。
 * @return 档号越界返回 IQ_RANGE，驱动读写或核对失败返回 IQ_BUSY，成功返回 IQ_OK。
 */
static int iq_gain(esp_video_isp_t *isp, int index)
{
    if ((unsigned)index >= IQ_GAIN_MENU_SIZE)
        return IQ_RANGE;
    struct v4l2_ext_control c = {.id = V4L2_CID_GAIN, .value = index};
    int32_t got;
    if (iq_ioctl(isp->cam_fd, true, V4L2_CID_USER_CLASS, &c) || iq_gain_index(isp, &got) || got != index)
        return IQ_BUSY;
    isp->prev_gain_index = index;
    isp->sensor.cur_gain =
        iq_gain_milli[index] / 1000.0f; /* 表里按实际倍数的 1000 倍存放，除以 1000 恢复成倍数。 */
    return IQ_OK;
}
