/**
 * @file  camera_isp_controls.inc
 * @brief 把用户的画质设置和自动算法的计算结果合起来，交给传感器或图像处理器。
 *
 * 【新人导读】这里传递的是调节参数，整帧像素由 camera_service.c 负责。
 * 在电脑上拖动亮度滑块，改变的是图像处理器（ISP）输出的明暗。
 * 调整曝光时间则是改 SC2336 传感器每次接收光线的时长。两种操作都能让画面变亮，执行位置不同。
 *
 * 按问题选入口。
 * 1. 看开机怎么设初值，从 camera_iq_start() 开始。
 * 2. 看电脑调参，从 camera_iq.c 的 iq_request() 跟到 camera_iq_access() 和 iq_apply()。
 * 3. 看自动调节，从 camera_isp_pipeline.inc 的 camera_iq_filter() 开始。图像处理算法（IPA）会给出新参数，
 *    这里先保留用户的手动设置，再让驱动更新允许自动调节的部分。
 * 4. 看电脑发来的 CLAR 命令，从 camera_isp_adjust.inc 的 camera_clarity_toggle() 跟到 iq_set_clarity()。这条路径会调整锐化和明暗，
 *    不移动镜头。电脑直接拖清晰度滑块也会进 iq_set_clarity()，但会退出临时增强。
 *    SW2 长按只计数。短按 SW2 和 F3 都沿用当前画质拍照。
 *
 * 构建时，tools/isp_camera.cmake 让 esp_video 的驱动副本包含本文件。
 * s_esp_video_isp 指向当前设备。s_isp_lock 保证同一时间只有一方修改设置。
 */
#include "camera_iq.h"
#include "camera_iq_tables.h"

/* 这些数值来自 UVC 模式编码、传感器配置和本工程的锐化曲线。
 * 默认档位可由场景选择。锐度中性点 52 是算法基准，不随用户设置变化。 */
enum {
    IQ_MODE_MANUAL = 1,            /* 手动曝光 */
    IQ_MODE_APERTURE_PRIORITY = 8, /* 光圈固定，由相机自动调节曝光 */
    IQ_SHARP_NEUTRAL = 52,
    IQ_SHARP_MAX = 255,
    IQ_SHARP_STEPS = IQ_SHARP_MAX - IQ_SHARP_NEUTRAL,
    IQ_SHARP_RAMP = 48,      /* 仅在前 48 步提高弱边缘门槛 */
    IQ_GAIN_MENU_SIZE = 193, /* 增益表下标为 0～192 */
    IQ_LINE_TIME_NS = 27777, /* 本机 1080p 每行读出的时间 */
    IQ_UVC_PROCESSING_UNIT = 3,
    IQ_UVC_SHARPNESS = 8,
    IQ_KEY_ENHANCED_BIT = 13,
    IQ_KEY_SHARPNESS_SHIFT = 16,
};

/* tuning 同时保存用户选的档位和算法提供的基础值。每次调节都从基础值重新算，避免效果反复叠加。 */
static struct {
    bool ready; /* 所有必要的初始设置都已成功应用。 */
    bool have_sharp, have_contrast, have_sat; /* 算法是否已给出锐化、对比度、饱和度基准。 */
    bool enhanced;          /* CLAR 临时增强已生效。单看清晰度是否为 255 无法判断，因为手调也能到 255。 */
    uint8_t original_sharp; /* 进入增强前的清晰度，0～255。退出增强和保存设置时都用它。 */
    uint32_t uncertain;     /* 每位对应一个参数。置位表示写失败后尚未确认硬件状态，调用方要检查返回码。 */
    int32_t value[IQ_COUNT];     /* 保存 11 个控件的设置。自动模式下查询曝光、增益或色温时会另取当前值。 */
    float auto_r, auto_b;        /* 自动白平衡最近算出的红、蓝增益，切到手动时用来估算接近的色温。 */
    float base_ccm[3][3];        /* 颜色校正矩阵（CCM）。每行决定一种输出颜色怎样混合输入的红、绿、蓝。 */
    uint8_t rgb[3];              /* 红、绿、蓝微调值。0～100 对应 0.75～1.25 倍。自动白平衡时只保留设置。 */
    bool have_ccm, slow_allowed; /* 是否已有基础颜色矩阵、是否允许自动曝光使用慢快门。 */
    bool low_light;              /* 本次取景提亮暗部，只有自动曝光另允许慢快门。 */
    uint8_t backlight;           /* 0 保留原始曲线，1～4 分级提亮中暗部。 */
    const esp_ipa_awb_config_t *awb; /* 白平衡标定表。每个已知色温都配有红、蓝通道的参考数据。 */
    esp_ipa_denoising_bf_t bf; /* 算法提供的双边滤波（BF）参数。它能减轻颗粒感，调得太强会让细节变软。 */
    esp_ipa_sharpen_t sharp;   /* 算法原始锐化参数（iq_edges 在它基础上按滑块调整） */
    esp_ipa_gamma_t gamma;     /* 原始伽马曲线，决定红、绿、蓝各通道的输入亮度如何映射到输出亮度。 */
    uint32_t contrast, sat;    /* 算法原始对比度/饱和度基准（iq_adjust 的中性点） */
    uint8_t last_saturation;   /* 最近一次的彩色档。当前饱和度改成 0 显示黑白时，仍保留这个值。 */
} tuning = {
    .last_saturation = IQ_DEFAULT_SATURATION,
    /* 三色微调先取 50，表示不额外偏向任何颜色。 */
    .rgb = {50, 50, 50},
    /* 顺序与 camera_iq.h 的 iq_control_t 相同。启动前先按自动白平衡、自动曝光初始化，
     * camera_iq_start() 再应用编译选定的场景默认值，之后才由配置模块恢复历史偏好。 */
    .value = {IQ_DEFAULT_BRIGHTNESS, IQ_DEFAULT_CONTRAST, IQ_DEFAULT_SATURATION, IQ_DEFAULT_SHARPNESS,
              IQ_DEFAULT_WB_K, 1, IQ_DEFAULT_EXPOSURE, IQ_MODE_APERTURE_PRIORITY, 0, 100, 0}};

/* 各片段与本文件一起编译，共享上面的 tuning 和驱动已有的锁。
 * 保持下列顺序。后面的控制写入会用到前面定义的算法和读写函数。 */
#include "camera_isp_pipeline.inc"
#include "camera_isp_meter.inc"
#include "camera_isp_adjust.inc"
#include "camera_isp_color.inc"
#include "camera_isp_exposure.inc"

/**
 * @brief 根据参数编号选择具体驱动操作。涉及模式切换时，还要决定以后由谁控制快门和颜色。
 * @param isp 已锁定的设备信息。
 * @param id 11 项画质参数之一。
 * @param value 已检查范围的目标值，单位见 camera_iq.c 的 spec[]。
 * @return 成功返回 IQ_OK，当前模式不允许手动控制返回 IQ_AUTO，驱动拒绝操作返回 IQ_BUSY。
 *         未知参数返回 IQ_SELECTOR。自动曝光时直接写增益的特殊处理见 iq_take_gain()。
 */
static int iq_apply(esp_video_isp_t *isp, iq_control_t id, int32_t value)
{
    switch (id) {
    case IQ_LIGHT:
    case IQ_CONTRAST:
    case IQ_SAT:
    case IQ_HUE:
        return iq_color(isp, id, value);
    case IQ_GAMMA:
        return iq_gamma_write(isp, value);
    case IQ_GAIN:
        return tuning.value[IQ_AE] == IQ_MODE_MANUAL ? iq_gain(isp, value) : IQ_AUTO;
    case IQ_SHARP:
        return iq_sharp(isp, value);
    case IQ_WB:
        return tuning.value[IQ_AWB] ? IQ_AUTO : iq_balance(isp, false, value);
    case IQ_AWB: {
        /* 从自动切到手动时，取最接近当前颜色的色温，减小切换时的色差。原来就在手动档则沿用旧值。 */
        int k = tuning.value[IQ_AWB] ? iq_temperature() : tuning.value[IQ_WB];
        bool was_auto = tuning.value[IQ_AWB] != 0;
        bool trim = tuning.rgb[0] != 50 || tuning.rgb[1] != 50 || tuning.rgb[2] != 50;
        /* 有微调时，切自动先去掉微调，切手动再加回。白平衡设置失败时尝试恢复原来的矩阵。 */
        if (trim && iq_rgb_write(isp, value ? NULL : tuning.rgb))
            return IQ_BUSY;
        int result = iq_balance(isp, value != 0, k);
        if (result != IQ_OK && trim)
            iq_rgb_write(isp, was_auto ? NULL : tuning.rgb);
        if (result == IQ_OK)
            tuning.value[IQ_WB] = k;
        return result;
    }
    case IQ_EXPOSURE:
        return tuning.value[IQ_AE] == IQ_MODE_MANUAL ? iq_exposure(isp, value) : IQ_AUTO;
    case IQ_AE: {
        if (value == tuning.value[IQ_AE])
            return IQ_OK;
        /* 切到手动前先读出当前增益。切换模式时还要关掉低照补偿，必要时将快门缩回常规范围。 */
        if (value == IQ_MODE_MANUAL && iq_gain_index(isp, &tuning.value[IQ_GAIN]))
            return IQ_BUSY;
#ifndef CAMERA_ISP_TEST
        if (tuning.low_light && iq_low_light_set(isp, false) != IQ_OK)
            return IQ_BUSY;
#endif
        /* 通知自动增益控制（AGC）算法停止或恢复调节。切到手动后记住当前曝光，便于电脑查询。 */
        int active =
            value == IQ_MODE_MANUAL ? ESP_VIDEO_ISP_PIPELINE_AGC_DISABLE : ESP_VIDEO_ISP_PIPELINE_AGC_ENABLE;
        if (esp_ipa_pipeline_ioctl(isp->ipa_pipeline, ESP_IPA_AGC_S_STATUS, &active) != ESP_OK)
            return IQ_BUSY;
        if (value == IQ_MODE_MANUAL)
            tuning.value[IQ_EXPOSURE] = iq_ticks(isp);
        return IQ_OK;
    }
    default:
        return IQ_SELECTOR;
    }
}

/**
 * @brief 启动时检查 SC2336 的标定表，缺少自动算法反馈的项目先用表中第一档。
 * 这些表由固件编译时选择的场景配置生成。白平衡、降噪、锐化和伽马都需要相应的表。
 * @return 必需数据存在且通过下方检查才返回 true。失败时相机不会继续注册 USB 视频服务。
 */
static bool iq_profile(void)
{
    const esp_ipa_config_t *cfg = esp_ipa_pipeline_get_config("SC2336");
    if (!cfg || !cfg->awb || !cfg->aen || !cfg->acc || !cfg->aen->sharpen_table ||
        !cfg->aen->sharpen_table_size || !cfg->aen->con_table || !cfg->aen->con_table_size ||
        !cfg->acc->sat_table || !cfg->acc->sat_table_size)
        return false;
    if (!cfg->adn || !cfg->adn->bf_table || !cfg->adn->bf_table_size)
        return false;
    if (!tuning.bf.level)
        tuning.bf = cfg->adn->bf_table[0].bf;
    if (tuning.bf.level < 2 || tuning.bf.level > 20)
        return false;
    tuning.awb = cfg->awb;
    const esp_ipa_awb_ct_point_t *p = cfg->awb->ref_points;
    unsigned n = cfg->awb->ref_points_count;
    /* 要在两个已知色温间估算增益，至少需要两个参考点，并且首尾点要覆盖滑块的整个范围。 */
    if (!p || n < 2 || p[0].ct > 2600 || p[n - 1].ct < 10000)
        return false;
    /* 每个点都要检查。色温必须递增，红蓝比值必须为正，防止换算时除以零或让增益超出硬件范围。 */
    for (unsigned i = 0; i < n; i++) {
        if ((i && p[i].ct <= p[i - 1].ct) || p[i].rg <= 0 || p[i].bg <= 0 || cfg->awb->red_gain_scale <= 0 ||
            cfg->awb->blue_gain_scale <= 0 || cfg->awb->red_gain_scale / p[i].rg >= 16 ||
            cfg->awb->blue_gain_scale / p[i].bg >= 16)
            return false;
    }
    /* 逐档检查锐化系数能否用硬件的 1/32 步长范围表示，低门槛也不能高于高门槛。 */
    for (unsigned i = 0; i < cfg->aen->sharpen_table_size; i++) {
        const esp_ipa_sharpen_t *s = &cfg->aen->sharpen_table[i].sharpen;
        if (s->h_coeff < 0 || s->h_coeff > 255.0f / 32 || s->m_coeff < 0 || s->m_coeff > 255.0f / 32 ||
            s->l_thresh > s->h_thresh)
            return false;
    }
    /* 开始采集后算法可能已经给出更合适的值。只给还没收到结果的项目补初值。 */
    if (!tuning.have_sharp)
        tuning.sharp = cfg->aen->sharpen_table[0].sharpen;
    if (!tuning.have_contrast)
        tuning.contrast = cfg->aen->con_table[0].contrast;
    if (!tuning.have_sat)
        tuning.sat = cfg->acc->sat_table[0].saturation;
    if (!cfg->aen->gamma || !cfg->aen->gamma->gamma_table || !cfg->aen->gamma->gamma_table_size)
        return false;
    const esp_ipa_gamma_t *base = &cfg->aen->gamma->gamma_table[0].gamma;
    if (!(tuning.gamma.flags & IPA_GAMMA_FLAGS_RED))
        tuning.gamma.red = base->red;
    if (!(tuning.gamma.flags & IPA_GAMMA_FLAGS_GREEN))
        tuning.gamma.green = base->green;
    if (!(tuning.gamma.flags & IPA_GAMMA_FLAGS_BLUE))
        tuning.gamma.blue = base->blue;
    float r, b;
    /* 尚未收到自动白平衡结果的通道，先用默认色温换算出的增益，避免从零开始。 */
    iq_gains(IQ_DEFAULT_WB_K, &r, &b);
    if (tuning.auto_r <= 0)
        tuning.auto_r = r;
    if (tuning.auto_b <= 0)
        tuning.auto_b = b;
    return true;
}

/**
 * @brief app_main() 在采集自检后调用此函数，为电脑调节画质做准备。
 * 先核对传感器和标定表，再写默认值。后续的参数存档恢复由 camera_profile.c 单独处理。
 * @return true 表示图像控制就绪。任何必要步骤失败都会返回 false，并停止后续 USB 视频初始化。
 */
bool camera_iq_start(void)
{
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp = s_esp_video_isp;
    /* 目标 1080p 模式每行耗时 27777 纳秒。行时间不一致会使曝光换算出错，所以在这里拦截。 */
    bool ok = isp && isp->sensor_tline_ns == IQ_LINE_TIME_NS && isp->sensor_attr.exposure &&
              isp->sensor_attr.gain && iq_profile();
    /* 按编号依次设置亮度、对比度、饱和度、清晰度。遇到失败就记下该项编号并停止后续设置。 */
    for (int i = IQ_LIGHT; ok && i <= IQ_SHARP; i++) {
        ok = iq_apply(isp, (iq_control_t)i, tuning.value[i]) == IQ_OK;
        if (!ok)
            ESP_LOGE("SC2336_IQ", "startup control=%d failed", i);
    }
    if (ok)
        ok = iq_color(isp, IQ_HUE, 0) == IQ_OK && iq_gamma_write(isp, 100) == IQ_OK;
    /* 口内档默认锁定白平衡。先写好指定色温的红蓝增益，成功后才记录为手动模式。 */
    if (ok && !IQ_DEFAULT_AWB) {
        ok = iq_balance(isp, false, IQ_DEFAULT_WB_K) == IQ_OK;
        if (ok)
            tuning.value[IQ_AWB] = 0;
    }
    /* 当前默认自动曝光。只有编译时选择了手动曝光，才会走这段并写固定快门。 */
    if (ok && IQ_DEFAULT_AE_MODE == IQ_MODE_MANUAL) {
        ok = iq_apply(isp, IQ_AE, IQ_MODE_MANUAL) == IQ_OK && iq_exposure(isp, IQ_DEFAULT_EXPOSURE) == IQ_OK;
        if (ok) {
            tuning.value[IQ_AE] = IQ_MODE_MANUAL;
            tuning.value[IQ_EXPOSURE] = IQ_DEFAULT_EXPOSURE;
        }
    }
    /* 只有整套初始参数都通过检查，才允许电脑接管调参。 */
    tuning.ready = ok;
    _lock_release(&s_isp_lock);
    return ok;
}

/**
 * @brief 自动曝光中收到指定增益的请求时，先转到手动并固定快门，防止算法马上改回去。
 * @param isp 已锁定的设备信息。
 * @param value 目标增益档号。电脑在自动档写 0 时，iq_request() 已经处理，不会走到这里。
 * @return 切换模式失败时直接返回错误。切换后写入成功返回 IQ_OK，写入失败则尝试恢复旧增益和自动模式，并返回原错误。
 */
static int iq_take_gain(esp_video_isp_t *isp, int32_t value)
{
    int rc = iq_apply(isp, IQ_AE, IQ_MODE_MANUAL);
    if (rc)
        return rc;
    tuning.value[IQ_AE] = IQ_MODE_MANUAL;
    rc = iq_gain(isp, value);
    if (rc == IQ_OK) {
        tuning.value[IQ_GAIN] = value;
        tuning.uncertain &= ~(1u << IQ_GAIN);
    } else {
        /* 切到手动时已保存原档。先恢复它，如果未能确认，就把增益标记为待核实。 */
        if (iq_gain(isp, tuning.value[IQ_GAIN]) != IQ_OK)
            tuning.uncertain |= 1u << IQ_GAIN;
        if (iq_apply(isp, IQ_AE, IQ_MODE_APERTURE_PRIORITY) == IQ_OK) {
            tuning.value[IQ_AE] = IQ_MODE_APERTURE_PRIORITY;
            return rc;
        }
    }
#ifndef CAMERA_ISP_TEST
    /* 写入成功或恢复自动失败时，相机都留在手动档。通知电脑刷新自动曝光开关。 */
    camera_uvc_mode_notify(true, false);
#endif
    return rc;
}

#ifndef CAMERA_ISP_TEST
/**
 * @brief 在锁内检查当前模式，把仍由算法控制的值交给 USB 状态通知接口。
 * @param isp 已锁定的设备信息。读数来源与电脑查询当前值时一致。
 * @param ae 是否检查曝光和增益。两者分别核实，读不出增益时就不发送该项。
 * @param awb 是否检查白平衡。自动模式下报告由红蓝增益估算的色温。
 */
static void iq_publish_auto(esp_video_isp_t *isp, bool ae, bool awb)
{
    if (ae && tuning.value[IQ_AE] != IQ_MODE_MANUAL) {
        int32_t gain;
        if (!(tuning.uncertain & (1u << IQ_EXPOSURE)))
            camera_uvc_auto_value_notify(1, 4, iq_ticks(isp));
        if (iq_gain_index(isp, &gain) == IQ_OK)
            camera_uvc_auto_value_notify(IQ_UVC_PROCESSING_UNIT, 4, gain);
    }
    if (awb && tuning.value[IQ_AWB] && !(tuning.uncertain & (1u << IQ_WB)))
        camera_uvc_auto_value_notify(IQ_UVC_PROCESSING_UNIT, 10, iq_temperature());
}

/**
 * @brief camera_uvc.c 中的 auto_feedback 任务约每 100 毫秒检查一次。
 * 维护任务忙时，调用方会跳过本轮。这里仅在控制就绪时尝试提交读数，电脑接收情况需另查。
 */
void camera_iq_feedback(void)
{
    _lock_acquire(&s_isp_lock);
    if (s_esp_video_isp && tuning.ready)
        iq_publish_auto(s_esp_video_isp, true, true);
    _lock_release(&s_isp_lock);
}
#endif

/**
 * @brief 电脑调参、板内接口和开机恢复共用的读写入口。一次只允许一个任务操作这些设置。
 * @param id 11 项画质参数之一。
 * @param write true 写入新值，false 查询当前值。
 * @param value 调用方提供的整数。写前先按规格表校验，读时只在返回 IQ_OK 后使用。
 * @return IQ_OK 表示本次请求成功。IQ_BUSY 表示设备尚未就绪或无法确认操作结果。
 *         参数编号或指针不对返回 IQ_SELECTOR，数值或模式不合适时返回相应错误码。
 */
int camera_iq_access(iq_control_t id, bool write, int32_t *value)
{
    if ((unsigned)id >= IQ_COUNT || !value)
        return IQ_SELECTOR;
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp = s_esp_video_isp;
    int rc = IQ_BUSY;
    if (isp && tuning.ready) {
#ifndef CAMERA_ISP_TEST
        /* 保存原曝光模式。切换模式或接管增益时可能暂时关掉低照补偿，失败后要判断是否可以恢复。 */
        const int previous_ae = tuning.value[IQ_AE];
        bool restore_light = write && tuning.low_light && (id == IQ_AE || id == IQ_GAIN);
#endif
        /* 自动曝光时单独处理增益，因为一个请求会同时影响曝光模式和增益。 */
        if (write && id == IQ_GAIN && tuning.value[IQ_AE] != IQ_MODE_MANUAL) {
            rc = iq_take_gain(isp, *value);
        } else if (write && id == IQ_SHARP) {
            /* 电脑手调清晰度时退出增强。即使写入的也是 255，仍要去掉CLAR 命令带来的中暗调提亮。 */
            rc = iq_set_clarity(isp, *value, false);
        } else if (write) {
            rc = iq_apply(isp, id, *value);
            if (rc == IQ_OK) {
#ifndef CAMERA_ISP_TEST
                bool switched = tuning.value[id] != *value && (id == IQ_AE || id == IQ_AWB);
#endif
                /* 确认写入成功才更新这一项。黑白模式允许当前饱和度为 0，但要保留上次的彩色档。 */
                tuning.value[id] = *value;
                if (id == IQ_SAT && *value > 0)
                    tuning.last_saturation = (uint8_t)*value;
                tuning.uncertain &= ~(1u << id);
#ifndef CAMERA_ISP_TEST
                /* 切回自动时，先告诉电脑模式变了，再补发这个模式下的当前值。 */
                if (switched) {
                    bool enabled = id == IQ_AE ? *value != IQ_MODE_MANUAL : *value != 0;
                    camera_uvc_mode_notify(id == IQ_AE, enabled);
                    if (enabled)
                        iq_publish_auto(isp, id == IQ_AE, id == IQ_AWB);
                }
#endif
            } else if (rc == IQ_BUSY && id != IQ_AE) {
                /* 驱动可能已写入新值，只是读回核对失败。先标记状态不确定，尝试写回一次旧值。
                 * 恢复成功才清标志，原请求仍按失败处理。曝光模式切换另有处理，不走这里。 */
                tuning.uncertain |= 1u << id;
                int restored = iq_apply(isp, id, tuning.value[id]);
                if (restored == IQ_OK)
                    tuning.uncertain &= ~(1u << id);
                else
                    tuning.uncertain |= 1u << id;
            }
        } else {
            /* 读普通项用上次确认的设置。自动曝光和白平衡会随画面变化，需重新换算快门和色温。 */
            *value = tuning.value[id];
            if (id == IQ_EXPOSURE && tuning.value[IQ_AE] != IQ_MODE_MANUAL)
                *value = iq_ticks(isp);
            if (id == IQ_WB && tuning.value[IQ_AWB])
                *value = iq_temperature();
            rc = (tuning.uncertain & (1u << id)) ? IQ_BUSY : IQ_OK;
            /* 自动增益另向传感器驱动查询。这次实际读取的结果决定返回码。 */
            if (id == IQ_GAIN && tuning.value[IQ_AE] != IQ_MODE_MANUAL)
                rc = iq_gain_index(isp, value);
        }
#ifndef CAMERA_ISP_TEST
        /* 修改失败且仍处于原曝光模式时，尝试恢复先前打开的低照补偿。若恢复失败，通知电脑开关仍关闭。 */
        if (rc != IQ_OK && restore_light && !tuning.low_light && tuning.value[IQ_AE] == previous_ae &&
            iq_low_light_set(isp, true) != IQ_OK)
            camera_uvc_ct_notify(CT_PRIORITY, 0, 0);
#endif
    }
    _lock_release(&s_isp_lock);
    if (write)
        ESP_LOGI("SC2336_IQ", "id=%u value=%ld rc=%d", id, (long)*value, rc);
    return rc;
}
