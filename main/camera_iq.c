/**
 * @file  camera_iq.c
 * @brief 识别电脑发来的画质设置，检查参数后交给相机驱动执行。
 *
 * 【新人导读】
 * 电脑使用 USB 视频设备协议（UVC）来查询和修改相机的设置。这个文件处理控制请求，
 * 图像本身的采集和传输分别在 camera_service.c 和 camera_uvc.c 中完成。
 *
 * 以修改亮度为例，先看下面的 spec[IQ_LIGHT]。3 表示图像处理单元，0x02 表示亮度。
 * 1. iq_length() 核对参数编号和操作方式。写亮度需要 2 字节，少一个或多一个都拒绝。
 * 2. iq_request() 解析数值，确认亮度在 -128 到 127 之间，再申请修改权限。
 * 3. camera_iq_access() 调用图像处理器的驱动。成功后才通知保存任务有改动。
 *
 * 其他控制也从 iq_request() 进入。取景和低照补偿交给 camera_uvc.c，
 * 温度和三色微调等自定义功能交给 camera_xu.c。曝光时间和曝光模式仍查本文件的表。
 */
#include "camera_iq.h"
#ifdef SC2336_NATIVE_UVC
#include "camera_ct.h"
#endif
#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "camera_profile.h"
#endif
/* 成功处理过读取清晰度的请求就置位，供 J15 维护任务检查控制通路。它不能证明电脑已经收到视频。 */
atomic_bool j15_read_sharp;
/* UVC 请求码：SET_CUR=1 写当前值；0x81~0x87 依次读当前/最小/最大/步长/长度/能力/默认。 */
enum { SET_CUR=1, GET_CUR=0x81, GET_MIN, GET_MAX, GET_RES, GET_LEN, GET_INFO, GET_DEF };

/**
 * @brief 一行定义一项可调参数。电脑按两个编号找到它，再按这一行的规则读写。
 */
typedef struct {
    uint8_t entity, selector, bytes; /* 功能组编号、组内编号、传输当前值时占用的字节数。 */
    int32_t min, max, step, initial; /* 最小值、最大值、调整步长、出厂值。曝光模式的 step 另有含义。 */
} iq_spec_t;

/* 表下标取自 camera_iq.h 的 iq_control_t。PU 是图像处理单元（3），CT 是相机终端（1）。
 * 相同编号在不同组代表不同项目。例如 0x04 在 CT 是曝光时间，在 PU 是增益。 */
static const iq_spec_t spec[IQ_COUNT] = {
    [IQ_LIGHT]    = {3, 0x02, 2, -128,127,   1, IQ_DEFAULT_BRIGHTNESS},  /* PU 亮度：2 字节有符号 */
    [IQ_CONTRAST] = {3, 0x03, 2,   0, 255,   1, IQ_DEFAULT_CONTRAST},    /* 对比度调节画面明暗反差。 */
    [IQ_SAT]      = {3, 0x07, 2,   0, 255,   1, IQ_DEFAULT_SATURATION},  /* PU 饱和度（0=黑白） */
    [IQ_SHARP]    = {3, 0x08, 2,   0, 255,   1, IQ_DEFAULT_SHARPNESS},   /* 清晰度 52 保留场景原有的边缘增强强度。 */
    [IQ_WB]       = {3, 0x0a, 2,2600,10000, 100, IQ_DEFAULT_WB_K},       /* PU 白平衡色温：K，步长 100 */
    [IQ_AWB]      = {3, 0x0b, 1,   0,   1,   1, IQ_DEFAULT_AWB},         /* 自动白平衡开关。0 表示手动选色温，1 交给相机自动调节。 */
    [IQ_EXPOSURE] = {1, 0x04, 4,   3, 331,   1, IQ_DEFAULT_EXPOSURE},    /* 手动曝光时间，每单位 100 微秒。100 代表 10 毫秒。 */
    [IQ_AE]       = {1, 0x02, 1,   1,   8,   9, IQ_DEFAULT_AE_MODE},     /* 曝光模式只接受 1（手动）和 8（自动）。9 是两种模式按位合并的结果。 */
    /* 色调用角度表示，伽马调整画面亮度曲线，增益控制传感器信号放大程度。 */
    [IQ_HUE]      = {3, 0x06, 2,-18000,18000,100,0},   /* 每单位 0.01°，最小步长为 100 单位，即 1°。 */
    [IQ_GAMMA]    = {3, 0x09, 2, 1, 500, 1, 100},      /* 伽马基准 100。逆光和低照补偿还会额外提亮。 */
    [IQ_GAIN]     = {3, 0x04, 2, 0, 192, 1, 0}         /* SC2336 有 193 个增益档，档位 0 对应 1 倍。 */
};

/* 工频和逆光合在一个字节里，便于一次读到同一组设置。其他任务也会读，所以用原子变量。
 * 低 2 位用 0、1、2 表示关闭防闪烁、50 Hz、60 Hz。高 6 位记录逆光补偿档位 0～4。 */
static atomic_uint meter = CAMERA_METER_DEFAULT;
/**
 * @brief 返回上次成功应用的组合值，方便只改其中一项时保留另一项。
 */
uint8_t camera_meter_read(void) { return (uint8_t)atomic_load(&meter); }
/**
 * @brief 修改灯光防闪烁频率和逆光补偿，供开机恢复和在线调节共用。
 * @param encoded 低 2 位为工频编号，高 6 位为逆光档位。例如 9 代表 50 Hz、逆光 2 档。
 * @return 值没变或成功应用返回 IQ_OK。编码错误返回 IQ_RANGE，设备不支持或更新失败返回 IQ_BUSY。
 */
int camera_meter_apply(uint8_t encoded)
{
    if ((encoded >> 2)>CAMERA_BACKLIGHT_MAX || (encoded & 3)==3) return IQ_RANGE;
    /* 只要数值没变就沿用原配置，避免自动曝光重新调节，造成画面忽明忽暗。 */
    if (camera_meter_read()==encoded) return IQ_OK;
#ifdef SC2336_NATIVE_UVC
    extern int camera_isp_meter_set(int frequency, int backlight);
    const int hz[] = {0,50,60}; /* 协议传来的是编号，驱动需要的是实际频率。 */
    if (camera_isp_meter_set(hz[encoded & 3],encoded >> 2)!=0) return IQ_BUSY;
#else
    return IQ_BUSY;
#endif
    /* 到这里驱动已经接受配置。前面任何一步失败都会保留原读数。 */
    atomic_store(&meter,encoded);
    return IQ_OK;
}

/* 工频/逆光的两行扩展规格（下标 IQ_COUNT、IQ_COUNT+1）：
 * [0]=逆光档（PU selector 1）0~4 步长 1；[1]=工频（PU selector 5）0~2 步长 1。 */
static const iq_spec_t metering[2]={
    {3,1,2,0,CAMERA_BACKLIGHT_MAX,1,0}, {3,5,1,0,2,1,CAMERA_METER_DEFAULT}
};
/**
 * @brief 按 lookup() 已核实的内部编号取参数表。前 11 项在 spec[]，逆光和工频在 metering[]。
 * @param i 只能传 0 到 IQ_COUNT+1，不可传查找失败的 -1。
 * @return 指向只读表中对应行的指针。
 */
static const iq_spec_t *control_spec(int i)
{
    return i<IQ_COUNT ? &spec[i] : &metering[i-IQ_COUNT];
}

/**
 * @brief 开机恢复时按内部编号 i 查询出厂值。i 须在 0 到 IQ_COUNT-1 之间。
 */
int32_t camera_iq_default(int i) {return spec[i].initial;}
/**
 * @brief 开机恢复和电脑写入共用这套检查。参数 i 和数值 v 均合法才返回 true。
 * 例如色温每步 100 K，5700 有效，5750 无效。曝光模式单独判断，只认 1 或 8。
 */
bool camera_iq_valid(int i,int32_t v)
{
    if (i<0 || i>=IQ_COUNT || v<spec[i].min || v>spec[i].max) return false;
    return i==IQ_AE ? (v==1 || v==8) : (v-spec[i].min)%spec[i].step==0;
}

/* 用功能组 e 和组内编号 s 逐行匹配，找到就返回内部编号。普通表查完再看逆光和工频。
 * 返回 -1 表示没有这一项。此时调用方要拒绝请求，不能拿 -1 当表下标。 */
static int lookup(uint8_t e, uint8_t s)
{
    for (int i=0; i<IQ_COUNT; i++) if (spec[i].entity==e && spec[i].selector==s) return i;
    if (e==3 && s==1) return IQ_COUNT;
    if (e==3 && s==5) return IQ_COUNT+1;
    return -1;
}

/**
 * @brief 在 USB 接收数据前确认该操作需要多少字节，防止读写超出缓冲区。
 * @param e 功能组编号。1 是相机终端，3 是图像处理单元，4 是厂商扩展功能。
 * @param s 组内项目编号。
 * @param request 写入或查询的操作码。
 * @param length 电脑声明的传输字节数。
 * @return IQ_OK 表示格式正确。未知组、未知项目、操作或长度错误分别返回对应错误码。
 */
int iq_length(uint8_t e, uint8_t s, uint8_t request, uint16_t length)
{
#ifdef SC2336_NATIVE_UVC
    if (camera_ct_handles(e,s)) return camera_ct_length(s,request,length);
    if (e==4) return camera_xu_length(s,request,length);
#endif
    int i=lookup(e,s);
    if (i<0) return (e==1 || e==3) ? IQ_SELECTOR : IQ_ENTITY;
    if (request!=SET_CUR && (request<GET_CUR || request>GET_DEF)) return IQ_BAD_REQUEST;
    /* 查询能力（GET_INFO）只回 1 字节，查询长度（GET_LEN）回 2 字节。读写值才看该项的宽度。 */
    int bytes=request==GET_INFO ? 1 : request==GET_LEN ? 2 : control_spec(i)->bytes;
    return length==bytes ? IQ_OK : IQ_BAD_REQUEST;
}

/**
 * @brief 处理一次电脑发来的参数读写请求。
 * 读参数时，范围和默认值可以直接查表。查询当前值时，还要看自动调节是否在工作。
 * 写参数时，先核对数值和模式，再调用驱动。修改权限拿不到时，直接返回忙。
 * @param e 功能组编号。
 * @param s 组内项目编号。
 * @param request SET_CUR 写入当前值，GET 系列查询参数或规格。
 * @param length 本次有效数据的字节数，进入函数后先检查。
 * @param data USB 驱动提供的缓冲。写请求从这里取值，读请求把结果填回这里。
 * @return IQ_OK 表示请求已处理。其他值表示失败，具体含义见 camera_iq.h。
 */
int iq_request(uint8_t e, uint8_t s, uint8_t request, uint16_t length, uint8_t *data)
{
    int err=iq_length(e,s,request,length);
    if (err) return err;
    if (!data) return IQ_BAD_REQUEST;
#ifdef SC2336_NATIVE_UVC
    if (camera_ct_handles(e,s)) return camera_ct_request(s,request,data);
    if (e==4) return camera_xu_request(s,request,data);
#endif
    int id=lookup(e,s);
    const iq_spec_t *item=control_spec(id);
    int32_t v=0; /* 写请求时存放解析出的数，读请求时存放准备返回的数。 */
    switch (request) {
    case SET_CUR: {
        /* USB 先传低字节，每读一个字节就左移相应位数。亮度和色调允许负数，按有符号 16 位还原。 */
        uint32_t u=0;
        for (int j=0; j<length; ++j) u |= (uint32_t)data[j] << (8*j);
        v=(id==IQ_LIGHT || id==IQ_HUE) ? (int16_t)u : (int32_t)u;
        if (id>=IQ_COUNT) {
            /* 逆光和工频共用一个设置，修改时先读取旧值，避免同时清掉另一项。 */
            if (v<item->min || v>item->max) return IQ_RANGE;
#ifdef ESP_PLATFORM
            if (!profile_begin_edit()) return IQ_BUSY;
#endif
            uint8_t old=camera_meter_read();
            /* s==1 改逆光(高 6 位)；s==5 改工频(低 2 位) */
            uint8_t next=s==1 ? (old&3)|((unsigned)v<<2) : (old&~3u)|(unsigned)v;
            err=camera_meter_apply(next);
#ifdef ESP_PLATFORM
            /* 成功且确有变化才通知任务稍后保存。无论结果如何都要结束本次编辑。 */
            profile_end_edit(err==IQ_OK && old!=next);
#endif
            return err;
        }
        if (!camera_iq_valid(id,v)) return IQ_RANGE;
        /* 自动曝光（AE）会自己选快门，自动白平衡（AWB）会自己调整红蓝增益。对应模式切到手动才接受指定值。 */
        if (id==IQ_EXPOSURE || id==IQ_WB) {
            int32_t mode;
            err=camera_iq_access(id==IQ_WB ? IQ_AWB : IQ_AE,false,&mode);
            if (err) return err;
            if (id==IQ_WB ? mode!=0 : mode!=1) return IQ_AUTO;
        }
#ifdef ESP_PLATFORM
        /* 与升级等操作互斥。拿到修改权限后，每条退出路径都要调用 profile_end_edit()。 */
        if (!profile_begin_edit()) return IQ_BUSY;
#endif
        /* Windows 恢复默认时可能单独写增益 0。自动曝光下只确认这条请求，避免误关自动调节。
         * 要固定在最低档，先切手动曝光再写 0。自动时写非零档则由 camera_iq_access() 尝试转为手动。 */
        if (id==IQ_GAIN && v==0) {
            int32_t mode;
            err=camera_iq_access(IQ_AE,false,&mode);
            if (err || mode!=1) {
#ifdef ESP_PLATFORM
                profile_end_edit(false);
#endif
                return err;
            }
        }
        err=camera_iq_access((iq_control_t)id,true,&v);
#ifdef ESP_PLATFORM
        /* 写成功后由保存任务合并处理。返回成功时，闪存可能还没写完。 */
        profile_end_edit(err==IQ_OK);
#endif
        return err;
    }
    case GET_CUR:
        if (id>=IQ_COUNT) {
            uint8_t live=camera_meter_read();
            v=s==1 ? live>>2 : live&3;
            break;
        }
        err=camera_iq_access((iq_control_t)id,false,&v);
        if (err) return err;
        if (id==IQ_SHARP) atomic_store(&j15_read_sharp,true); /* 记录"主机读过锐度"供健康字使用 */
        break;
    case GET_MIN: v=item->min;break;
    case GET_MAX:
        v=item->max;
#ifdef SC2336_NATIVE_UVC
        /* 只有自动曝光且开启低照补偿时，才向电脑报告 665（66.5 毫秒）。手动写入上限始终是 331。
         * 读取模式或补偿状态失败时保留表中的常规上限。 */
        if (id==IQ_EXPOSURE) {
            int32_t enabled;
            int32_t mode=1;
            if (camera_low_light(false,&enabled)==IQ_OK && enabled &&
                camera_iq_access(IQ_AE,false,&mode)==IQ_OK && mode!=1) v=665;
        }
#endif
        break;
    case GET_RES: v=item->step;break;
    case GET_DEF: v=item->initial;break;
    case GET_LEN: v=item->bytes;break;
    case GET_INFO:
        v=id==IQ_AE ? 11 : 3; /* 最低两位分别允许读和写。曝光模式还支持自动上报变化，所以再加 8。 */
        if (id==IQ_EXPOSURE || id==IQ_GAIN || id==IQ_WB) {
            int32_t mode;
            err=camera_iq_access(id==IQ_WB ? IQ_AWB : IQ_AE,false,&mode);
            if (err) return err;
            v|=8; /* 允许通过 USB 状态通知报告自动调节后的值。 */
            /* 加 4 提醒电脑当前由自动模式接管。增益保留可写，让用户有机会直接指定档位。 */
            if (id==IQ_WB ? mode!=0 : id==IQ_EXPOSURE && mode!=1) v|=4;
        }
        break;
    default:return IQ_BAD_REQUEST;
    }
    /* 把要返回的值拆成 length 个字节，最低的字节放在最前面。 */
    for (int j=0; j<length; ++j) data[j]=(uint8_t)((uint32_t)v >> (j*8));
    return IQ_OK;
}
