/**
 * @file  camera_isp_pipeline.inc
 * @brief 将自动算法的结果与当前用户设置合并，交给驱动处理本帧。
 * 输入是算法参数。先缓存基准，再改临时副本，避免每帧反复叠加锐化和提亮。
 */
/**
 * @brief 对伽马曲线的输出点做一次中暗调提亮，三个颜色通道都用同一算法。
 * @param y 查完伽马表的亮度，0～255。
 * @param enhanced 是否启用 CLAR 临时增强。关闭时原样返回。
 * @return 亮度为 0 或达到 224 时保持原值。96～128 加 18 级，两侧逐渐减小增量。
 */
static uint8_t iq_detail_tone(uint8_t y, bool enhanced)
{
    if (!enhanced || y >= 224)
        return y;
    /* 取到黑端和高光边界的较短距离，最多取 96。乘 3 再除 16，加 8 用于四舍五入。 */
    unsigned span = MIN(96u, MIN((unsigned)y, 224u - y));
    return y + ((span * 3u + 8u) >> 4);
}

/**
 * @brief 按新的伽马档位调整一条亮度曲线，只需换算这条曲线的 16 个点。
 * @param channel 单个颜色通道的曲线。保留各点的输入亮度 x，直接更新输出亮度 y。
 * @param level 从 1 到 500 的档位。表从第 0 行开始，所以取 level-1 对应的那一行。
 */
static void iq_gamma_channel(esp_ipa_gamma_channel_t *channel, int level)
{
    const uint8_t *lut = iq_gamma_lut[level - 1]; /* 用原输出亮度作下标，直接查出调整后的亮度。 */
    for (unsigned i = 0; i < ISP_GAMMA_CURVE_POINTS_NUM; i++)
        channel->y[i] = iq_detail_tone(lut[channel->y[i]], tuning.enhanced);
}

/**
 * @brief 按颜色通道保存算法最新的亮度曲线。
 * @param g 算法本次给出的数据。flags 的每一位表示哪个通道有更新，没更新的沿用上一次。
 */
static void iq_cache_gamma(const esp_ipa_gamma_t *g)
{
    if (g->flags & IPA_GAMMA_FLAGS_RED)
        tuning.gamma.red = g->red;
    if (g->flags & IPA_GAMMA_FLAGS_GREEN)
        tuning.gamma.green = g->green;
    if (g->flags & IPA_GAMMA_FLAGS_BLUE)
        tuning.gamma.blue = g->blue;
    tuning.gamma.flags |= g->flags;
}

/**
 * @brief 把用户的档位换成实际调节值。滑块处在基准档时，保留算法原值。
 * 例如算法给的对比度为 160，用户选 128 时仍用 160。改到 64 就取 160 的一半。
 * @param base 算法给出的原值，先限制在 0～255。
 * @param position 用户选的档位，范围 0～255。
 * @param neutral 基准档。对比度和饱和度用 128，清晰度用 52。
 * @return 基准档以下按比例减到 0，以上按比例升到 255。清晰度超过 52 后另由 iq_edges() 限幅。
 */
static int iq_adjust(int base, int position, int neutral)
{
    base = MAX(0, MIN(255, base));
    if (position <= neutral)
        return (base * position + neutral / 2) / neutral;
    return base + ((255 - base) * (position - neutral) + (255 - neutral) / 2) / (255 - neutral);
}

/**
 * @brief 用清晰度档位调整图像边缘的增强程度。弱纹理和明显轮廓分别处理。
 * @param level 用户选的清晰度，0～255。52 保留当前场景的原始设置。
 * @return 调好的锐化参数副本。原始标定值还要用来处理下一次调节。
 */
static esp_ipa_sharpen_t iq_edges(int level)
{
    esp_ipa_sharpen_t edges = tuning.sharp;
    /* 滑块给的是相对强度。相同的 255 在亮处和暗处可能换算出不同的锐化系数。 */
    if (level == IQ_SHARP_NEUTRAL)
        return edges;
    /* 硬件系数每步是 1/32（Q3.5 格式）。先乘 32 按整数档调节，写回前再除以 32。 */
    int medium_coeff = (int)(edges.m_coeff * 32.0f);
    int strong_coeff = (int)(edges.h_coeff * 32.0f);
    if (level < IQ_SHARP_NEUTRAL) {
        /* 柔化区。强边缘和中等边缘一起减弱，降噪强度由 iq_bf_level() 另算。 */
        strong_coeff = iq_adjust(strong_coeff, level, IQ_SHARP_NEUTRAL);
        medium_coeff = iq_adjust(medium_coeff, level, IQ_SHARP_NEUTRAL);
    } else {
        /* 用本档标定的中等边缘系数选曲线。原值不超过 2/32 时按容易显噪的场景处理，
         * 提高门槛、减小增强幅度，避免把颗粒和网纹也当作轮廓放大。 */
        bool noise_prone = medium_coeff <= 2;
        int steps = level - IQ_SHARP_NEUTRAL; /* 从中性档升至 255 共 203 步。 */
        int low_target = noise_prone ? 12 : 9;
        int high_target = noise_prone ? 30 : 24;
        /* 目标系数按 1/32 计。普通档最高用 96/32 和 48/32，易显噪档用 80/32 和 32/32。
         * 只改强度和门槛，保留该增益档的 3×3 邻域权重。 */
        strong_coeff +=
            (((noise_prone ? 80 : 96) - strong_coeff) * steps + IQ_SHARP_STEPS / 2) / IQ_SHARP_STEPS;
        medium_coeff +=
            (((noise_prone ? 32 : 48) - medium_coeff) * steps + IQ_SHARP_STEPS / 2) / IQ_SHARP_STEPS;
        /* 低门槛只在前 48 步向上调，高门槛按剩余步数的平方逐渐靠近目标。
         * 若算法本来已经给出更高的低门槛或更低的高门槛，对应的调节就跳过。 */
        if (edges.l_thresh < low_target) {
            const int rise = MIN(steps, IQ_SHARP_RAMP);
            edges.l_thresh += ((low_target - edges.l_thresh) * rise + IQ_SHARP_RAMP / 2) / IQ_SHARP_RAMP;
        }
        if (edges.h_thresh > high_target) {
            const int remaining = IQ_SHARP_STEPS - steps;
            const int scale = IQ_SHARP_STEPS * IQ_SHARP_STEPS;
            const int offset = (edges.h_thresh - high_target) * remaining * remaining;
            edges.h_thresh = high_target + (offset + scale / 2) / scale;
        }
        if (edges.h_thresh < edges.l_thresh)
            edges.h_thresh = edges.l_thresh;
    }
    edges.h_coeff = strong_coeff / 32.0f;
    edges.m_coeff = medium_coeff / 32.0f;
    return edges;
}

/**
 * @brief 清晰度调低时，同时增加原始图像的降噪强度，让画面变柔和。
 * @param level 清晰度滑块值，0～255。
 * @return 52 档及以上沿用算法的降噪等级。低于 52 时逐步加强，0 档达到驱动上限 20。
 */
static uint8_t iq_bf_level(int level)
{
    int base = tuning.bf.level;
    if (level >= IQ_SHARP_NEUTRAL)
        return base;
    const int softening = IQ_SHARP_NEUTRAL - level;
    return base + ((20 - base) * softening + IQ_SHARP_NEUTRAL / 2) / IQ_SHARP_NEUTRAL;
}

/**
 * @brief 合并伽马、逆光和低照度补偿，只计算这次写给硬件的档位，保留原滑块值。
 * @param user 用户选的档位。100 表示不额外调整基础曲线。
 * @return 逆光每档加 7%，低照度加 38%，两项相加后取整，最高 500。
 *         例如用户选 100、逆光 2 档且开启低照度，实际用 152 档。
 */
static int iq_gamma_level(int user)
{
    return MIN(500, (user * (100 + 7 * tuning.backlight + (tuning.low_light ? 38 : 0)) + 50) / 100);
}

/**
 * @brief 驱动准备应用自动算法的结果时，先保留用户指定的画质和模式。
 * @param m 算法给出的本轮参数。flags 标明哪些项目需要更新。
 * @return 初始化尚未完成时直接返回原参数。就绪后返回叠加用户设置的副本。
 *         副本只供本次 config_isp_and_camera() 使用，下次调用会覆盖它。
 */
static esp_ipa_metadata_t *camera_iq_filter(esp_ipa_metadata_t *m)
{
    /* 第 1 步，保存这次有更新的算法原值。算法每次只需提供部分参数，所以要保留其他项。 */
    if (m->flags & IPA_METADATA_FLAGS_CCM) {
        memcpy(tuning.base_ccm, m->ccm.matrix, sizeof(tuning.base_ccm));
        tuning.have_ccm = true;
    }
    if (m->flags & IPA_METADATA_FLAGS_RG)
        tuning.auto_r = m->red_gain;
    if (m->flags & IPA_METADATA_FLAGS_BG)
        tuning.auto_b = m->blue_gain;
    if (m->flags & IPA_METADATA_FLAGS_GAMMA)
        iq_cache_gamma(&m->gamma);
    if (m->flags & IPA_METADATA_FLAGS_CN) {
        tuning.contrast = m->contrast;
        tuning.have_contrast = true;
    }
    if (m->flags & IPA_METADATA_FLAGS_ST) {
        tuning.sat = m->saturation;
        tuning.have_sat = true;
    }
    if (m->flags & IPA_METADATA_FLAGS_BF)
        tuning.bf = m->bf;
    if (m->flags & IPA_METADATA_FLAGS_SH) {
        tuning.sharp = m->sharpen;
        tuning.have_sharp = true;
    }
    if (!tuning.ready)
        return m;
    /* 第 2 步，在副本上调整画质。调用方持有同一把锁，才能让多次调用共用这块内存。 */
    static esp_ipa_metadata_t adjusted;
    /* 每次都从本轮算法结果开始，避免把上一帧已经增强过的数值再放大一次。 */
    adjusted = *m;
    /* 手动白平衡时逐行调整红、绿、蓝输出。以红色为例，滑块值 50 对应 (150+50)/200，即保持原值。 */
    if ((m->flags & IPA_METADATA_FLAGS_CCM) && !tuning.value[IQ_AWB])
        for (int c = 0; c < 3; c++)
            for (int k = 0; k < 3; k++)
                adjusted.ccm.matrix[c][k] = tuning.base_ccm[c][k] * (150 + tuning.rgb[c]) / 200.0f;
    if (m->flags & IPA_METADATA_FLAGS_CN)
        adjusted.contrast = iq_adjust(tuning.contrast, tuning.value[IQ_CONTRAST], 128);
    if (m->flags & IPA_METADATA_FLAGS_ST)
        adjusted.saturation = iq_adjust(tuning.sat, tuning.value[IQ_SAT], 128);
    if (m->flags & IPA_METADATA_FLAGS_BF)
        adjusted.bf.level = iq_bf_level(tuning.value[IQ_SHARP]);
    if (m->flags & IPA_METADATA_FLAGS_SH)
        adjusted.sharpen = iq_edges(tuning.value[IQ_SHARP]);
    /* 算法重算伽马曲线时也要保留 CLAR 的提亮效果。即使本轮伽马档恰好为 100，增强时仍需提亮中暗调。 */
    if ((m->flags & IPA_METADATA_FLAGS_GAMMA) &&
        (tuning.enhanced || iq_gamma_level(tuning.value[IQ_GAMMA]) != 100)) {
        int level = iq_gamma_level(tuning.value[IQ_GAMMA]);
        if (m->gamma.flags & IPA_GAMMA_FLAGS_RED)
            iq_gamma_channel(&adjusted.gamma.red, level);
        if (m->gamma.flags & IPA_GAMMA_FLAGS_GREEN)
            iq_gamma_channel(&adjusted.gamma.green, level);
        if (m->gamma.flags & IPA_GAMMA_FLAGS_BLUE)
            iq_gamma_channel(&adjusted.gamma.blue, level);
    }
    /* 第 3 步，清掉不允许算法改写的标志。亮度和色调始终由用户指定。
     * 手动白平衡时保留红蓝增益，手动曝光时保留快门时间和传感器增益。 */
    adjusted.flags &= ~(IPA_METADATA_FLAGS_BR | IPA_METADATA_FLAGS_HUE);
    if (!tuning.value[IQ_AWB])
        adjusted.flags &= ~(IPA_METADATA_FLAGS_RG | IPA_METADATA_FLAGS_BG);
    if (tuning.value[IQ_AE] == IQ_MODE_MANUAL) {
        adjusted.flags &= ~(IPA_METADATA_FLAGS_ET | IPA_METADATA_FLAGS_GN);
    } else if ((adjusted.flags & IPA_METADATA_FLAGS_GN) && adjusted.gain > 16.0f) {
        /* 只限制 IPA 自动给出的倍数，手动增益独立直写传感器的 193 档菜单。 */
        adjusted.gain = 16.0f;
    }
    return &adjusted;
}
