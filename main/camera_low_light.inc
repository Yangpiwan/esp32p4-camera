/* CT 自动曝光优先级，仅用于本次通电。持 ISP 锁切换算法上限。实际帧长由
 * SC2336 快门写入决定，明亮时仍走原始 30 fps。手动模式不接受降低帧率的请求。 */
extern void sc2336_allow_long_shutter(bool enable);

static int iq_slow_shutter_set(esp_video_isp_t *isp,bool allow)
{
    if (allow && tuning.value[IQ_AE]==1) return IQ_AUTO;
    if (allow==tuning.slow_allowed) return IQ_OK;
    if (!isp->ipa_pipeline || !isp->ipa_pipeline->config) return IQ_BUSY;
    if (!allow && isp->prev_exposure_val>1194 && iq_exposure(isp,300)!=IQ_OK) return IQ_BUSY;
    uint32_t previous=isp->sensor.max_exposure;
    isp->sensor.max_exposure=REG_TO_US(allow ? 2394u : 1194u,isp);
    sc2336_allow_long_shutter(allow);
    esp_ipa_metadata_t initial={0};
    if (esp_ipa_pipeline_set_config(isp->ipa_pipeline,isp->ipa_pipeline->config,&isp->sensor,&initial)!=ESP_OK) {
        isp->sensor.max_exposure=previous;
        sc2336_allow_long_shutter(tuning.slow_allowed);
        return IQ_BUSY;
    }
    tuning.slow_allowed=allow;
    config_isp_and_camera(isp,&initial);
    return IQ_OK;
}

/* 由 UVC 的低照度开关触发。手动时只调整 ISP 曲线，快门、增益和帧长保持锁定。
 * 切换任一部分失败时恢复旧曲线，无法核实回滚则阻止报告伽马正常。 */
static int iq_low_light_set(esp_video_isp_t *isp,bool allow)
{
    if (tuning.low_light==allow) return IQ_OK;
    tuning.low_light=allow;
    int rc=iq_gamma_write(isp,tuning.value[IQ_GAMMA]);
    if (rc==IQ_OK && (tuning.value[IQ_AE]!=1 || tuning.slow_allowed))
        rc=iq_slow_shutter_set(isp,allow);
    if (rc!=IQ_OK) {
        tuning.low_light=!allow;
        if (iq_gamma_write(isp,tuning.value[IQ_GAMMA])!=IQ_OK)
            tuning.uncertain|=1u<<IQ_GAMMA;
    }
    return rc;
}

/* 取低照度开关的实际状态。由自动曝光单独决定帧长上限。 */
int camera_low_light(bool write,int32_t *value)
{
    if (!value || (write && *value!=0 && *value!=1)) return IQ_RANGE;
    int rc=IQ_BUSY;
    _lock_acquire(&s_isp_lock);
    if (s_esp_video_isp && tuning.ready) {
        if (write) rc=iq_low_light_set(s_esp_video_isp,*value!=0);
        else { *value=tuning.low_light; rc=IQ_OK; }
    }
    _lock_release(&s_isp_lock);
    return rc;
}
