/**
 * @file  camera_vts.inc
 * @brief 给 SC2336 传感器设置曝光时间。快门太长时先延长一帧，恢复时先缩短快门。
 *
 * 【新人导读】
 * 把传感器扫描一行所需的时间当作一个计时单位。拍完一帧占用的总行数叫帧长（VTS），
 * 其中也包括不输出图像的时间。改变帧长不会把 1080 行图像变成 2400 行图像。
 * 本工程常规帧长为 1200 行，约每秒 30 帧。慢快门可用 2400 行，约每秒 15 帧。
 * 每帧要留出 6 行余量，快门最多分别用 1194 行和 2394 行。
 *
 * camera_low_light.inc 只负责放开或收回许可。真正写快门时才判断是否需要改帧长。
 * tools/isp_camera.cmake 把本文件引入驱动副本，并将原写快门函数改名为 sc2336_write_shutter。
 */
#include <stdatomic.h>
static atomic_bool long_shutter;   /* 跨模块共享的许可开关。打开后仍要看实际曝光是否超过 1194 行。 */
static bool timing_unknown;       /* 上次操作后无法确认传感器时序，下次设置快门时需要重新确认帧长。 */

/**
 * @brief 让传感器驱动知道自动曝光可否使用慢快门。用原子写入避免与读取任务冲突。
 * @param enable true 允许延长帧长，false 限制后续快门请求回到常规范围。
 */
void sc2336_allow_long_shutter(bool enable)
{
    atomic_store(&long_shutter,enable);
}

/**
 * @brief 从所选拍摄格式和慢快门许可算出允许的最大曝光行数。
 * @param dev 摄像头设备，保存初始化时选择的拍摄格式。
 * @return 仅对原始帧长为 1200 行的格式放宽限制。其他格式沿用各自的帧长，再减 6 行。
 */
static uint32_t sc2336_row_limit(const esp_cam_sensor_device_t *dev)
{
    uint32_t vts=dev->cur_format->isp_info->isp_v1_info.vts;
    return (atomic_load(&long_shutter) && vts==1200 ? 2400 : vts)-SC2336_EXP_MAX_OFFSET;
}

/**
 * @brief 传感器用两个寄存器共同记录帧长。写完后读回，两个字节都对才更新驱动记录。
 * 1200 是 0x04B0，2400 是 0x0960。加长先改高字节，缩短先改低字节。
 * 从一个已知档位切到另一个时，中间都是 0x09B0（2480 行），避免帧长短暂变得过小。
 * @param dev 传感器设备，通过它的 SCCB 控制总线读写寄存器。
 * @param lines 要设置的帧长，调用方传 1200 或 2400 行。
 * @return ESP_OK 表示写入且读回相符。通信出错或数值不符时返回 ESP_FAIL。
 */
static esp_err_t sc2336_frame_length(esp_cam_sensor_device_t *dev,uint32_t lines)
{
    uint8_t high=lines>>8, low=(uint8_t)lines, h=0, l=0; /* high、low 是要写的两个字节，h、l 用于存放读回值。 */
    esp_sccb_io_handle_t bus=dev->sccb_handle;
    if (lines==2400) {
        /* 加长：先写高字节（帧长先变大，快门安全） */
        if (sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_H,high)!=ESP_OK ||
            sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_L,low)!=ESP_OK) return ESP_FAIL;
    } else {
        /* 先写低字节，再写高字节。此时调用方已经把快门缩到常规范围。 */
        if (sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_L,low)!=ESP_OK ||
            sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_H,high)!=ESP_OK) return ESP_FAIL;
    }
    /* 任何一次读取失败或数值不同都不能确认帧长。保留待确认标志，由调用方尝试恢复。 */
    if (sc2336_read(bus,SC2336_REG_TOTAL_HEIGHT_H,&h)!=ESP_OK ||
        sc2336_read(bus,SC2336_REG_TOTAL_HEIGHT_L,&l)!=ESP_OK || h!=high || l!=low) return ESP_FAIL;
    struct sc2336_cam *cam=dev->priv;
    cam->sc2336_para.exposure_max=lines-SC2336_EXP_MAX_OFFSET; /* 同步驱动内的快门上限 */
    timing_unknown=false;
    return ESP_OK;
}

/**
 * @brief 接到设置快门的请求后，按先后顺序调整曝光行数和帧长。
 * 1. 先核对上限。超过常规上限且允许慢快门时，先把帧长扩到 2400 行。
 * 2. 调用原驱动写快门。若只写了一部分，先尝试恢复旧快门，再恢复旧帧长。
 * 3. 需要回到常规帧长时，等短快门写成功后再把帧长改回 1200 行。
 * @param dev SC2336 设备，保存上次写入的快门和帧长对应的上限。
 * @param rows 目标曝光行数，和上面的帧长行数含义不同。
 * @return ESP_OK 表示设置成功。超出允许上限返回 ESP_ERR_INVALID_ARG。
 *         帧长设置失败返回 ESP_FAIL，快门写入失败返回驱动的错误，恢复成功也不改变原错误。
 */
static esp_err_t sc2336_set_exp_val(esp_cam_sensor_device_t *dev,uint32_t rows)
{
    struct sc2336_cam *cam=dev->priv;
    if (dev->cur_format->isp_info->isp_v1_info.vts!=1200)
        return sc2336_write_shutter(dev,rows); /* 其他拍摄格式沿用原驱动，不在这里切换帧长。 */
    if (rows>sc2336_row_limit(dev)) return ESP_ERR_INVALID_ARG;
    const bool was_long=cam->sc2336_para.exposure_max>1194; /* 按驱动上次确认的上限判断是否已使用长帧。 */
    uint32_t previous=cam->sc2336_para.exposure_val; /* 上次记录的曝光行数，写入途中失败时用来恢复。 */
    if (rows>1194 && (!was_long || timing_unknown)) {
        /* 需要慢快门：先把帧长扩到 2400 行（写前不确定就强制重写） */
        timing_unknown=true;
        if (sc2336_frame_length(dev,2400)!=ESP_OK) {
            /* 尚未写新快门，先尝试恢复原帧长。恢复也失败时，timing_unknown 会保持为 true。 */
            sc2336_frame_length(dev,was_long ? 2400 : 1200);
            return ESP_FAIL;
        }
    }
    esp_err_t rc=sc2336_write_shutter(dev,rows);
    if (rc!=ESP_OK) {
        /* 快门值分三次写入。若旧快门也未能恢复，就先不动帧长，避免贸然缩短。 */
        timing_unknown=true;
        if (sc2336_write_shutter(dev,previous)==ESP_OK)
            sc2336_frame_length(dev,was_long ? 2400 : 1200);
        return rc;
    }
    if (rows<=1194 && (was_long || timing_unknown)) {
        /* 回到常规快门：缩帧长回 1200 行恢复 30fps */
        timing_unknown=true;
        if (sc2336_frame_length(dev,1200)!=ESP_OK) {
            /* 若原来是长帧，只有先确认恢复到 2400 行，才能把原来的长快门写回。 */
            if (was_long && sc2336_frame_length(dev,2400)==ESP_OK &&
                sc2336_write_shutter(dev,previous)!=ESP_OK) timing_unknown=true;
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}
