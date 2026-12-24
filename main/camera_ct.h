/**
 * @file  camera_ct.h
 * @brief 声明相机取景和低照度开关的处理接口，具体实现见 camera_uvc.c。
 *
 * 【新人导读】电脑用 UVC（USB 摄像头标准协议）调节图像时，会带两个编号。
 * entity 决定去哪个功能组，selector 决定读写组里的哪一项。例如 1 和 0x0B 合起来表示缩放。
 *   1 = 相机终端 CT。本文件只认下列四项，曝光等其他项仍由 camera_iq.c 处理。
 *   3 = 处理单元 PU，包括亮度、对比度等，见 camera_iq.c。
 *   4 = 厂商扩展单元 XU，包括温度、电压等，见 camera_xu.c。
 * USB 端点 0（EP0）负责收发这些控制命令。先核对数据长度，再读写具体数值。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* UVC 规范定义的 CT 选择器(selector)编号，标识主机想操作哪个取景参数：
 * CT_PRIORITY  = 0x03 自动曝光优先级（本固件借它做"低照度补偿"开关）；
 * CT_ZOOM      = 0x0B 缩放绝对值；
 * CT_PAN_TILT  = 0x0D 平移+俯仰（成对提交）；
 * CT_ROLL      = 0x0F 旋转绝对值。
 * 注意 0x0B/0x0D/0x0F 是 UVC 1.1 规范里的标准编号，不是随意取的。 */
enum { CT_PRIORITY=3, CT_ZOOM=0x0b, CT_PAN_TILT=0x0d, CT_ROLL=0x0f };

/**
 * @brief 判断一笔 UVC 请求是否属于本文件处理的相机终端控制。
 *
 * @param entity   UVC 实体编号（本固件 CT 固定为 1）
 * @param selector 控件选择器（CT_PRIORITY / CT_ZOOM / CT_PAN_TILT / CT_ROLL 之一）
 * @return true = 这笔请求归 camera_ct_* 处理；false = 不认识，交给别的分发器
 */
static inline bool camera_ct_handles(uint8_t entity, uint8_t selector)
{
    return entity==1 && (selector==CT_PRIORITY || selector==CT_ZOOM ||
                         selector==CT_PAN_TILT || selector==CT_ROLL);
}

/**
 * @brief 先核对控件是否可用、命令是否合法、电脑准备收发多少字节。
 *
 * @param selector 控件选择器（见上面的 enum）
 * @param request  请求码：SET_CUR=1 写入；0x81~0x87 为 GET_CUR/MIN/MAX/RES/LEN/INFO/DEF 读取族
 * @param length   电脑声明的字节数。查长度用 2 字节，查权限用 1 字节，其余按控件宽度检查。
 * @return IQ_OK(0) 通过；IQ_SELECTOR=未知或暂不可用的控件；IQ_BAD_REQUEST=请求码或长度不对
 */
int camera_ct_length(uint8_t selector, uint8_t request, uint16_t length);

/**
 * @brief 执行一笔相机终端 GET/SET 请求（真正的读写取景参数）。
 *
 * @param selector 控件选择器
 * @param request  请求码（同上）
 * @param data     USB 收发缓冲。SET 从中取值，GET 把结果填回。多字节数据按小端顺序存放，即低字节在前。
 * @return IQ_OK 成功；IQ_BUSY 正被占用；IQ_RANGE 数值超范围；其他见 iq 错误码表
 */
int camera_ct_request(uint8_t selector, uint8_t request, uint8_t *data);
