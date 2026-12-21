/* 只编入构建目录的 SC2336 驱动副本。选用官方双 lane RAW10 30/15 fps 两张表的
 * 唯一时序差异 VTS，原始快门、增益寄存器仍由该版驱动写入。 */
#include <stdatomic.h>
static atomic_bool long_shutter;
static bool timing_unknown;

/* ISP 在自己的锁内改变 AE 范围。没有低照度请求时，曝光上限仍为 1194 行。 */
void sc2336_allow_long_shutter(bool enable)
{
    atomic_store(&long_shutter,enable);
}

static uint32_t sc2336_row_limit(const esp_cam_sensor_device_t *dev)
{
    uint32_t vts=dev->cur_format->isp_info->isp_v1_info.vts;
    return (atomic_load(&long_shutter) && vts==1200 ? 2400 : vts)-SC2336_EXP_MAX_OFFSET;
}

/* 加长先写高字节，缩短先写低字节。中间值 2480 行，绝不短于当前快门。 */
static esp_err_t sc2336_frame_length(esp_cam_sensor_device_t *dev,uint32_t lines)
{
    uint8_t high=lines>>8, low=(uint8_t)lines, h=0, l=0;
    esp_sccb_io_handle_t bus=dev->sccb_handle;
    if (lines==2400) {
        if (sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_H,high)!=ESP_OK ||
            sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_L,low)!=ESP_OK) return ESP_FAIL;
    } else {
        if (sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_L,low)!=ESP_OK ||
            sc2336_write(bus,SC2336_REG_TOTAL_HEIGHT_H,high)!=ESP_OK) return ESP_FAIL;
    }
    if (sc2336_read(bus,SC2336_REG_TOTAL_HEIGHT_H,&h)!=ESP_OK ||
        sc2336_read(bus,SC2336_REG_TOTAL_HEIGHT_L,&l)!=ESP_OK || h!=high || l!=low) return ESP_FAIL;
    struct sc2336_cam *cam=dev->priv;
    cam->sc2336_para.exposure_max=lines-SC2336_EXP_MAX_OFFSET;
    timing_unknown=false;
    return ESP_OK;
}

/* 先扩展帧周期才可增加快门，先缩短快门才可恢复 30 fps。失败时回写，未确认则下次重试。 */
static esp_err_t sc2336_set_exp_val(esp_cam_sensor_device_t *dev,uint32_t rows)
{
    struct sc2336_cam *cam=dev->priv;
    if (dev->cur_format->isp_info->isp_v1_info.vts!=1200)
        return sc2336_write_shutter(dev,rows);
    if (rows>sc2336_row_limit(dev)) return ESP_ERR_INVALID_ARG;
    const bool was_long=cam->sc2336_para.exposure_max>1194;
    uint32_t previous=cam->sc2336_para.exposure_val;
    if (rows>1194 && (!was_long || timing_unknown)) {
        timing_unknown=true;
        if (sc2336_frame_length(dev,2400)!=ESP_OK) {
            sc2336_frame_length(dev,was_long ? 2400 : 1200);
            return ESP_FAIL;
        }
    }
    esp_err_t rc=sc2336_write_shutter(dev,rows);
    if (rc!=ESP_OK) {
        /* 官方快门写入分三次，失败时可能只写入一部分。先恢复快门再缩短帧周期。 */
        timing_unknown=true;
        if (sc2336_write_shutter(dev,previous)==ESP_OK)
            sc2336_frame_length(dev,was_long ? 2400 : 1200);
        return rc;
    }
    if (rows<=1194 && (was_long || timing_unknown)) {
        timing_unknown=true;
        if (sc2336_frame_length(dev,1200)!=ESP_OK) {
            if (was_long && sc2336_frame_length(dev,2400)==ESP_OK &&
                sc2336_write_shutter(dev,previous)!=ESP_OK) timing_unknown=true;
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}
