/**
 * @file  camera_iq.h
 * @brief 声明电脑调节相机画质时用到的控制接口和返回码。
 *
 * 【新人导读】
 * 以调亮画面为例。电脑按 USB 视频设备协议（UVC）发来“处理单元、亮度、写入、新值”。
 * camera_iq.c 先用 iq_length() 检查项目和字节数，再由 iq_request() 把数据还原成数值。
 * camera_isp_controls.inc 中的 camera_iq_access() 负责访问图像处理器（ISP）或传感器。
 * 亮度设置成功后，camera_profile.c 会等用户停下操作再合并保存。修改生效和存盘完成是两回事。
 * 电脑发出 CLAR 命令时，camera_keys.c 调用 camera_clarity_toggle() 切换临时增强。手调清晰度可退出增强。
 * 缩放等取景操作另见 camera_uvc.c，温度查询等扩展操作另见 camera_xu.c。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "camera_iq_defaults.h"

/**
 * @brief 11 项画质参数的内部编号。用编号直接查 camera_iq.c 中的 spec[] 表。
 * 前四项是亮度、对比度、饱和度和清晰度。WB 表示白平衡色温，AWB 是它的自动开关。
 * EXPOSURE 是曝光时间，AE 选择自动或手动。最后三项是色调、伽马和增益。
 * IQ_COUNT 只记录项目数量，不能用它读写画质参数。
 */
typedef enum {
    IQ_LIGHT, IQ_CONTRAST, IQ_SAT, IQ_SHARP, IQ_WB, IQ_AWB, IQ_EXPOSURE, IQ_AE, IQ_HUE, IQ_GAMMA, IQ_GAIN, IQ_COUNT
} iq_control_t;

/* 电脑发来请求后，用返回码区分“已处理”和“为什么没处理”。
 * IQ_OK 表示这次请求成功。IQ_BUSY 可能是设备未就绪、正在升级或驱动读写失败。
 * IQ_AUTO 表示自动模式正在控制该项。IQ_RANGE 表示值超出范围或不符合步长。
 * IQ_ENTITY 表示找不到这组功能，IQ_SELECTOR 表示组内没有这一项。
 * IQ_BAD_REQUEST 表示请求方式、数据长度或缓冲有问题。 */
enum { IQ_OK=0, IQ_BUSY=1, IQ_AUTO=2, IQ_RANGE=4, IQ_ENTITY=5, IQ_SELECTOR=6, IQ_BAD_REQUEST=7 };

/* 工频用于减少灯光造成的闪烁，逆光补偿用于提亮偏暗的主体。两项合在一个字节里，单独存档。 */
#ifndef CAMERA_DEFAULT_HZ
#define CAMERA_DEFAULT_HZ 50 /* 出厂工频默认 50 Hz（可由编译参数 SC2336_HZ 覆盖） */
#endif
#define CAMERA_METER_DEFAULT ((CAMERA_DEFAULT_HZ == 60) ? 2 : 1) /* 工频用协议编号表示。1 对应 50 Hz，2 对应 60 Hz，0 为关闭防闪烁。 */
#define CAMERA_BACKLIGHT_MAX 4 /* 逆光补偿从 0 到 4 档。0 表示沿用原测光设置。 */

/**
 * @brief 读写低照度补偿开关。打开后调亮暗部，自动曝光时还允许延长曝光时间。
 * @param write true 读取 *value 并应用，false 把当前开关写回 *value。
 * @param value 指向开关值。0 关闭，1 开启。
 * @return IQ_OK 表示请求成功。值无效返回 IQ_RANGE，设备未就绪或配置失败返回 IQ_BUSY。
 */
int camera_low_light(bool write, int32_t *value);

/**
 * @brief 取得最近一次成功应用的工频和逆光设置。
 * @return 低 2 位是工频编号，高 6 位是逆光档位。
 */
uint8_t camera_meter_read(void);

/**
 * @brief 把一个字节拆成工频和逆光两项设置，再调用 camera_isp_meter_set()。
 * @param encoded 低 2 位分别用 0、1、2 表示关闭防闪烁、50 Hz 和 60 Hz，高 6 位为逆光档 0～4。
 * @return 成功返回 IQ_OK，编码错误返回 IQ_RANGE，更新失败返回 IQ_BUSY。在线修改要先取得编辑权限。
 */
int camera_meter_apply(uint8_t encoded);

/**
 * @brief 反馈任务每隔约 100 毫秒检查一次，把自动曝光和自动白平衡的读数交给 USB 通知接口。
 */
void camera_iq_feedback(void);

/**
 * @brief 取景参数改变后，通知电脑更新相机终端（CT）对应的控件。
 * @param selector camera_ct.h 定义的控件编号。
 * @param first 单项设置的值，成对传入时表示水平位置。
 * @param second 成对传入时表示俯仰位置，单项设置传 0。
 */
void camera_uvc_ct_notify(uint8_t selector, int32_t first, int32_t second);

/**
 * @brief 曝光或白平衡切换模式后，通知电脑刷新自动开关。
 * @param ae true 选曝光，false 选白平衡。
 * @param enabled true 表示自动，false 表示手动。
 */
void camera_uvc_mode_notify(bool ae, bool enabled);

/**
 * @brief 向电脑报告自动调节值或刚写入的清晰度，便于属性页刷新滑块。
 * @param entity 功能组编号。1 为相机终端，3 为图像处理单元。
 * @param selector 组内编号。1 组的 4 为曝光，3 组的 4 为增益、8 为清晰度、10 为色温。
 * @param value 与读取当前值的单位相同，分别用 100 微秒、增益档号、清晰度档号和开尔文表示。
 */
void camera_uvc_auto_value_notify(uint8_t entity, uint8_t selector, int32_t value);

/**
 * @brief 校验厂商扩展功能（XU）的项目编号 selector、请求码 request 和数据字节数 length。
 * @return IQ_OK 才能继续处理。各扩展项允许的长度和读写方向见 camera_xu.c。
 */
int camera_xu_length(uint8_t selector, uint8_t request, uint16_t length);

/**
 * @brief 按 selector 选择扩展功能，按 request 读写。调用前先通过 camera_xu_length()。
 * @param data 本次 USB 请求的数据缓冲。写参数时提供输入，读参数时接收结果。
 * @return IQ_OK 表示处理成功，其他值说明请求失败，不能继续使用返回数据。
 */
int camera_xu_request(uint8_t selector, uint8_t request, uint8_t *data);

/**
 * @brief 处理电脑发来的一次图像控制请求。先校验，再交给对应模块。
 * @param entity 功能组编号。1 为相机终端，3 为处理单元，4 为扩展单元。
 * @param selector 组内参数编号，必须和 entity 一起看。
 * @param request 1 表示写当前值，0x81～0x87 分别读取当前值、上下限等信息。
 * @param length 本次传输的有效字节数，须与项目和操作匹配。
 * @param data 调用方提供的缓冲。写时取走输入值，读时填入结果，函数返回后不再使用。
 * @return IQ_OK 表示请求成功。写成功后还需要单独确认参数是否已保存。
 */
int iq_request(uint8_t entity, uint8_t selector, uint8_t request, uint16_t length, uint8_t *data);

/**
 * @brief 只核对 iq_request() 的前四个参数，便于 USB 驱动在收数据前拒绝不合法的请求。
 * @return IQ_OK 仅代表格式正确，数值范围和当前模式要等实际处理时再检查。
 */
int iq_length(uint8_t entity, uint8_t selector, uint8_t request, uint16_t length);

/**
 * @brief 访问一个画质参数。电脑控制、板内开发接口和开机恢复都用它。
 * @param id iq_control_t 定义的参数编号。
 * @param write true 为写入，false 为读取。
 * @param value 写入前调用方按 camera_iq_valid() 校验数值。读取成功后才能使用 *value。
 * @return IQ_OK 表示本次操作成功。IQ_BUSY 时硬件状态可能无法确认，不能把旧值当作新读数。
 */
int camera_iq_access(iq_control_t id, bool write, int32_t *value);

/**
 * @brief 采集服务启动后，检查传感器的曝光和增益能力、场景标定表，再应用初始画质设置。
 * @return true 表示控制已就绪。false 时 app_main() 会停止后面的 USB 视频初始化。
 */
bool camera_iq_start(void);

/**
 * @brief 处理电脑的 CLAR 临时增强命令。首次把清晰度调到 255 并提亮中暗调，再次发送恢复原档。
 * 按键任务先取得配置编辑权。本操作不移动镜头，也不把临时档位写入闪存。
 * @return true 表示 ISP 已接受并通过核对。设备未就绪、设置状态不确定或切换失败时返回 false。
 */
bool camera_clarity_toggle(void);

/**
 * @brief 读取一组可并入 KEY1 按键状态字的画质标志。
 * @return 位 13 为临时增强开关，位 16～23 为最近确认的清晰度 0～255。手调 255 时位 13 仍可为 0。
 */
uint32_t camera_clarity_flags(void);

/**
 * @brief 核对参数 i 的值 v，合法返回 true。除范围外还检查步长，曝光模式只能是 1 或 8。
 */
bool camera_iq_valid(int i,int32_t v);

/**
 * @brief 查询出厂值。调用前要确保 i 在 0 到 IQ_COUNT-1 之间，函数直接用它查表。
 */
int32_t camera_iq_default(int i);

/**
 * @brief 读写红、绿、蓝（RGB）微调。自动白平衡时只记下设置，切到手动时才会应用。
 * @param rgb 调用方提供的 3 字节数组，依次为红、绿、蓝。每项 0～100，50 保持原值。
 * @param write true 为写，false 为读。
 * @return IQ_OK 表示成功，数值越界返回 IQ_RANGE，硬件未就绪或写入失败返回 IQ_BUSY。
 */
int camera_rgb(uint8_t rgb[3],bool write);

/**
 * @brief 返回最近的非零饱和度。临时切到黑白时，扩展功能第 8 项仍可读到这个彩色档位。
 */
uint8_t camera_last_saturation(void);

/**
 * @brief 为闪存保存任务复制一整组参数，保证各项取自同一时刻。此处只复制内存。
 * @param out 至少容纳 IQ_COUNT 个整数，饱和度取最近非零档，增强期间清晰度取增强前的档位。
 *            保存前还会按恢复规则调整曝光等值。
 * @param rgb 至少容纳 3 字节，接收红、绿、蓝微调值。
 */
void camera_snapshot(int32_t *out,uint8_t rgb[3]);
