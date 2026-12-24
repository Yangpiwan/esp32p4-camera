/**
 * @file  camera_xu.c
 * @brief 处理电脑查询温度、电压、保存状态，以及微调颜色和恢复默认设置等请求。
 *
 * 【新人导读】UVC 是 USB 摄像头协议。标准属性页没有的功能，专用软件可通过
 * 扩展单元（XU）访问。软件用唯一标识符（GUID）找到扩展单元，再用编号指定功能。
 * camera_iq.c 将编号为 4 的功能组交给这里。先检查请求长度，再执行读写。
 * 温度和供电信息取自后台采样结果。微调红绿蓝和恢复默认设置则交给板内接口 sc2336_p4.c。
 */
#include "camera_iq.h"
#include "sc2336_p4.h"
#include "sc2336_vc_status.h"
#include <string.h>

/* XU 选择器编号：1=温度 2=电压 3=RGB 微调 4=恢复默认 5=存储状态 6=电流 7=通知计数 8=最后非零饱和度 */
enum { TEMP=1, VOLTAGE, RGB_TRIM, RESET_IQ, STORAGE, CURRENT, NOTIFY_COUNTS, LAST_SATURATION };
/* UVC 请求码（与 camera_iq.c 相同的约定） */
enum { SET_CUR=1, GET_CUR=0x81, GET_MIN, GET_MAX, GET_RES, GET_LEN, GET_INFO, GET_DEF };
/* 每个选择器的载荷字节数（下标=选择器号；0 号不用）：温度/电压/电流/存储/通知 4 字节，RGB 3 字节，复位/饱和度 1 字节 */
static const uint8_t sizes[] = {0,4,4,3,1,4,4,4,1};

/**
 * @brief 在接收或回复数据之前，检查功能编号、读写命令和字节数。
 * 例如调颜色必须同时提供红、绿、蓝三个值。少给一项就要拒绝，避免读到缓冲区外的数据。
 * @param s   功能编号，从 1 到 8。
 * @param req SET_CUR 写当前值，GET 系列读数据或查询规格。
 * @param len 电脑声明的字节数。查长度固定用 2 字节，查权限固定用 1 字节。
 * @return IQ_OK 可以继续。编号不存在返回 IQ_SELECTOR，命令或长度错误返回 IQ_BAD_REQUEST。
 */
int camera_xu_length(uint8_t s, uint8_t req, uint16_t len)
{
    if (!s || s>=sizeof(sizes)) return IQ_SELECTOR;
    /* 只有 RGB_TRIM 和 RESET_IQ 允许 SET；其余只读 */
    if (req==SET_CUR ? (s!=RGB_TRIM && s!=RESET_IQ) : (req<GET_CUR || req>GET_DEF))
        return IQ_BAD_REQUEST;
    return len==(req==GET_LEN ? 2 : req==GET_INFO ? 1 : sizes[s]) ? IQ_OK : IQ_BAD_REQUEST;
}

/**
 * @brief 把指定信息填进 4 字节的 USB 答复。
 * 测量项前两字节是数值，后两字节是状态。温度单位为 0.1°C，电压为毫伏，电流为毫安。
 * 先检查状态再用数值。例如只接了电压通道，电流位置的 0 就不能当成实测 0 毫安。
 * 保存状态和通知计数各自有独立格式，不能用上面的测量格式拆解。
 * @param s    温度、电压、电流、保存状态或通知计数的编号。
 * @param data 由 USB 组件提供的 4 字节输出区。P4 按低字节在前的顺序复制数据。
 * @return IQ_OK 表示答复已填好。测量失败也会返回答复，原因写在状态字段里。
 */
static int telemetry(uint8_t s, uint8_t *data)
{
    uint32_t word=0;
    if (s==TEMP) {
        sc2336_temperature_t t={0};
        sc2336_result_t rc=sc2336_p4_temperature(&t);
        if (rc==SC2336_BUSY) t.state=SC2336_TEMP_STARTING; /* 设备暂不接受实时查询，用“准备中”提示电脑稍后重读 */
        else if (rc!=SC2336_OK) t.state=SC2336_TEMP_ERROR;
        word=((uint32_t)t.state<<16)|(uint16_t)t.tenths_c;
    } else if (s==STORAGE) {
        word=sc2336_p4_profile_flags(); /* 参数保存状态，按 camera_profile.h 的 PROFILE_* 逐位判断 */
    } else if (s==NOTIFY_COUNTS) {
        /* 两个小端 uint16_t，依次为白平衡和曝光通知的成功次数。只读，不清零。 */
        word=camera_uvc_status_counts();
    } else {
        sc2336_power_t p={0};
        /* 序号 0 读最近的实时样本。缺检测板或样本过期时，也要把状态传给电脑。 */
        sc2336_result_t rc=sc2336_p4_power(0,&p);
        if (rc==SC2336_BUSY) p.state=SC2336_POWER_STARTING;
        else if (rc!=SC2336_OK) p.state=SC2336_POWER_ADC_ERROR;
        word=((uint32_t)p.state<<16)|(s==VOLTAGE ? p.mv : p.ma);
    }
    memcpy(data,&word,4);
    return IQ_OK;
}

/**
 * @brief 长度通过 camera_xu_length() 检查后，执行一次扩展功能请求。
 * 写操作只有两种。一次写入红、绿、蓝三个微调值，或者写 1 恢复整组图像默认值。
 * 读取时先分清电脑想知道的是字节数、读写权限、当前值，还是最大值和步长等规格。
 * @param s    扩展功能编号。
 * @param req  电脑发来的命令。
 * @param data 写命令的输入或读命令的输出，长度已经按该功能检查。
 * @return IQ_OK 表示处理成功。模式冲突返回 IQ_AUTO，取值不合法返回 IQ_RANGE，
 *         其他板内写入失败统一向电脑报告 IQ_BUSY。
 */
int camera_xu_request(uint8_t s, uint8_t req, uint8_t *data)
{
    if (req==SET_CUR) {
        sc2336_result_t rc;
        if (s==RESET_IQ) {
            if (*data!=1) return IQ_RANGE;
            rc=sc2336_p4_restore(); /* 按顺序逐项恢复。中途失败时，已经改好的项仍然生效。 */
        } else if (s==RGB_TRIM) {
            sc2336_rgb_t rgb={data[0],data[1],data[2]};
            rc=sc2336_p4_set_rgb(&rgb); /* 自动白平衡开启时只允许三项都写 50，清除旧微调。 */
        } else return IQ_BAD_REQUEST;
        return rc==SC2336_OK ? IQ_OK : rc==SC2336_AUTO ? IQ_AUTO : rc==SC2336_RANGE ? IQ_RANGE : IQ_BUSY;
    }
    /* 恢复默认是一次性命令，读当前值应返回 0。查询长度和权限另有字节数，不能按控件大小清空。 */
    if (req!=GET_LEN && req!=GET_INFO) memset(data,0,sizes[s]);
    if (req==GET_LEN) { data[0]=sizes[s]; data[1]=0; }
    else if (req==GET_INFO) data[0]=(s==RGB_TRIM || s==RESET_IQ) ? 3 : 1; /* 3=可读可写，1=只读 */
    else if (req==GET_CUR) {
        /* 即使正在显示黑白图，也可查出下次切回彩色时使用的饱和度。 */
        if (s==LAST_SATURATION) { data[0]=camera_last_saturation(); return IQ_OK; }
        if (s==RGB_TRIM) return camera_rgb(data,false);
        if (s!=RESET_IQ) return telemetry(s,data);
    } else if (s==LAST_SATURATION) {
        data[0]=req==GET_MAX ? 255 : req==GET_DEF ? IQ_DEFAULT_SATURATION : 1;
    } else if (s==RGB_TRIM) {
        /* RGB 微调三通道同值应答：最大 100、默认 50（中性）、步长 1 */
        memset(data,req==GET_MAX ? 100 : req==GET_DEF ? 50 : req==GET_RES ? 1 : 0,3);
    } else if (req==GET_MAX) {
        memset(data,s==RESET_IQ ? 1 : 255,sizes[s]);
    } else if (req==GET_RES) {
        data[0]=1;
        if (s==NOTIFY_COUNTS) data[2]=1; /* 通知计数是两个 uint16，步长要标到高位字段 */
    }
    return IQ_OK;
}
