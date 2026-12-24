/**
 * @file  camera_isp_meter.inc
 * @brief 根据供电工频和逆光档位更新测光配置。
 * 在备用槽准备新配置。算法会持续引用生效的配置，旧槽只在切换后才可复用。
 */
/* 驱动稍后才定义这个函数。更换测光设置时也要调用它，才能沿用正常采集时的参数处理流程。 */
static void config_isp_and_camera(esp_video_isp_t *isp, esp_ipa_metadata_t *metadata);

/* 算法在函数返回后仍会读取这份配置。准备两份长期有效的存储空间，每次只改空闲的那份。 */
typedef struct {
    esp_ipa_config_t config;  /* 完整的算法配置。未修改的标定表继续引用固件原表。 */
    esp_ipa_agc_config_t agc; /* 单独复制自动增益控制（AGC）的测光参数，避免改动原表。 */
    uint8_t backlight;        /* 这份配置对应的逆光档，下次切换时用来判断是否需要重新计算亮度曲线。 */
} camera_meter_slot_t;
static camera_meter_slot_t meter_slots[2]; /* 当前使用一份，另一份准备下一组设置。 */

/* 更换测光配置后，按当前伽马档重写曲线。实现随驱动片段一起编译。 */
static int iq_gamma_write(esp_video_isp_t *isp, int level);

/**
 * @brief 同时更新防闪烁频率和逆光补偿。逆光时让自动曝光更重视画面中央，并提亮暗部。
 * @param frequency 灯光所用电源频率，单位 Hz。可选 50 或 60，0 关闭防闪烁，-1 保留原设置。
 * @param backlight 逆光补偿 0～4 档，-1 表示不改。
 * @return 设置没变化或算法已接受新配置时返回 ESP_OK。参数错误返回 ESP_ERR_INVALID_ARG，
 *         设备未就绪或亮度曲线更新失败返回 ESP_ERR_INVALID_STATE。算法重建失败则返回对应错误。
 */
esp_err_t camera_isp_meter_set(int frequency, int backlight)
{
    if ((frequency != -1 && frequency != 0 && frequency != 50 && frequency != 60) || backlight < -1 ||
        backlight > CAMERA_BACKLIGHT_MAX)
        return ESP_ERR_INVALID_ARG;

    esp_err_t rc = ESP_ERR_INVALID_STATE;
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp = s_esp_video_isp;
    if (!tuning.ready || !isp || !isp->ipa_pipeline)
        goto done;
    /* base 是未补偿的场景原表，live 是算法正在用的配置。从原表出发，避免每调一次就多加一遍补偿。 */
    const esp_ipa_config_t *base = esp_ipa_pipeline_get_config("SC2336");
    const esp_ipa_config_t *live = isp->ipa_pipeline->config;
    if (!base || !base->agc || !live || !live->agc)
        goto done;

    /* 第一次切换时仍在使用原表，active 为空，按逆光 0 档处理。 */
    camera_meter_slot_t *active = live == &meter_slots[0].config   ? &meter_slots[0]
                                  : live == &meter_slots[1].config ? &meter_slots[1]
                                                                   : NULL;
    const int old_hz = live->agc->anti_flicker_mode == ESP_IPA_AGC_ANTI_FLICKER_NONE ? 0 : live->agc->ac_freq;
    const int old_backlight = active ? active->backlight : 0;
    if (frequency == -1)
        frequency = old_hz;
    if (backlight == -1)
        backlight = old_backlight;
    if (frequency == old_hz && backlight == old_backlight) {
        rc = ESP_OK; /* 设置相同时无需让自动曝光重新计算。 */
        goto done;
    }

    camera_meter_slot_t *next = active == &meter_slots[0] ? &meter_slots[1] : &meter_slots[0];
    next->config = *base;
    next->agc = *base->agc;
    next->config.agc = &next->agc;
    next->backlight = backlight;
    next->agc.ac_freq = frequency
                            ? (uint8_t)frequency
                            : base->agc->ac_freq; /* 关闭防闪烁时仍保留有效频率，避免算法计算时除以零。 */
    next->agc.anti_flicker_mode = frequency ? ESP_IPA_AGC_ANTI_FLICKER_PART : ESP_IPA_AGC_ANTI_FLICKER_NONE;
    if (backlight) {
        /* 把画面看成 5×5 个测光区域。中央 3×3 区域增加权重，编号 12 的正中心增加量是周围八区的两倍。 */
        for (int i = 0; i < 25; i++) {
            int x = i % 5, y = i / 5;
            if (x >= 1 && x <= 3 && y >= 1 && y <= 3)
                next->agc.luma_weight_table[i] += backlight * (i == 12 ? 2 : 1);
        }
        next->agc.meter_mode = ESP_IPA_AGC_METER_AVERAGE;
        /* 每升一档，亮度目标和上下界一起提高 6，保持目标区间的宽度。 */
        next->agc.luma_low += 6 * backlight;
        next->agc.luma_target += 6 * backlight;
        next->agc.luma_high += 6 * backlight;
    }
    if (backlight != old_backlight) {
        tuning.backlight = backlight;
        if (iq_gamma_write(isp, tuning.value[IQ_GAMMA]) != IQ_OK)
            goto restore_gamma;
    }

    /* 这里已经持有设备锁，直接更新自动算法，避免再次申请同一把锁而卡住。 */
    esp_ipa_metadata_t initial = {0};
    rc = esp_ipa_pipeline_set_config(isp->ipa_pipeline, &next->config, &isp->sensor, &initial);
    if (rc != ESP_OK)
        goto restore_gamma;
    if (tuning.value[IQ_AE] == IQ_MODE_MANUAL) {
        /* 重建后应关掉自动增益。即使关闭失败也只记警告，camera_iq_filter() 仍会挡住自动快门和增益。 */
        int disabled = ESP_VIDEO_ISP_PIPELINE_AGC_DISABLE;
        if (esp_ipa_pipeline_ioctl(isp->ipa_pipeline, ESP_IPA_AGC_S_STATUS, &disabled) != ESP_OK)
            ESP_LOGW("SC2336_IQ", "AGC disable failed after meter switch, manual output remains locked");
    }
    config_isp_and_camera(isp, &initial);
    goto done;
restore_gamma:
    /* 若曾改过亮度曲线，尝试恢复原档。恢复失败则标记伽马状态不确定，原请求仍返回失败。 */
    if (backlight != old_backlight) {
        tuning.backlight = old_backlight;
        if (iq_gamma_write(isp, tuning.value[IQ_GAMMA]) != IQ_OK)
            tuning.uncertain |= 1u << IQ_GAMMA;
    }
done:
    /* 前面的成功和失败分支都从这里释放锁，其他任务才能继续使用相机。 */
    _lock_release(&s_isp_lock);
    return rc;
}
