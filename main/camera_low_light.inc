/**
 * @file  camera_low_light.inc
 * @brief 画面太暗时调整亮度曲线，并在自动曝光下允许相机延长快门时间。
 *
 * 【新人导读】
 * 在电脑上打开“低照度补偿”后，相机会先调整伽马曲线，把暗部显示得更亮。
 * 手动曝光下只做这一步，保留用户选定的快门和增益。
 * 自动曝光下还可增加传感器接收光线的时间。快门越长，能收集的光越多，
 * 但如果一帧的时间不够用，就要降低拍摄帧率。光线足够时仍可按每秒 30 帧采集。
 *
 * 本文件由 camera_isp_controls.inc 引入，共用 tuning 参数和图像处理器的锁。
 * camera_uvc.c 接收开关操作，camera_vts.inc 负责真正改变传感器的帧长。
 */
extern void sc2336_allow_long_shutter(bool enable); /* 告诉 SC2336 驱动是否允许慢快门。只改许可，不立即降低帧率。 */

/**
 * @brief 为自动曝光设置可用的最长快门，让算法和传感器驱动采用同一个上限。
 * @param isp 图像处理器的设备信息。调用方已经拿到锁，其他任务暂时不能同时改参数。
 * @param allow true 放宽到 2394 行，false 收回到 1194 行。这里用扫描一行的时间作单位。
 * @return 许可没变或成功更新返回 IQ_OK。手动模式申请放宽时返回 IQ_AUTO，更新失败返回 IQ_BUSY。
 */
static int iq_slow_shutter_set(esp_video_isp_t *isp,bool allow)
{
    if (allow && tuning.value[IQ_AE]==1) return IQ_AUTO;
    if (allow==tuning.slow_allowed) return IQ_OK;
    if (!isp->ipa_pipeline || !isp->ipa_pipeline->config) return IQ_BUSY;
    /* 收回权限前，如果当前曝光太长，先把它调到 300 个 100 微秒，即 30 毫秒。
     * 这一步失败就停下，避免快门时间比缩短后的一帧还长。 */
    if (!allow && isp->prev_exposure_val>1194 && iq_exposure(isp,300)!=IQ_OK) return IQ_BUSY;
    uint32_t previous=isp->sensor.max_exposure; /* 保留原来的曝光上限（微秒），供重新配置失败时恢复。 */
    /* 常规帧长 1200 行，慢帧长 2400 行。传感器每帧预留 6 行，再把余下行数换成算法使用的微秒数。 */
    isp->sensor.max_exposure=REG_TO_US(allow ? 2394u : 1194u,isp);
    sc2336_allow_long_shutter(allow);
    esp_ipa_metadata_t initial={0};
    /* 让自动算法按新上限重新计算。失败则恢复原上限和驱动许可，先前已经缩短的快门不会在这里改回。 */
    if (esp_ipa_pipeline_set_config(isp->ipa_pipeline,isp->ipa_pipeline->config,&isp->sensor,&initial)!=ESP_OK) {
        isp->sensor.max_exposure=previous;
        sc2336_allow_long_shutter(tuning.slow_allowed);
        return IQ_BUSY;
    }
    tuning.slow_allowed=allow;
    /* 把新算法给出的首组参数交给与正常采集相同的处理流程。 */
    config_isp_and_camera(isp,&initial);
    return IQ_OK;
}

/**
 * @brief 打开或关闭低照度补偿。先改亮度曲线，再按曝光模式决定是否修改快门许可。
 * @param isp 已锁定的图像处理器设备。
 * @param allow true 打开，false 关闭。
 * @return 成功返回 IQ_OK。任何一步失败都会尝试恢复旧曲线，并把原错误返回给调用方。
 */
static int iq_low_light_set(esp_video_isp_t *isp,bool allow)
{
    if (tuning.low_light==allow) return IQ_OK;
    tuning.low_light=allow;
    int rc=iq_gamma_write(isp,tuning.value[IQ_GAMMA]); /* 保留用户的伽马滑块值，用新开关状态重新计算亮度曲线。 */
    /* 自动模式下同步更新权限。若手动模式下还留有原许可，关掉补偿时也要一并收回。 */
    if (rc==IQ_OK && (tuning.value[IQ_AE]!=1 || tuning.slow_allowed))
        rc=iq_slow_shutter_set(isp,allow);
    if (rc!=IQ_OK) {
        tuning.low_light=!allow;
        if (iq_gamma_write(isp,tuning.value[IQ_GAMMA])!=IQ_OK)
            tuning.uncertain|=1u<<IQ_GAMMA; /* 恢复也失败，标记伽马状态待确认，避免读出一个看起来正常的旧值。 */
    }
    return rc;
}

/**
 * @brief 供 USB 控制和板内接口读写低照度补偿。只读开关时不会重配硬件。
 * @param write true 写入，false 读取。
 * @param value 指向开关值。0 关闭，1 打开。
 * @return 值不合法返回 IQ_RANGE，设备未就绪返回 IQ_BUSY。读取成功返回 IQ_OK，写入返回设置结果。
 */
int camera_low_light(bool write,int32_t *value)
{
    if (!value || (write && *value!=0 && *value!=1)) return IQ_RANGE;
    int rc=IQ_BUSY;
    /* 修改亮度曲线和快门权限期间只允许一个任务操作，避免两次设置交叉执行。 */
    _lock_acquire(&s_isp_lock);
    if (s_esp_video_isp && tuning.ready) {
        if (write) rc=iq_low_light_set(s_esp_video_isp,*value!=0);
        else { *value=tuning.low_light; rc=IQ_OK; }
    }
    _lock_release(&s_isp_lock);
    return rc;
}
