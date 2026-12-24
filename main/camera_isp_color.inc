/**
 * @file  camera_isp_color.inc
 * @brief 处理色温、三色微调和配置快照。
 * 自动白平衡的最近增益用于估算色温。保存参数时，快照排除 CLAR 命令设置的临时锐度。
 */
/**
 * @brief 根据手动选择的色温，估算白平衡要用的红、蓝增益。
 * @param k 目标色温，2600～10000 K。参考数据来自本次编译使用的 ECO5 白点标定表。
 * @param r 输出红色增益。
 * @param b 输出蓝色增益。两个增益用于调节颜色，不能据此判断实拍色差。
 */
static void iq_gains(int k, float *r, float *b)
{
    const esp_ipa_awb_ct_point_t *p = tuning.awb->ref_points;
    unsigned i = 1;
    /* 从低到高找到夹住目标色温的两个参考点。f 表示目标在这段中的位置，0.5 就是取两端的平均比例。 */
    while (i + 1 < tuning.awb->ref_points_count && (uint32_t)k > p[i].ct)
        ++i;
    float f = ((float)k - p[i - 1].ct) / (p[i].ct - p[i - 1].ct);
    *r = tuning.awb->red_gain_scale / (p[i - 1].rg * (1 - f) + p[i].rg * f);
    *b = tuning.awb->blue_gain_scale / (p[i - 1].bg * (1 - f) + p[i].bg * f);
}

/**
 * @brief 自动白平衡只给出了红蓝增益，电脑属性页需要显示一个对应的色温值。
 * 遍历 2600～10000 K，每次前进 100 K。计算红、蓝两项偏差的平方和，保留偏差最小的档位。
 * @return 最接近当前颜色的估计色温，单位 K。切到手动白平衡时也从这档开始。
 */
static int iq_temperature(void)
{
    float best = 1000;
    int kbest = 5000;
    for (int k = 2600; k <= 10000; k += 100) {
        float r, b;
        iq_gains(k, &r, &b);
        r -= tuning.auto_r;
        b -= tuning.auto_b;
        float dist = r * r + b * b;
        if (dist < best) {
            best = dist;
            kbest = k;
        }
    }
    return kbest;
}

/**
 * @brief 在颜色校正矩阵上分别调整红、绿、蓝通道，写回后与驱动的记录比较。
 * @param isp 已锁定的图像处理器设备。
 * @param rgb 三个微调值，各为 0～100。传 NULL 时恢复基础矩阵，不会删除用户保存的微调值。
 * @return 写入且读回一致返回 IQ_OK，读不到基础矩阵或核对失败返回 IQ_BUSY。
 */
static int iq_rgb_write(esp_video_isp_t *isp, const uint8_t *rgb)
{
    esp_video_isp_ccm_t m = {.enable = true};
    if (!tuning.have_ccm) {
        /* 自动算法还没提供矩阵时，先向驱动读取当前设置。 */
        struct v4l2_ext_control c = {
            .id = V4L2_CID_USER_ESP_ISP_CCM, .size = sizeof(m), .p_u8 = (uint8_t *)&m};
        if (iq_ioctl(isp->isp_fd, false, V4L2_CID_USER_CLASS, &c))
            return IQ_BUSY;
        if (!m.enable) {
            /* 原先没有开启颜色校正，就用对角线为 1 的矩阵，让红、绿、蓝各自保持原值。 */
            memset(&m, 0, sizeof(m));
            m.enable = true;
            for (int j = 0; j < 3; j++)
                m.matrix[j][j] = 1.0f;
        }
        memcpy(tuning.base_ccm, m.matrix, sizeof(tuning.base_ccm));
        tuning.have_ccm = true;
    }
    /* 每行只调一种输出颜色。以 50 为原点，调到 0 是原来的 75%，调到 100 是原来的 125%。 */
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            m.matrix[i][j] = tuning.base_ccm[i][j] * (rgb ? (150 + rgb[i]) / 200.0f : 1.0f);
    struct v4l2_ext_control c = {.id = V4L2_CID_USER_ESP_ISP_CCM, .size = sizeof(m), .p_u8 = (uint8_t *)&m};
    if (iq_ioctl(isp->isp_fd, true, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    esp_video_isp_ccm_t actual = {0};
    c.p_u8 = (uint8_t *)&actual;
    return iq_ioctl(isp->isp_fd, false, V4L2_CID_USER_CLASS, &c) || !actual.enable ||
                   memcmp(m.matrix, actual.matrix, sizeof(m.matrix))
               ? IQ_BUSY
               : IQ_OK;
}

/**
 * @brief 读写红、绿、蓝微调。自动白平衡时先记住设置，等切到手动时再应用。
 * @param rgb 由调用方提供的 3 字节数组，顺序为红、绿、蓝，每项 0～100。
 * @param write true 写新设置，false 读出已记录的设置。
 * @return 成功返回 IQ_OK。超出范围返回 IQ_RANGE，设备未就绪或写入失败返回 IQ_BUSY。
 */
int camera_rgb(uint8_t rgb[3], bool write)
{
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp = s_esp_video_isp;
    int ret = IQ_OK;
    if (!isp || !tuning.ready)
        ret = IQ_BUSY;
    else if (!write)
        memcpy(rgb, tuning.rgb, 3);
    else if (rgb[0] > 100 || rgb[1] > 100 || rgb[2] > 100)
        ret = IQ_RANGE;
    else if (!tuning.value[IQ_AWB] && iq_rgb_write(isp, rgb)) {
        /* 手动白平衡下写新值失败。尝试写回旧矩阵并保留旧设置，恢复是否成功在此处没有再次确认。 */
        iq_rgb_write(isp, tuning.rgb);
        ret = IQ_BUSY;
    } else
        memcpy(tuning.rgb, rgb, 3);
    _lock_release(&s_isp_lock);
    return ret;
}

/**
 * @brief 查询恢复彩色要用的饱和度，供电脑通过扩展功能第 8 项读取。
 * @return 最近一次设置成功的非零档位。还没有调整过时返回出厂饱和度。
 */
uint8_t camera_last_saturation(void)
{
    _lock_acquire(&s_isp_lock);
    uint8_t level = tuning.last_saturation;
    _lock_release(&s_isp_lock);
    return level;
}

/**
 * @brief 让 camera_profile.c 一次取齐同一时刻的设置，避免读到修改一半的数据。
 * @param out 接收 IQ_COUNT 个参数。饱和度取最近的彩色档，曝光等参数由保存任务再按恢复规则处理。
 * @param rgb 接收红、绿、蓝三个微调值。调用方负责提供空间，并在取完数据后写入闪存。
 */
void camera_snapshot(int32_t *out, uint8_t rgb[3])
{
    _lock_acquire(&s_isp_lock);
    memcpy(out, tuning.value, sizeof(tuning.value));
    out[IQ_SAT] = tuning.last_saturation;
    /* 增强期间若用户改了其他设置，保存任务仍应写入增强前的清晰度，避免把临时值带到下次开机。 */
    if (tuning.enhanced)
        out[IQ_SHARP] = tuning.original_sharp;
    memcpy(rgb, tuning.rgb, 3);
    _lock_release(&s_isp_lock);
}

/**
 * @brief 同时写入白平衡所需的红蓝增益，避免两种颜色分两次切换。
 * @param isp 已锁定的图像处理器设备。
 * @param automatic true 使用算法最近给出的增益，false 按手动色温换算。
 * @param k 手动色温，单位 K。自动模式下忽略。
 * @return 驱动返回白平衡已开启且两路增益均与写入值相同才返回 IQ_OK，否则返回 IQ_BUSY。
 */
static int iq_balance(esp_video_isp_t *isp, bool automatic, int k)
{
    esp_video_isp_wb_t wb = {.enable = true, .red_gain = tuning.auto_r, .blue_gain = tuning.auto_b};
    if (!automatic)
        iq_gains(k, &wb.red_gain, &wb.blue_gain);
    struct v4l2_ext_control c = {.id = V4L2_CID_USER_ESP_ISP_WB, .size = sizeof(wb), .p_u8 = (uint8_t *)&wb};
    if (iq_ioctl(isp->isp_fd, true, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    float r = wb.red_gain, b = wb.blue_gain;
    memset(&wb, 0, sizeof(wb));
    if (iq_ioctl(isp->isp_fd, false, V4L2_CID_USER_CLASS, &c))
        return IQ_BUSY;
    return wb.enable && r == wb.red_gain && b == wb.blue_gain ? IQ_OK : IQ_BUSY;
}
