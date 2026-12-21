// 仅供离线测试。此文件替代了五个 libusb 函数，不能编入产品或与 libusb 同时链接。
#include "SC2336_libusb.h"
#include <stdio.h>

namespace {
uint8_t xu[] = {26,0x24,6,4,0x80,0x7c,0xa4,0x29,0xf3,0xe6,0xb1,0x4e,
                0x9a,0x82,0x15,0xc5,0x98,0xfe,0x35,0x41,8,1,3,1,255,0};
libusb_interface_descriptor alt{};
libusb_interface iface{};
libusb_config_descriptor config{};
int requests = 0, freed = 0;
bool shortPacket = false;
uint16_t pid = 0x8000;
uint8_t brightness = 0;
int token;
} // namespace

// 伪句柄不指向任何 USB 设备。仅返回测试构造的描述符。
extern "C" {
libusb_device * LIBUSB_CALL libusb_get_device(libusb_device_handle *)
{
    return reinterpret_cast<libusb_device *>(&token);
}
int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *,libusb_device_descriptor *desc)
{
    desc->idVendor=0x303a;
    desc->idProduct=pid;
    return 0;
}
int LIBUSB_CALL libusb_get_active_config_descriptor(libusb_device *,libusb_config_descriptor **out)
{
    *out=&config;
    return 0;
}
void LIBUSB_CALL libusb_free_config_descriptor(libusb_config_descriptor *) { ++freed; }

// 模拟非零 VC 编号，检查 SDK 传到 libusb 的字段与长度。
int LIBUSB_CALL libusb_control_transfer(libusb_device_handle *,uint8_t type,uint8_t req,
                                       uint16_t value,uint16_t index,uint8_t *p,
                                       uint16_t len,unsigned timeout)
{
    ++requests;
    if (timeout!=1000) return -1;
    if (index==0x0302 && value==0x0200) {
        if (type==0xa1 && req==0x86 && len==1) { p[0]=3; return 1; }
        if (type==0xa1 && req==0x81 && len==2) { p[0]=brightness; p[1]=0; return 2; }
        if (type==0x21 && req==1 && len==2 && !p[1]) { brightness=p[0]; return 2; }
        return -1;
    }
    if (type!=0xa1 || req!=0x81 || index!=0x0402) return -1;
    if (value==0x400 && len==1) { p[0]=0; return 1; }
    if (value==0x500 && len==4) { p[0]=4; p[1]=p[2]=p[3]=0; return 4; }
    if (value==0x100 && len==4) {
        p[0]=111; p[1]=1; p[2]=1; p[3]=0;
        return shortPacket ? 3 : 4;
    }
    return -1;
}
}

// 非目标 PID、错误接口、错误 GUID 及截断描述符均不能触发 USB 请求。
int main()
{
    alt.bInterfaceNumber=2;
    alt.bInterfaceClass=14;
    alt.bInterfaceSubClass=1;
    alt.extra=xu;
    alt.extra_length=sizeof(xu);
    iface.altsetting=&alt;
    iface.num_altsetting=1;
    config.interface=&iface;
    config.bNumInterfaces=1;
    auto h=reinterpret_cast<libusb_device_handle *>(&token);
    int32_t t=1;
    pid=0;
    if (ReadP4Temperature(h,2,&t)!=CAM_E_NO_DEVICE || t) return 1;
    pid=0x8000;
    if (ReadP4Temperature(h,0,&t)!=CAM_E_UNSUPPORTED) return 2;
    xu[4]^=1;
    if (ReadP4Temperature(h,2,&t)!=CAM_E_UNSUPPORTED) return 3;
    xu[4]^=1;
    --alt.extra_length;
    if (ReadP4Temperature(h,2,&t)!=CAM_E_DATA || requests || freed!=3) return 4;
    ++alt.extra_length;
    if (ReadP4Temperature(h,2,&t)!=CAM_OK || t!=367 || requests!=3) return 5;
    shortPacket=true;
    if (ReadP4Temperature(h,2,&t)!=CAM_E_DATA || t || requests!=6 || freed!=5) return 6;
    // 同一个已验证的会话复用标准 PU 和 XU，后续操作不应重新枚举或校验描述符。
    shortPacket=false;
    CameraHandle camera=reinterpret_cast<CameraHandle>(&token);
    if (OpenP4Camera(h,2,nullptr)!=CAM_E_ARGUMENT) return 7;
    if (OpenP4Camera(nullptr,2,&camera)!=CAM_E_ARGUMENT || camera) return 8;
    if (OpenP4Camera(h,2,&camera)!=CAM_OK || !camera || freed!=6) return 9;
    int32_t value=0, automatic=1, state=0;
    if (Camera_Set(camera,CAM_BRIGHTNESS,24)!=CAM_OK || brightness!=24) return 10;
    if (Camera_Get(camera,CAM_BRIGHTNESS,&value,&automatic)!=CAM_OK || value!=24 || automatic) return 11;
    if (Camera_GetTemperature(camera,&t,&state)!=CAM_OK || state!=1 || t!=367 || freed!=6) return 12;
    if (Camera_Close(camera)!=CAM_OK || Camera_GetTemperature(camera,&t,&state)!=CAM_E_ARGUMENT) return 13;
    puts("PASS: simulated libusb | PID | VC | GUID | bounds | temperature | short packet | shared PU/XU | close");
    return 0;
}
