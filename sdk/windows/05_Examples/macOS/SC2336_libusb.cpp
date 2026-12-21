// 从宿主持有的 libusb 连接建立 P4 控制会话。只借用句柄，不枚举、抢占或释放接口。
#include "SC2336_libusb.h"
#include <string.h>

namespace {
// 成功返回实传字节数。短包和负错误交给 SDK 判定。
int32_t CAM_CALL transfer(void *user, uint8_t type, uint8_t request, uint16_t value,
                          uint16_t index, uint8_t *data, uint16_t length, uint32_t timeout)
{
    return libusb_control_transfer(static_cast<libusb_device_handle *>(user), type, request,
                                   value, index, data, length, timeout);
}

// 仅接受活动配置中指定的 VideoControl 接口与配套 XU 4。校验长度后再访问可变字段。
int verifyExtension(const libusb_interface_descriptor &vc)
{
    static const uint8_t guid[] = {0x80,0x7c,0xa4,0x29,0xf3,0xe6,0xb1,0x4e,
                                   0x9a,0x82,0x15,0xc5,0x98,0xfe,0x35,0x41};
    const uint8_t *p = vc.extra;
    int remaining = vc.extra_length;
    if (remaining < 0 || (remaining && !p)) return CAM_E_DATA;
    bool found = false;
    while (remaining) {
        if (remaining < 2 || p[0] < 2 || p[0] > remaining) return CAM_E_DATA;
        const int length = p[0];
        if (p[1] == 0x24 && length >= 3 && p[2] == 6) {
            if (length < 24) return CAM_E_DATA;
            if (p[3] == 4) {
                if (found) return CAM_E_MULTIPLE;
                if (memcmp(p+4,guid,sizeof(guid))) return CAM_E_UNSUPPORTED;
                const int pos = 22 + p[21]; // bControlSize 位于输入引脚列表之后
                if (!p[21] || pos >= length || !p[pos] || pos+2+p[pos] > length)
                    return CAM_E_DATA;
                // 打开时还要读取 XU 的恢复状态和保存状态。
                if (p[20] < 5 || (p[pos+1] & 0x19) != 0x19) return CAM_E_UNSUPPORTED;
                found = true;
            }
        }
        remaining -= length;
        p += length;
    }
    return found ? CAM_OK : CAM_E_UNSUPPORTED;
}

// 设备身份和描述符不符时，停止在首个控制传输之前。
int verifyDevice(libusb_device_handle *device, uint8_t vc)
{
    libusb_device *dev = libusb_get_device(device);
    if (!dev) return CAM_E_NO_DEVICE;
    libusb_device_descriptor desc{};
    if (libusb_get_device_descriptor(dev,&desc) != 0) return CAM_E_IO;
    if (desc.idVendor != 0x303a || desc.idProduct != 0x8000) return CAM_E_NO_DEVICE;
    libusb_config_descriptor *config = nullptr;
    if (libusb_get_active_config_descriptor(dev,&config) != 0 || !config) return CAM_E_IO;
    int result = CAM_E_UNSUPPORTED;
    for (int i=0; i<config->bNumInterfaces; ++i) {
        const libusb_interface &iface = config->interface[i];
        if (iface.num_altsetting != 1) continue;
        const auto &alt = iface.altsetting[0];
        if (alt.bInterfaceNumber == vc && alt.bAlternateSetting == 0 &&
            alt.bInterfaceClass == 14 && alt.bInterfaceSubClass == 1) {
            result = verifyExtension(alt);
            break;
        }
    }
    libusb_free_config_descriptor(config);
    return result;
}
} // namespace

// 核验宿主借出的设备，再将返回的控制会话交由调用方持有。
int32_t OpenP4Camera(libusb_device_handle *device, uint8_t vc, CameraHandle *out)
{
    if (!out) return CAM_E_ARGUMENT;
    *out = nullptr;
    if (!device) return CAM_E_ARGUMENT;
    const int rc = verifyDevice(device,vc);
    if (rc != CAM_OK) return rc;
    return Camera_OpenUvc(transfer,device,vc,out);
}

// 一次性测温会自行关闭控制会话。libusb 连接、接口和事件循环的生命周期归宿主。
int32_t ReadP4Temperature(libusb_device_handle *device, uint8_t vc, int32_t *tenths)
{
    if (!tenths) return CAM_E_ARGUMENT;
    *tenths = 0;
    CameraHandle camera = nullptr;
    int rc = OpenP4Camera(device,vc,&camera);
    if (rc != CAM_OK) return rc;

    int32_t value = 0, state = 0;
    rc = Camera_GetTemperature(camera,&value,&state);
    const int closed = Camera_Close(camera);
    if (rc != CAM_OK) return rc;
    if (closed != CAM_OK) return closed;
    if (state != 1) return CAM_E_UNAVAILABLE;
    *tenths = value;
    return CAM_OK;
}
