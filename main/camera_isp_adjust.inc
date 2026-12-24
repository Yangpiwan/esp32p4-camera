/**
 * @file  camera_isp_adjust.inc
 * @brief 向驱动写入图像参数并核对读回值。
 * 电脑的锐度滑块和 CLAR 命令都经 iq_set_clarity()。只有 CLAR 会开启中暗调提亮。
 */
/**
 * @brief 按视频设备接口（V4L2）读写一个参数。ioctl 在这里把操作交给指定驱动。
 * @param fd 设备编号，决定访问图像处理器还是摄像头。
 * @param write true 写驱动，false 读驱动。
 * @param cls 控制类别，由它和 entry 中的项目编号共同指定参数。
 * @param entry 调用方准备的数据，只在本次调用中借给驱动使用。
 * @return 驱动调用成功返回 IQ_OK，失败返回 IQ_BUSY。读回值是否相符由调用方检查。
 */
static int iq_ioctl(int fd, bool write, uint32_t cls, struct v4l2_ext_control *entry)
{
    struct v4l2_ext_controls group = {.ctrl_class = cls, .count = 1, .controls = entry};
    return ioctl(fd, write ? VIDIOC_S_EXT_CTRLS : VIDIOC_G_EXT_CTRLS, &group) == 0 ? IQ_OK : IQ_BUSY;
}

/**
 * @brief 调整亮度、对比度、饱和度或色调，再读回驱动设置核对。
 * @param isp 已锁定的图像处理器设备。
 * @param id 上述四种设置中的一项。
 * @param value 用户给出的滑块值。对比度和饱和度先按当前场景换算。
 * @return 写入成功且读回与换算值相同才返回 IQ_OK，否则返回 IQ_BUSY。
 */
static int iq_color(esp_video_isp_t *isp, int id, int32_t value)
{
    const uint32_t cid[] = {V4L2_CID_BRIGHTNESS, V4L2_CID_CONTRAST, V4L2_CID_SATURATION};
    /* 电脑的 128 表示保持当前算法基准。读回时核对的是换算后的驱动值。 */
    if (id == IQ_CONTRAST)
        value = iq_adjust(tuning.contrast, value, 128);
    if (id == IQ_SAT)
        value = iq_adjust(tuning.sat, value, 128);
    /* 电脑用百分之一度表示色调，硬件用 0～359 的整数角度。例如 -100 表示 -1°，写给硬件的是 359°。 */
    if (id == IQ_HUE)
        value = (value / 100 + 360) % 360;
    struct v4l2_ext_control c = {.id = id == IQ_HUE ? V4L2_CID_HUE : cid[id], .value = value};
    if (iq_ioctl(isp->isp_fd, true, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    /* 清掉刚才写入的值，再让驱动填入当前值。这里只验证驱动设置，画面效果还要看实际拍到的图像。 */
    c.value = 0;
    if (iq_ioctl(isp->isp_fd, false, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    return c.value == value ? IQ_OK : IQ_BUSY;
}

/**
 * @brief 按红、绿、蓝三条曲线调整画面明暗，写入后逐点核对。
 * @param isp 已锁定的图像处理器设备。
 * @param level 用户选的伽马档位，1～500。先合并逆光和低照度补偿，再查伽马表。
 * @param enhanced 本次要试写的增强模式。为 true 时查表后再提亮中暗调，读回成功前不改当前模式。
 * @return 档位越界返回 IQ_RANGE，写入或核对失败返回 IQ_BUSY，三条曲线都一致返回 IQ_OK。
 */
static int iq_gamma_write_mode(esp_video_isp_t *isp, int level, bool enhanced)
{
    if (level < 1 || level > 500)
        return IQ_RANGE;
    level = iq_gamma_level(level);
    esp_video_isp_gamma_ext_t g = {.enable = true,
                                   .flags = ESP_VIDEO_ISP_GAMMA_EXT_FLAG_RED |
                                            ESP_VIDEO_ISP_GAMMA_EXT_FLAG_GREEN |
                                            ESP_VIDEO_ISP_GAMMA_EXT_FLAG_BLUE};
    const esp_ipa_gamma_channel_t *src[] = {&tuning.gamma.red, &tuning.gamma.green, &tuning.gamma.blue};
    esp_video_isp_gamma_point_t *dst[] = {g.red_points, g.green_points, g.blue_points};
    const uint8_t *lut = iq_gamma_lut[level - 1];
    /* 外层逐个颜色通道处理，内层遍历曲线上的 16 个点。输入亮度不动，只替换对应的输出亮度。 */
    for (unsigned j = 0; j < 3; j++) {
        for (unsigned i = 0; i < ISP_GAMMA_CURVE_POINTS_NUM; i++) {
            dst[j][i].x = src[j]->x[i];
            dst[j][i].y = iq_detail_tone(lut[src[j]->y[i]], enhanced);
        }
    }
    struct v4l2_ext_control c = {
        .id = V4L2_CID_USER_ESP_ISP_GAMMA_EXT, .size = sizeof(g), .p_u8 = (uint8_t *)&g};
    if (iq_ioctl(isp->isp_fd, true, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    memset(&g, 0, sizeof(g));
    if (iq_ioctl(isp->isp_fd, false, V4L2_CID_USER_CLASS, &c) || !g.enable)
        return IQ_BUSY;
    /* 驱动会清掉已处理的更新标志，不能直接比较整个结构。核对开关和三条曲线的 48 个坐标点。 */
    for (unsigned j = 0; j < 3; j++) {
        for (unsigned i = 0; i < ISP_GAMMA_CURVE_POINTS_NUM; i++) {
            if (dst[j][i].x != src[j]->x[i] || dst[j][i].y != iq_detail_tone(lut[src[j]->y[i]], enhanced))
                return IQ_BUSY;
        }
    }
    return IQ_OK;
}

/**
 * @brief 保留当前增强模式，从算法的基础曲线重新计算，避免重复提亮。
 * @param isp 已锁定的图像处理器设备。
 * @param level 用户伽马档位，1～500。
 * @return 沿用 iq_gamma_write_mode() 的写入和核对结果。
 */
static int iq_gamma_write(esp_video_isp_t *isp, int level)
{
    return iq_gamma_write_mode(isp, level, tuning.enhanced);
}

/**
 * @brief 改清晰度时立即更新锐化，必要时一并重设降噪，避免等到光照变化时才生效。
 * @param isp 已锁定的图像处理器设备。
 * @param level 目标清晰度档位，0～255。
 * @return 本次写入均通过核对才返回 IQ_OK。失败返回 IQ_BUSY，上层可尝试恢复旧档。
 */
static int iq_sharp(esp_video_isp_t *isp, int32_t level)
{
    /* 进入或离开柔化区时都要重设降噪，否则离开后画面仍然偏软。上一次状态不明时也要重写。 */
    if (level < IQ_SHARP_NEUTRAL || tuning.value[IQ_SHARP] < IQ_SHARP_NEUTRAL ||
        (tuning.uncertain & (1u << IQ_SHARP))) {
        esp_video_isp_bf_t bf = {.enable = true, .level = iq_bf_level(level)};
        memcpy(bf.matrix, tuning.bf.matrix, sizeof(bf.matrix));
        struct v4l2_ext_control b = {
            .id = V4L2_CID_USER_ESP_ISP_BF, .size = sizeof(bf), .p_u8 = (uint8_t *)&bf};
        if (iq_ioctl(isp->isp_fd, true, V4L2_CID_USER_CLASS, &b))
            return IQ_BUSY;
        memset(&bf, 0, sizeof(bf));
        if (iq_ioctl(isp->isp_fd, false, V4L2_CID_USER_CLASS, &b) || !bf.enable ||
            bf.level != iq_bf_level(level) || memcmp(bf.matrix, tuning.bf.matrix, sizeof(bf.matrix)))
            return IQ_BUSY;
    }
    /* 再设置锐化。除增强系数和门槛外，还要把决定邻近像素相对权重的 3×3 模板一起传给驱动。 */
    esp_ipa_sharpen_t p = iq_edges(level);
    esp_video_isp_sharpen_t s = {.enable = true,
                                 .h_thresh = p.h_thresh,
                                 .l_thresh = p.l_thresh,
                                 .h_coeff = p.h_coeff,
                                 .m_coeff = p.m_coeff};
    for (unsigned i = 0; i < 3; i++)
        for (unsigned j = 0; j < 3; j++)
            s.matrix[i][j] = p.matrix[i][j];
    struct v4l2_ext_control c = {
        .id = V4L2_CID_USER_ESP_ISP_SHARPEN, .size = sizeof(s), .p_u8 = (uint8_t *)&s};
    if (iq_ioctl(isp->isp_fd, true, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    memset(&s, 0, sizeof(s));
    if (iq_ioctl(isp->isp_fd, false, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    if (!s.enable || s.h_coeff != p.h_coeff || s.m_coeff != p.m_coeff || s.h_thresh != p.h_thresh ||
        s.l_thresh != p.l_thresh)
        return IQ_BUSY;
    /* 逐行核对 9 个权重。任何一个与预期不同，整次清晰度设置都按失败处理。 */
    for (unsigned i = 0; i < 3; i++)
        for (unsigned j = 0; j < 3; j++)
            if (s.matrix[i][j] != p.matrix[i][j])
                return IQ_BUSY;
    return IQ_OK;
}

/**
 * @brief 一次读出临时增强标志和清晰度，供 camera_keys_status() 填写 KEY1 状态页。
 * @return 位 13 表示增强已开启，位 16～23 是最近确认的清晰度。这里不重新读取 ISP。
 */
uint32_t camera_clarity_flags(void)
{
    _lock_acquire(&s_isp_lock);
    uint32_t bits = (tuning.enhanced ? 1u << IQ_KEY_ENHANCED_BIT : 0u) |
                    ((uint32_t)tuning.value[IQ_SHARP] << IQ_KEY_SHARPNESS_SHIFT);
    _lock_release(&s_isp_lock);
    return bits;
}

/**
 * @brief 一次处理清晰度和临时增强开关，避免滑块和 CLAR 命令各改一半。
 * @param isp 调用方已持有 s_isp_lock，直到设置完成或尝试恢复后才释放。
 * @param level 目标清晰度，0～255。iq_edges() 根据当前标定档换算实际系数。
 * @param enhanced true 开启临时增强，false 恢复原档或采用电脑手动写入的档位。
 * @return IQ_OK 表示本次需要写入的项目都已读回核对。失败时返回原错误，未确认的项目记入 uncertain。
 */
static int iq_set_clarity(esp_video_isp_t *isp, int level, bool enhanced)
{
    const uint32_t sharp_bit = 1u << IQ_SHARP, gamma_bit = 1u << IQ_GAMMA;
    const int previous = tuning.value[IQ_SHARP];
    /* 第 1 步，先调锐化和必要的降噪。只有增强开关变化时，才需要在这里重写亮度曲线。 */
    int rc = iq_sharp(isp, level);
    /* 比如 CLAR 从 52 切到 255，锐度写入成功后还须等提亮曲线核对通过才能报告增强成功。 */
    if (rc == IQ_OK && enhanced != tuning.enhanced) {
        int gamma = tuning.value[IQ_GAMMA];
        rc = iq_gamma_write_mode(isp, gamma, enhanced);
        /* 只有新曲线写入或核对失败才尝试旧模式。两次都失败时暂时不能信任伽马读数。 */
        if (rc == IQ_OK || iq_gamma_write(isp, gamma) == IQ_OK)
            tuning.uncertain &= ~gamma_bit;
        else
            tuning.uncertain |= gamma_bit;
    }
    if (rc != IQ_OK) {
        /* 第 2 步，任一项失败都尝试退回原清晰度。先置位，让 iq_sharp() 连同降噪一起恢复。
         * 即便旧档恢复成功，本次切换仍然失败，按键任务据此上报。 */
        tuning.uncertain |= sharp_bit;
        if (iq_sharp(isp, previous) == IQ_OK)
            tuning.uncertain &= ~sharp_bit;
        return rc;
    }
    /* 第 3 步，全部核对成功后才更新状态。只在进入增强时记下原档，供退出增强和保存设置使用。 */
    if (enhanced && !tuning.enhanced)
        tuning.original_sharp = previous;
    tuning.enhanced = enhanced;
    tuning.value[IQ_SHARP] = level;
    tuning.uncertain &= ~sharp_bit;
#ifndef CAMERA_ISP_TEST
    /* 设备 3 是 UVC 处理单元，控件 8 是清晰度。提交状态通知后由电脑决定何时刷新属性页。 */
    camera_uvc_auto_value_notify(IQ_UVC_PROCESSING_UNIT, IQ_UVC_SHARPNESS, level);
#endif
    return IQ_OK;
}

/**
 * @brief 电脑发来 CLAR 命令后切换本次取景的锐化和中暗调提亮。按键任务先取得配置编辑权，这里再锁住 ISP。
 * @return true 表示切换成功。设备未就绪、旧档状态不确定或本次写入核对失败都返回 false。
 */
bool camera_clarity_toggle(void)
{
    const uint32_t mask = (1u << IQ_SHARP) | (1u << IQ_GAMMA);
    bool ok = false;
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp = s_esp_video_isp;
    /* 旧状态不确定时先等相关项目重新写入成功，避免记住一份无法核实的恢复值。 */
    if (isp && tuning.ready && !(tuning.uncertain & mask)) {
        /* 例如原档是 88，两次 CLAR 命令依次切到 255 和 88。原档已是 255 时，仍能切换提亮效果。 */
        int next = tuning.enhanced ? tuning.original_sharp : IQ_SHARP_MAX;
        ok = iq_set_clarity(isp, next, !tuning.enhanced) == IQ_OK;
    }
    _lock_release(&s_isp_lock);
    return ok;
}
