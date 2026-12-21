// macOS 主机传入已获授权并独占 VC 的句柄。会话期间不能释放设备或切换配置。
#pragma once
#include <libusb.h>
#include "SC2336_Camera.h"

// 配套固件身份核验成功后，*out 可用于 SDK 的控制和遥测接口。失败时 *out 置空。
// 成功后须在创建线程调用 Camera_Close(*out)，再释放 libusb 资源。
int32_t OpenP4Camera(libusb_device_handle *device, uint8_t vc, CameraHandle *out);

// 只读 P4 片温，输出单位为 0.1 °C。仅 CAM_OK 时读数有效。
int32_t ReadP4Temperature(libusb_device_handle *device, uint8_t vc, int32_t *tenths);
