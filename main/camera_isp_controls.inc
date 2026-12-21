/* 本文件只编入构建目录中的 esp_video ISP 管线副本。借用官方文件描述符与同一把锁，
 * 串行处理 IPA 和 UVC，避免第二个写入者覆盖手动设置。无逐像素软件处理。 */
#include "camera_iq.h"
#include "camera_iq_tables.h"

static struct {
    bool ready, have_sharp, have_contrast, have_sat;
    uint32_t uncertain; /* 驱动拒绝回读、回滚也未确认时，下次 SET 成功前不回显旧值 */
    int32_t value[IQ_COUNT];
    float auto_r, auto_b;
    float base_ccm[3][3];
    uint8_t rgb[3]; /* 0～100 映射为输出通道 0.75～1.25 倍。自动时保留但旁路。 */
    bool have_ccm, slow_allowed;
    bool low_light; /* 本次取景提亮暗部，只有自动曝光另允许慢快门。 */
    uint8_t backlight; /* 0 保留原始曲线，1～4 分级提亮中暗部。 */
    const esp_ipa_awb_config_t *awb;
    esp_ipa_denoising_bf_t bf; /* 保存自动算法的原始档，退出柔化区直接恢复。 */
    esp_ipa_sharpen_t sharp;
    esp_ipa_gamma_t gamma;
    uint32_t contrast, sat;
    uint8_t last_saturation; /* 当前会话允许 0 显示黑白，开机使用最后非零档。 */
} tuning = {
    .last_saturation=IQ_DEFAULT_SATURATION,
    .rgb={50,50,50},
    .value = {IQ_DEFAULT_BRIGHTNESS, IQ_DEFAULT_CONTRAST, IQ_DEFAULT_SATURATION,
              IQ_DEFAULT_SHARPNESS, IQ_DEFAULT_WB_K, 1, IQ_DEFAULT_EXPOSURE, 8, 0, 100, 0}
};

/* 仅变换 16 个 Y 值。保留原有 X 间距、三通道差别和末端点。 */
static void iq_gamma_channel(esp_ipa_gamma_channel_t *channel, int level)
{
    const uint8_t *lut=iq_gamma_lut[level-1];
    for (unsigned i=0;i<ISP_GAMMA_CURVE_POINTS_NUM;i++) channel->y[i]=lut[channel->y[i]];
}

/* IPA 可以单独更新一个通道，没更新的通道沿用上次曲线。 */
static void iq_cache_gamma(const esp_ipa_gamma_t *g)
{
    if (g->flags & IPA_GAMMA_FLAGS_RED) tuning.gamma.red=g->red;
    if (g->flags & IPA_GAMMA_FLAGS_GREEN) tuning.gamma.green=g->green;
    if (g->flags & IPA_GAMMA_FLAGS_BLUE) tuning.gamma.blue=g->blue;
    tuning.gamma.flags |= g->flags;
}

/* 中点跟随当前增益或色温对应的曲线。两侧各自线性伸缩到 0 和 255。 */
static int iq_adjust(int base, int position, int neutral)
{
    base = MAX(0, MIN(255, base));
    if (position <= neutral) return (base * position + neutral / 2) / neutral;
    return base + ((255 - base) * (position - neutral) + (255 - neutral) / 2) / (255 - neutral);
}

/* 52 保留原标定。上半程先打开中等边缘，强度继续按 Q3.5 线性增加。
 * 暗场用较高的门槛，限制放大两像素交替纹和颗粒。 */
static esp_ipa_sharpen_t iq_edges(int level)
{
    esp_ipa_sharpen_t s=tuning.sharp;
    if (level==52) return s;
    int m=(int)(s.m_coeff*32.0f);
    s.h_coeff=iq_adjust((int)(s.h_coeff*32.0f),level,52)/32.0f;
    if (level<52) {
        m=iq_adjust(m,level,52);
    } else {
        int n=level-52;
        /* ECO5 暗场原表以低中频增益抑制网纹，保留这组与亮场的差别。 */
        bool noisy=m<=2;
        int mid=noisy ? 40 : 60;
        int low=10;
        int high=noisy ? 16 : 13;
        m+=((MAX(m,mid)-m)*n+101)/203;
        /* 先压制弱纹，再提升强边缘。避免中档已经明显放大平坦区颗粒。 */
        if (s.l_thresh<low) s.l_thresh+=((low-s.l_thresh)*n*(406-n)+20604)/(203*203);
        if (s.h_thresh>high)
            s.h_thresh=high+((s.h_thresh-high)*(203-n)*(203-n)+20604)/(203*203);
        if (s.h_thresh<s.l_thresh) s.h_thresh=s.l_thresh;
    }
    s.m_coeff=m/32.0f;
    return s;
}

/* 低于默认档时叠加传感器域的单帧柔化，零档达到 IDF 规定的 20 级上限。 */
static uint8_t iq_bf_level(int level)
{
    int base=tuning.bf.level;
    return level>=52 ? base : base+((20-base)*(52-level)+26)/52;
}

/* 逆光与用户的 Gamma 独立保存。到达自动增益上限后，仍能在 ISP 抬起暗部。 */
static int iq_gamma_level(int user)
{
    return MIN(500,(user*(100+7*tuning.backlight+(tuning.low_light ? 38 : 0))+50)/100);
}

/* 持锁期间先保存算法原值，再在工作副本上应用滑块。算法下一帧仍看到原值，避免累乘。
 * 算法可能仅在增益档切换时上报一次某项，因此没有上报的字段沿用上次的原值。 */
static esp_ipa_metadata_t *camera_iq_filter(esp_ipa_metadata_t *m)
{
    if (m->flags & IPA_METADATA_FLAGS_CCM) {
        memcpy(tuning.base_ccm,m->ccm.matrix,sizeof(tuning.base_ccm));
        tuning.have_ccm=true;
    }
    if (m->flags & IPA_METADATA_FLAGS_RG) tuning.auto_r = m->red_gain;
    if (m->flags & IPA_METADATA_FLAGS_BG) tuning.auto_b = m->blue_gain;
    if (m->flags & IPA_METADATA_FLAGS_GAMMA) iq_cache_gamma(&m->gamma);
    if (m->flags & IPA_METADATA_FLAGS_CN) {
        tuning.contrast = m->contrast;
        tuning.have_contrast = true;
    }
    if (m->flags & IPA_METADATA_FLAGS_ST) {
        tuning.sat = m->saturation;
        tuning.have_sat = true;
    }
    if (m->flags & IPA_METADATA_FLAGS_BF) tuning.bf=m->bf;
    if (m->flags & IPA_METADATA_FLAGS_SH) {
        tuning.sharp = m->sharpen;
        tuning.have_sharp = true;
    }
    if (!tuning.ready) return m;
    /* 仅供串行的 config_isp_and_camera 调用，调用结束即可覆盖。 */
    static esp_ipa_metadata_t adjusted;
    adjusted = *m;
    /* 每个颜色输出对应矩阵的一行，始终从最新标定矩阵计算，避免增益累乘。 */
    if ((m->flags & IPA_METADATA_FLAGS_CCM) && !tuning.value[IQ_AWB])
        for (int c=0;c<3;c++) for (int k=0;k<3;k++)
            adjusted.ccm.matrix[c][k]=tuning.base_ccm[c][k]*(150+tuning.rgb[c])/200.0f;
    if (m->flags & IPA_METADATA_FLAGS_CN)
        adjusted.contrast = iq_adjust(tuning.contrast, tuning.value[IQ_CONTRAST], 128);
    if (m->flags & IPA_METADATA_FLAGS_ST)
        adjusted.saturation = iq_adjust(tuning.sat, tuning.value[IQ_SAT], 128);
    if (m->flags & IPA_METADATA_FLAGS_BF) adjusted.bf.level=iq_bf_level(tuning.value[IQ_SHARP]);
    if (m->flags & IPA_METADATA_FLAGS_SH) adjusted.sharpen = iq_edges(tuning.value[IQ_SHARP]);
    if ((m->flags & IPA_METADATA_FLAGS_GAMMA) && iq_gamma_level(tuning.value[IQ_GAMMA])!=100) {
        int level=iq_gamma_level(tuning.value[IQ_GAMMA]);
        if (m->gamma.flags & IPA_GAMMA_FLAGS_RED) iq_gamma_channel(&adjusted.gamma.red,level);
        if (m->gamma.flags & IPA_GAMMA_FLAGS_GREEN) iq_gamma_channel(&adjusted.gamma.green,level);
        if (m->gamma.flags & IPA_GAMMA_FLAGS_BLUE) iq_gamma_channel(&adjusted.gamma.blue,level);
    }
    adjusted.flags &= ~(IPA_METADATA_FLAGS_BR | IPA_METADATA_FLAGS_HUE);
    if (!tuning.value[IQ_AWB]) adjusted.flags &= ~(IPA_METADATA_FLAGS_RG | IPA_METADATA_FLAGS_BG);
    if (tuning.value[IQ_AE] == 1) {
        adjusted.flags &= ~(IPA_METADATA_FLAGS_ET | IPA_METADATA_FLAGS_GN);
    } else if ((adjusted.flags & IPA_METADATA_FLAGS_GN) && adjusted.gain>16.0f) {
        /* 只限制 IPA 自动给出的倍数，手动增益独立直写传感器的 193 档菜单。 */
        adjusted.gain=16.0f;
    }
    return &adjusted;
}

/* 本文件嵌在官方实现的函数定义之前。切换后仍走同一个参数过滤和硬件下发入口。 */
static void config_isp_and_camera(esp_video_isp_t *isp, esp_ipa_metadata_t *metadata);

/* IPA 持有配置指针。只改未使用的槽，其余只读表始终由固件的原始配置持有。 */
typedef struct {
    esp_ipa_config_t config;
    esp_ipa_agc_config_t agc;
    uint8_t backlight;
} camera_meter_slot_t;
static camera_meter_slot_t meter_slots[2];

static int iq_gamma_write(esp_video_isp_t *isp,int level);

/* 工频单位 Hz，0 关闭防闪烁。逆光 0～4。任一项为 -1 时保留它原来的设置。
 * 更新中央权重和暗部曲线。手动快门和增益继续由用户控制。 */
esp_err_t camera_isp_meter_set(int frequency, int backlight)
{
    if ((frequency != -1 && frequency != 0 && frequency != 50 && frequency != 60) ||
        backlight < -1 || backlight > CAMERA_BACKLIGHT_MAX) return ESP_ERR_INVALID_ARG;

    esp_err_t rc = ESP_ERR_INVALID_STATE;
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp = s_esp_video_isp;
    if (!tuning.ready || !isp || !isp->ipa_pipeline) goto done;
    const esp_ipa_config_t *base = esp_ipa_pipeline_get_config("SC2336");
    const esp_ipa_config_t *live = isp->ipa_pipeline->config;
    if (!base || !base->agc || !live || !live->agc) goto done;

    camera_meter_slot_t *active = live == &meter_slots[0].config ? &meter_slots[0] :
                                 live == &meter_slots[1].config ? &meter_slots[1] : NULL;
    const int old_hz = live->agc->anti_flicker_mode == ESP_IPA_AGC_ANTI_FLICKER_NONE ? 0 : live->agc->ac_freq;
    const int old_backlight = active ? active->backlight : 0;
    if (frequency == -1) frequency = old_hz;
    if (backlight == -1) backlight = old_backlight;
    if (frequency == old_hz && backlight == old_backlight) {
        rc = ESP_OK; /* 重复 SET 不重置算法的收敛过程。 */
        goto done;
    }

    camera_meter_slot_t *next = active == &meter_slots[0] ? &meter_slots[1] : &meter_slots[0];
    next->config = *base;
    next->agc = *base->agc;
    next->config.agc = &next->agc;
    next->backlight = backlight;
    next->agc.ac_freq = frequency ? (uint8_t)frequency : base->agc->ac_freq; /* NONE 也保留合法除数。 */
    next->agc.anti_flicker_mode = frequency ? ESP_IPA_AGC_ANTI_FLICKER_PART : ESP_IPA_AGC_ANTI_FLICKER_NONE;
    if (backlight) {
        for (int i=0;i<25;i++) {
            int x=i%5,y=i/5;
            if (x>=1 && x<=3 && y>=1 && y<=3)
                next->agc.luma_weight_table[i]+=backlight*(i==12 ? 2 : 1);
        }
        next->agc.meter_mode=ESP_IPA_AGC_METER_AVERAGE;
        next->agc.luma_low+=6*backlight;
        next->agc.luma_target+=6*backlight;
        next->agc.luma_high+=6*backlight;
    }
    if (backlight!=old_backlight) {
        tuning.backlight=backlight;
        if (iq_gamma_write(isp,tuning.value[IQ_GAMMA])!=IQ_OK) goto restore_gamma;
    }

    /* 已持有 esp_video 的锁，不能再次进入上层加锁接口。官方 API 初始化失败时保持原管线。 */
    esp_ipa_metadata_t initial = {0};
    rc = esp_ipa_pipeline_set_config(isp->ipa_pipeline, &next->config, &isp->sensor, &initial);
    if (rc != ESP_OK) goto restore_gamma;
    if (tuning.value[IQ_AE] == 1) {
        /* 新模块按默认值启动。即使内部停算失败，camera_iq_filter 仍拦截所有自动曝光和增益写入。 */
        int disabled = ESP_VIDEO_ISP_PIPELINE_AGC_DISABLE;
        if (esp_ipa_pipeline_ioctl(isp->ipa_pipeline, ESP_IPA_AGC_S_STATUS, &disabled) != ESP_OK)
            ESP_LOGW("SC2336_IQ", "AGC disable failed after meter switch, manual output remains locked");
    }
    config_isp_and_camera(isp, &initial);
    goto done;
restore_gamma:
    if (backlight!=old_backlight) {
        tuning.backlight=old_backlight;
        if (iq_gamma_write(isp,tuning.value[IQ_GAMMA])!=IQ_OK) tuning.uncertain|=1u<<IQ_GAMMA;
    }
done:
    _lock_release(&s_isp_lock);
    return rc;
}

/* 同步 ioctl。参数和缓冲仅在调用期间借给驱动。 */
static int iq_ioctl(int fd, bool write, uint32_t cls, struct v4l2_ext_control *entry)
{
    struct v4l2_ext_controls group={.ctrl_class=cls,.count=1,.controls=entry};
    return ioctl(fd, write ? VIDIOC_S_EXT_CTRLS : VIDIOC_G_EXT_CTRLS, &group)==0 ? IQ_OK : IQ_BUSY;
}

/* 所有色彩控制都在 ISP 端完成。写入后检查驱动保存的值。 */
static int iq_color(esp_video_isp_t *isp, int id, int32_t value)
{
    const uint32_t cid[]={V4L2_CID_BRIGHTNESS,V4L2_CID_CONTRAST,V4L2_CID_SATURATION};
    if (id==IQ_CONTRAST) value=iq_adjust(tuning.contrast,value,128);
    if (id==IQ_SAT) value=iq_adjust(tuning.sat,value,128);
    /* Windows 使用有符号百分之一度。负角度映射到 P4 正角度，0° 与 360° 同色。 */
    if (id==IQ_HUE) value=(value/100+360)%360;
    struct v4l2_ext_control c={.id=id==IQ_HUE?V4L2_CID_HUE:cid[id],.value=value};
    if (iq_ioctl(isp->isp_fd,true,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    c.value=0;
    if (iq_ioctl(isp->isp_fd,false,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    return c.value==value ? IQ_OK : IQ_BUSY;
}

/* Gamma 100 原样恢复当前亮度对应的表。读回比较全部 48 个点，驱动会清除已应用的 flags。 */
static int iq_gamma_write(esp_video_isp_t *isp,int level)
{
    if (level<1 || level>500) return IQ_RANGE;
    level=iq_gamma_level(level);
    esp_video_isp_gamma_ext_t g={.enable=true,.flags=ESP_VIDEO_ISP_GAMMA_EXT_FLAG_RED |
        ESP_VIDEO_ISP_GAMMA_EXT_FLAG_GREEN | ESP_VIDEO_ISP_GAMMA_EXT_FLAG_BLUE};
    const esp_ipa_gamma_channel_t *src[]={&tuning.gamma.red,&tuning.gamma.green,&tuning.gamma.blue};
    esp_video_isp_gamma_point_t *dst[]={g.red_points,g.green_points,g.blue_points};
    const uint8_t *lut=iq_gamma_lut[level-1];
    for (unsigned j=0;j<3;j++) {
        for (unsigned i=0;i<ISP_GAMMA_CURVE_POINTS_NUM;i++) {
            dst[j][i].x=src[j]->x[i];
            dst[j][i].y=lut[src[j]->y[i]];
        }
    }
    struct v4l2_ext_control c={.id=V4L2_CID_USER_ESP_ISP_GAMMA_EXT,.size=sizeof(g),.p_u8=(uint8_t *)&g};
    if (iq_ioctl(isp->isp_fd,true,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    memset(&g,0,sizeof(g));
    if (iq_ioctl(isp->isp_fd,false,V4L2_CID_USER_CLASS,&c) || !g.enable) return IQ_BUSY;
    for (unsigned j=0;j<3;j++) {
        for (unsigned i=0;i<ISP_GAMMA_CURVE_POINTS_NUM;i++) {
            if (dst[j][i].x!=src[j]->x[i] || dst[j][i].y!=lut[src[j]->y[i]]) return IQ_BUSY;
        }
    }
    return IQ_OK;
}

/* 从同一份实时曲线构造 V4L2 结构，立即生效，无需等下一次增益档切换。 */
static int iq_sharp(esp_video_isp_t *isp, int32_t level)
{
    /* 仅跨越或处于柔化段时重配 BF。两段有任一失败，外层按旧值回滚整组。 */
    if (level<52 || tuning.value[IQ_SHARP]<52 || (tuning.uncertain & (1u<<IQ_SHARP))) {
        esp_video_isp_bf_t bf={.enable=true,.level=iq_bf_level(level)};
        memcpy(bf.matrix,tuning.bf.matrix,sizeof(bf.matrix));
        struct v4l2_ext_control b={.id=V4L2_CID_USER_ESP_ISP_BF,.size=sizeof(bf),.p_u8=(uint8_t *)&bf};
        if (iq_ioctl(isp->isp_fd,true,V4L2_CID_USER_CLASS,&b)) return IQ_BUSY;
        memset(&bf,0,sizeof(bf));
        if (iq_ioctl(isp->isp_fd,false,V4L2_CID_USER_CLASS,&b) || !bf.enable ||
            bf.level!=iq_bf_level(level) || memcmp(bf.matrix,tuning.bf.matrix,sizeof(bf.matrix))) return IQ_BUSY;
    }
    esp_ipa_sharpen_t p = iq_edges(level);
    esp_video_isp_sharpen_t s = {
        .enable=true, .h_thresh=p.h_thresh, .l_thresh=p.l_thresh,
        .h_coeff=p.h_coeff, .m_coeff=p.m_coeff
    };
    for (unsigned i=0;i<3;i++)
        for (unsigned j=0;j<3;j++) s.matrix[i][j]=p.matrix[i][j];
    struct v4l2_ext_control c={.id=V4L2_CID_USER_ESP_ISP_SHARPEN,.size=sizeof(s),.p_u8=(uint8_t *)&s};
    if (iq_ioctl(isp->isp_fd,true,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    memset(&s,0,sizeof(s));
    if (iq_ioctl(isp->isp_fd,false,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    if (!s.enable || s.h_coeff!=p.h_coeff || s.m_coeff!=p.m_coeff ||
        s.h_thresh!=p.h_thresh || s.l_thresh!=p.l_thresh) return IQ_BUSY;
    for (unsigned i=0;i<3;i++)
        for (unsigned j=0;j<3;j++) if (s.matrix[i][j]!=p.matrix[i][j]) return IQ_BUSY;
    return IQ_OK;
}

/* 来自本次编译的 ECO5 白点表。手动色温是按标定点估算的红蓝增益，不宣称色度准确。 */
static void iq_gains(int k, float *r, float *b)
{
    const esp_ipa_awb_ct_point_t *p=tuning.awb->ref_points;
    unsigned i=1;
    while (i+1<tuning.awb->ref_points_count && (uint32_t)k>p[i].ct) ++i;
    float f=((float)k-p[i-1].ct)/(p[i].ct-p[i-1].ct);
    *r=tuning.awb->red_gain_scale/(p[i-1].rg*(1-f)+p[i].rg*f);
    *b=tuning.awb->blue_gain_scale/(p[i-1].bg*(1-f)+p[i].bg*f);
}

/* 自动档回读最近增益在标定曲线上的近似色温，切手动时保留该点。 */
static int iq_temperature(void)
{
    float best=1000;
    int kbest=5000;
    for (int k=2600;k<=10000;k+=100) {
        float r,b;
        iq_gains(k,&r,&b);
        r-=tuning.auto_r;
        b-=tuning.auto_b;
        float dist=r*r+b*b;
        if (dist<best) {best=dist;kbest=k;}
    }
    return kbest;
}

/* 手动白平衡的三个小幅修正叠加在 CCM 输出。比较驱动缓存，另用实拍验证方向。 */
static int iq_rgb_write(esp_video_isp_t *isp, const uint8_t *rgb)
{
    esp_video_isp_ccm_t m={.enable=true};
    if (!tuning.have_ccm) {
        struct v4l2_ext_control c={.id=V4L2_CID_USER_ESP_ISP_CCM,.size=sizeof(m),.p_u8=(uint8_t *)&m};
        if (iq_ioctl(isp->isp_fd,false,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
        if (!m.enable) {
            memset(&m,0,sizeof(m));
            m.enable=true;
            for (int j=0;j<3;j++) m.matrix[j][j]=1.0f;
        }
        memcpy(tuning.base_ccm,m.matrix,sizeof(tuning.base_ccm));
        tuning.have_ccm=true;
    }
    for (int i=0;i<3;i++) for (int j=0;j<3;j++)
        m.matrix[i][j]=tuning.base_ccm[i][j]*(rgb?(150+rgb[i])/200.0f:1.0f);
    struct v4l2_ext_control c={.id=V4L2_CID_USER_ESP_ISP_CCM,.size=sizeof(m),.p_u8=(uint8_t *)&m};
    if (iq_ioctl(isp->isp_fd,true,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    esp_video_isp_ccm_t actual={0};
    c.p_u8=(uint8_t *)&actual;
    return iq_ioctl(isp->isp_fd,false,V4L2_CID_USER_CLASS,&c) || !actual.enable ||
           memcmp(m.matrix,actual.matrix,sizeof(m.matrix)) ? IQ_BUSY : IQ_OK;
}

int camera_rgb(uint8_t rgb[3],bool write)
{
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp=s_esp_video_isp;
    int ret=IQ_OK;
    if (!isp || !tuning.ready) ret=IQ_BUSY;
    else if (!write) memcpy(rgb,tuning.rgb,3);
    else if (rgb[0]>100 || rgb[1]>100 || rgb[2]>100) ret=IQ_RANGE;
    else if (!tuning.value[IQ_AWB] && iq_rgb_write(isp,rgb)) {
        iq_rgb_write(isp,tuning.rgb);
        ret=IQ_BUSY;
    } else memcpy(tuning.rgb,rgb,3);
    _lock_release(&s_isp_lock);
    return ret;
}

/* 读取板内彩色恢复值，未调整时沿用出厂饱和度。 */
uint8_t camera_last_saturation(void)
{
    _lock_acquire(&s_isp_lock);
    uint8_t level=tuning.last_saturation;
    _lock_release(&s_isp_lock);
    return level;
}

/* 持久化快照取上次非零饱和度，实时饱和度仍由 IQ_SAT 如实读回。 */
void camera_snapshot(int32_t *out,uint8_t rgb[3])
{
    _lock_acquire(&s_isp_lock);
    memcpy(out,tuning.value,sizeof(tuning.value));
    out[IQ_SAT]=tuning.last_saturation;
    memcpy(rgb,tuning.rgb,3);
    _lock_release(&s_isp_lock);
}

/* 两路增益一起提交，重启自动时立即恢复最近一组 IPA 结果。 */
static int iq_balance(esp_video_isp_t *isp, bool automatic, int k)
{
    esp_video_isp_wb_t wb={.enable=true,.red_gain=tuning.auto_r,.blue_gain=tuning.auto_b};
    if (!automatic) iq_gains(k,&wb.red_gain,&wb.blue_gain);
    struct v4l2_ext_control c={.id=V4L2_CID_USER_ESP_ISP_WB,.size=sizeof(wb),.p_u8=(uint8_t *)&wb};
    if (iq_ioctl(isp->isp_fd,true,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    float r=wb.red_gain,b=wb.blue_gain;
    memset(&wb,0,sizeof(wb));
    if (iq_ioctl(isp->isp_fd,false,V4L2_CID_USER_CLASS,&c)) return IQ_BUSY;
    return wb.enable && r==wb.red_gain && b==wb.blue_gain ? IQ_OK : IQ_BUSY;
}

/* 驱动用行数表示快门。仅走摄像头的标准控制，读回是驱动值，不代表已成像。 */
static int iq_exposure(esp_video_isp_t *isp,int tick)
{
    if (!isp->sensor_tline_ns) return IQ_BUSY;
    uint32_t rows=(tick*100000u+isp->sensor_tline_ns/2)/isp->sensor_tline_ns;
    if (rows<8 || rows>1194) return IQ_RANGE;
    struct v4l2_ext_control c={.id=V4L2_CID_EXPOSURE,.value=rows};
    if (iq_ioctl(isp->cam_fd,true,V4L2_CID_CAMERA_CLASS,&c)) return IQ_BUSY;
    c.value=0;
    if (iq_ioctl(isp->cam_fd,false,V4L2_CID_CAMERA_CLASS,&c) || c.value!=(int32_t)rows) return IQ_BUSY;
    isp->sensor.cur_exposure=REG_TO_US(rows,isp);
    isp->prev_exposure_val=rows;
    return IQ_OK;
}

/* 自动曝光按最新一次成功写入的行数回报。曝光单位为 100 微秒。 */
static int iq_ticks(esp_video_isp_t *isp)
{
    int ticks=(isp->sensor.cur_exposure+50)/100;
    return MAX(3,MIN(tuning.slow_allowed ? 665 : 331,ticks));
}

#ifndef CAMERA_ISP_TEST
#include "camera_ct.h"
#include "camera_low_light.inc"
#endif

/* SC2336 的 GAIN 单位是菜单序号。实际倍数取自同一版驱动，不能把序号当作倍数。 */
static int iq_gain_index(esp_video_isp_t *isp,int32_t *index)
{
    struct v4l2_ext_control c={.id=V4L2_CID_GAIN};
    if (iq_ioctl(isp->cam_fd,false,V4L2_CID_USER_CLASS,&c) || (unsigned)c.value>=193) return IQ_BUSY;
    *index=c.value;
    return IQ_OK;
}

static int iq_gain(esp_video_isp_t *isp,int index)
{
    if ((unsigned)index>=193) return IQ_RANGE;
    struct v4l2_ext_control c={.id=V4L2_CID_GAIN,.value=index};
    int32_t got;
    if (iq_ioctl(isp->cam_fd,true,V4L2_CID_USER_CLASS,&c) || iq_gain_index(isp,&got) || got!=index) return IQ_BUSY;
    isp->prev_gain_index=index;
    isp->sensor.cur_gain=iq_gain_milli[index]/1000.0f;
    return IQ_OK;
}

/* 调用者持有管线锁。自动和手动切换时同时决定后续写入权，禁止后台改回。 */
static int iq_apply(esp_video_isp_t *isp,iq_control_t id,int32_t v)
{
    switch (id) {
    case IQ_LIGHT: case IQ_CONTRAST: case IQ_SAT: case IQ_HUE: return iq_color(isp,id,v);
    case IQ_GAMMA: return iq_gamma_write(isp,v);
    case IQ_GAIN: return tuning.value[IQ_AE]==1 ? iq_gain(isp,v) : IQ_AUTO;
    case IQ_SHARP: return iq_sharp(isp,v);
    case IQ_WB: return tuning.value[IQ_AWB] ? IQ_AUTO : iq_balance(isp,false,v);
    case IQ_AWB: {
        int k=tuning.value[IQ_AWB] ? iq_temperature() : tuning.value[IQ_WB];
        bool was_auto=tuning.value[IQ_AWB]!=0;
        bool trim=tuning.rgb[0]!=50 || tuning.rgb[1]!=50 || tuning.rgb[2]!=50;
        if (trim && iq_rgb_write(isp,v?NULL:tuning.rgb)) return IQ_BUSY;
        int result=iq_balance(isp,v!=0,k);
        if (result!=IQ_OK && trim) iq_rgb_write(isp,was_auto?NULL:tuning.rgb);
        if (result==IQ_OK) tuning.value[IQ_WB]=k;
        return result;
    }
    case IQ_EXPOSURE: return tuning.value[IQ_AE]==1 ? iq_exposure(isp,v) : IQ_AUTO;
    case IQ_AE: {
        if (v==tuning.value[IQ_AE]) return IQ_OK;
        if (v==1 && iq_gain_index(isp,&tuning.value[IQ_GAIN])) return IQ_BUSY;
#ifndef CAMERA_ISP_TEST
        if (tuning.low_light && iq_low_light_set(isp,false)!=IQ_OK) return IQ_BUSY;
#endif
        int active=v==1 ? ESP_VIDEO_ISP_PIPELINE_AGC_DISABLE : ESP_VIDEO_ISP_PIPELINE_AGC_ENABLE;
        if (esp_ipa_pipeline_ioctl(isp->ipa_pipeline,ESP_IPA_AGC_S_STATUS,&active)!=ESP_OK) return IQ_BUSY;
        if (v==1) tuning.value[IQ_EXPOSURE]=iq_ticks(isp);
        return IQ_OK;
    }
    default:return IQ_SELECTOR;
    }
}

/* 直接复用 esp_ipa 从本工程 JSON 生成的表。仅当算法还没有反馈时使用首个节点。 */
static bool iq_profile(void)
{
    const esp_ipa_config_t *cfg=esp_ipa_pipeline_get_config("SC2336");
    if (!cfg || !cfg->awb || !cfg->aen || !cfg->acc ||
        !cfg->aen->sharpen_table || !cfg->aen->sharpen_table_size ||
        !cfg->aen->con_table || !cfg->aen->con_table_size ||
        !cfg->acc->sat_table || !cfg->acc->sat_table_size) return false;
    if (!cfg->adn || !cfg->adn->bf_table || !cfg->adn->bf_table_size) return false;
    if (!tuning.bf.level) tuning.bf=cfg->adn->bf_table[0].bf;
    if (tuning.bf.level<2 || tuning.bf.level>20) return false;
    tuning.awb=cfg->awb;
    const esp_ipa_awb_ct_point_t *p=cfg->awb->ref_points;
    unsigned n=cfg->awb->ref_points_count;
    if (!p || n<2 || p[0].ct>2600 || p[n-1].ct<10000) return false;
    for (unsigned i=0;i<n;i++) {
        if ((i && p[i].ct<=p[i-1].ct) || p[i].rg<=0 || p[i].bg<=0 ||
            cfg->awb->red_gain_scale<=0 || cfg->awb->blue_gain_scale<=0 ||
            cfg->awb->red_gain_scale/p[i].rg>=16 || cfg->awb->blue_gain_scale/p[i].bg>=16) return false;
    }
    for (unsigned i=0;i<cfg->aen->sharpen_table_size;i++) {
        const esp_ipa_sharpen_t *s=&cfg->aen->sharpen_table[i].sharpen;
        if (s->h_coeff<0 || s->h_coeff>255.0f/32 || s->m_coeff<0 ||
            s->m_coeff>255.0f/32 || s->l_thresh>s->h_thresh) return false;
    }
    if (!tuning.have_sharp) tuning.sharp=cfg->aen->sharpen_table[0].sharpen;
    if (!tuning.have_contrast) tuning.contrast=cfg->aen->con_table[0].contrast;
    if (!tuning.have_sat) tuning.sat=cfg->acc->sat_table[0].saturation;
    if (!cfg->aen->gamma || !cfg->aen->gamma->gamma_table || !cfg->aen->gamma->gamma_table_size) return false;
    const esp_ipa_gamma_t *base=&cfg->aen->gamma->gamma_table[0].gamma;
    if (!(tuning.gamma.flags & IPA_GAMMA_FLAGS_RED)) tuning.gamma.red=base->red;
    if (!(tuning.gamma.flags & IPA_GAMMA_FLAGS_GREEN)) tuning.gamma.green=base->green;
    if (!(tuning.gamma.flags & IPA_GAMMA_FLAGS_BLUE)) tuning.gamma.blue=base->blue;
    float r,b;
    iq_gains(IQ_DEFAULT_WB_K,&r,&b);
    if (tuning.auto_r<=0) tuning.auto_r=r;
    if (tuning.auto_b<=0) tuning.auto_b=b;
    return true;
}

/* USB 注册前检查行时和配置。初始化失败时不向主机公布不可用的控制。 */
bool camera_iq_start(void)
{
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp=s_esp_video_isp;
    bool ok=isp && isp->sensor_tline_ns==27777 && isp->sensor_attr.exposure && isp->sensor_attr.gain && iq_profile();
    for (int i=IQ_LIGHT;ok && i<=IQ_SHARP;i++) {
        ok=iq_apply(isp,(iq_control_t)i,tuning.value[i])==IQ_OK;
        if (!ok) ESP_LOGE("SC2336_IQ","startup control=%d failed",i);
    }
    if (ok) ok=iq_color(isp,IQ_HUE,0)==IQ_OK && iq_gamma_write(isp,100)==IQ_OK;
    if (ok && !IQ_DEFAULT_AWB) {
        ok=iq_balance(isp,false,IQ_DEFAULT_WB_K)==IQ_OK;
        if (ok) tuning.value[IQ_AWB]=0;
    }
    if (ok && IQ_DEFAULT_AE_MODE==1) {
        ok=iq_apply(isp,IQ_AE,1)==IQ_OK && iq_exposure(isp,IQ_DEFAULT_EXPOSURE)==IQ_OK;
        if (ok) {
            tuning.value[IQ_AE]=1;
            tuning.value[IQ_EXPOSURE]=IQ_DEFAULT_EXPOSURE;
        }
    }
    tuning.ready=ok;
    _lock_release(&s_isp_lock);
    return ok;
}

/* 一次增益 SET 在 ISP 锁内冻结当前快门，再写传感器。失败先回写旧档再恢复自动。 */
static int iq_take_gain(esp_video_isp_t *isp, int32_t value)
{
    int rc=iq_apply(isp,IQ_AE,1);
    if (rc) return rc;
    tuning.value[IQ_AE]=1;
    rc=iq_gain(isp,value);
    if (rc==IQ_OK) {
        tuning.value[IQ_GAIN]=value;
        tuning.uncertain&=~(1u<<IQ_GAIN);
    } else {
        if (iq_gain(isp,tuning.value[IQ_GAIN])!=IQ_OK) tuning.uncertain|=1u<<IQ_GAIN;
        if (iq_apply(isp,IQ_AE,8)==IQ_OK) {
            tuning.value[IQ_AE]=8;
            return rc;
        }
    }
#ifndef CAMERA_ISP_TEST
    camera_uvc_mode_notify(true,false);
#endif
    return rc;
}

#ifndef CAMERA_ISP_TEST
/* 锁内使用和 GET_CUR 同源的已提交值，切回手动时不会在撤销通知之后再投递旧值。 */
static void iq_publish_auto(esp_video_isp_t *isp, bool ae, bool awb)
{
    if (ae && tuning.value[IQ_AE]!=1) {
        int32_t gain;
        if (!(tuning.uncertain & (1u<<IQ_EXPOSURE)))
            camera_uvc_auto_value_notify(1,4,iq_ticks(isp));
        if (iq_gain_index(isp,&gain)==IQ_OK) camera_uvc_auto_value_notify(3,4,gain);
    }
    if (awb && tuning.value[IQ_AWB] && !(tuning.uncertain & (1u<<IQ_WB)))
        camera_uvc_auto_value_notify(3,10,iq_temperature());
}

/* 自动项由低优先级任务补报。端点合并等值事件，未启用或初始化失败时不发送。 */
void camera_iq_feedback(void)
{
    _lock_acquire(&s_isp_lock);
    if (s_esp_video_isp && tuning.ready) iq_publish_auto(s_esp_video_isp,true,true);
    _lock_release(&s_isp_lock);
}
#endif

/* TinyUSB 任务只在控制请求时进入。控制写失败不更新已提交值。 */
int camera_iq_access(iq_control_t id, bool write, int32_t *value)
{
    if ((unsigned)id>=IQ_COUNT || !value) return IQ_SELECTOR;
    _lock_acquire(&s_isp_lock);
    esp_video_isp_t *isp=s_esp_video_isp;
    int rc=IQ_BUSY;
    if (isp && tuning.ready) {
#ifndef CAMERA_ISP_TEST
        const int previous_ae=tuning.value[IQ_AE];
        bool restore_light=write && tuning.low_light && (id==IQ_AE || id==IQ_GAIN);
#endif
        if (write && id==IQ_GAIN && tuning.value[IQ_AE]!=1) {
            rc=iq_take_gain(isp,*value);
        } else if (write) {
            rc=iq_apply(isp,id,*value);
            if (rc==IQ_OK) {
#ifndef CAMERA_ISP_TEST
                bool switched=tuning.value[id]!=*value && (id==IQ_AE || id==IQ_AWB);
#endif
                tuning.value[id]=*value;
                if (id==IQ_SAT && *value>0) tuning.last_saturation=(uint8_t)*value;
                tuning.uncertain &= ~(1u<<id);
#ifndef CAMERA_ISP_TEST
                if (switched) {
                    bool enabled=id==IQ_AE ? *value!=1 : *value!=0;
                    camera_uvc_mode_notify(id==IQ_AE,enabled);
                    if (enabled) iq_publish_auto(isp,id==IQ_AE,id==IQ_AWB);
                }
#endif
            } else if (rc==IQ_BUSY && id!=IQ_AE) {
                /* SET 可能已进入驱动而 GET 失败。只尝试恢复一次，原请求仍返回失败。 */
                tuning.uncertain |= 1u<<id;
                int restored=iq_apply(isp,id,tuning.value[id]);
                if (restored==IQ_OK) tuning.uncertain &= ~(1u<<id);
                else tuning.uncertain |= 1u<<id;
            }
        } else {
            *value=tuning.value[id];
            if (id==IQ_EXPOSURE && tuning.value[IQ_AE]!=1) *value=iq_ticks(isp);
            if (id==IQ_WB && tuning.value[IQ_AWB]) *value=iq_temperature();
            rc=(tuning.uncertain & (1u<<id)) ? IQ_BUSY : IQ_OK;
            if (id==IQ_GAIN && tuning.value[IQ_AE]!=1) rc=iq_gain_index(isp,value);
        }
#ifndef CAMERA_ISP_TEST
        /* 低照度已退出但后续接管失败，回到自动时一并恢复权限。恢复失败上报实际状态。 */
        if (rc!=IQ_OK && restore_light && !tuning.low_light && tuning.value[IQ_AE]==previous_ae &&
            iq_low_light_set(isp,true)!=IQ_OK)
            camera_uvc_ct_notify(CT_PRIORITY,0,0);
#endif
    }
    _lock_release(&s_isp_lock);
    if (write) ESP_LOGI("SC2336_IQ","id=%u value=%ld rc=%d",id,(long)*value,rc);
    return rc;
}
