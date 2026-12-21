/* SC2336 相机控制 C 接口，ABI 1。主机负责视频画面和线程调度。
 * 所有句柄限创建线程串行使用，不允许在传输回调中重入。整数均为固定宽度。 */
#ifndef SC2336_CAMERA_H
#define SC2336_CAMERA_H
#include <stdint.h>
#ifdef _WIN32
# define CAM_CALL __cdecl
# ifdef SC2336_BUILD
#  define CAM_API __declspec(dllexport)
# elif defined(SC2336_STATIC)
#  define CAM_API
# else
#  define CAM_API __declspec(dllimport)
# endif
#else
# define CAM_CALL
# define CAM_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif
typedef struct CameraSession *CameraHandle;
enum CameraResult {
    CAM_OK=0, CAM_E_ARGUMENT=-1, CAM_E_NO_DEVICE=-2, CAM_E_MULTIPLE=-3,
    CAM_E_UNSUPPORTED=-4, CAM_E_IO=-5, CAM_E_RANGE=-6, CAM_E_AUTO=-7,
    CAM_E_DATA=-8, CAM_E_THREAD=-9, CAM_E_BUSY=-10, CAM_E_MEMORY=-11,
    CAM_E_UNAVAILABLE=-12, CAM_E_VERIFY=-13, CAM_E_PERMISSION=-14
};
// 曝光为 log2 秒整数，水平和垂直为虚拟角度，工频 0/1/2 = 关/50 Hz/60 Hz。
enum CameraControlId {
    CAM_BRIGHTNESS=0, CAM_CONTRAST=1, CAM_HUE=2, CAM_SATURATION=3,
    CAM_SHARPNESS=4, CAM_GAMMA=5, CAM_WB=6, CAM_BACKLIGHT=7, CAM_GAIN=8,
    CAM_EXPOSURE=9, CAM_ZOOM=10, CAM_PAN=11, CAM_TILT=12, CAM_ROLL=13,
    CAM_FREQUENCY=14, CAM_LOW_LIGHT=15, CAM_CONTROL_COUNT=16
};
typedef struct CameraRange { int32_t min_value, max_value, step, default_value, supports_auto; } CameraRange;
// 在宿主已授权的 USB 连接上同步发送 UVC 类请求，成功返回实际字节数，错误返回负值。
// 数据缓冲区只在本次回调有效。USB 连接和 user 的生命周期由调用方管理。
typedef int32_t (CAM_CALL *CameraTransfer)(void *user,uint8_t type,uint8_t request,
    uint16_t value,uint16_t index,uint8_t *data,uint16_t length,uint32_t timeout_ms);
CAM_API uint32_t CAM_CALL Camera_Version(void);
CAM_API const char * CAM_CALL Camera_ErrorText(int32_t code);
CAM_API int32_t CAM_CALL Camera_LastNativeError(CameraHandle h);
CAM_API int32_t CAM_CALL Camera_Open(const char *device_utf8,CameraHandle *out);
CAM_API int32_t CAM_CALL Camera_AttachDirectShow(void *source_filter,CameraHandle *out);
CAM_API int32_t CAM_CALL Camera_OpenUvc(CameraTransfer transfer,void *user,uint8_t vc_interface,CameraHandle *out);
// 仅显式打开模拟设备，绝不在真机出错时自动切换，模拟数据不用于实测。
CAM_API int32_t CAM_CALL Camera_OpenDemo(CameraHandle *out);
CAM_API int32_t CAM_CALL Camera_IsDemo(CameraHandle h);
CAM_API int32_t CAM_CALL Camera_Close(CameraHandle h);
CAM_API int32_t CAM_CALL Camera_GetRange(CameraHandle h,int32_t id,CameraRange *out);
CAM_API int32_t CAM_CALL Camera_Get(CameraHandle h,int32_t id,int32_t *value,int32_t *automatic);
CAM_API int32_t CAM_CALL Camera_Set(CameraHandle h,int32_t id,int32_t value);
CAM_API int32_t CAM_CALL Camera_SetAuto(CameraHandle h,int32_t id,int32_t enabled);
CAM_API int32_t CAM_CALL Camera_SetColorEnabled(CameraHandle h,int32_t enabled);
CAM_API int32_t CAM_CALL Camera_GetLastSaturation(CameraHandle h,int32_t *level);
CAM_API int32_t CAM_CALL Camera_GetRGB(CameraHandle h,int32_t *red,int32_t *green,int32_t *blue);
CAM_API int32_t CAM_CALL Camera_SetRGB(CameraHandle h,int32_t red,int32_t green,int32_t blue);
// 读数均须同时检查返回码和状态。无效时数值清零并返回 CAM_E_UNAVAILABLE。
CAM_API int32_t CAM_CALL Camera_GetTemperature(CameraHandle h,int32_t *tenths,int32_t *state);
CAM_API int32_t CAM_CALL Camera_GetVoltage(CameraHandle h,int32_t *mv,int32_t *state);
CAM_API int32_t CAM_CALL Camera_GetCurrent(CameraHandle h,int32_t *ma,int32_t *state);
CAM_API int32_t CAM_CALL Camera_GetPersistence(CameraHandle h,uint32_t *flags);
CAM_API int32_t CAM_CALL Camera_GetNotificationCounts(CameraHandle h,int32_t *wb,int32_t *ae);
// page=0 图像页，1 相机页。只重置手动滑条。设备级恢复默认会改变两页和模式。
CAM_API int32_t CAM_CALL Camera_ResetPage(CameraHandle h,int32_t page);
CAM_API int32_t CAM_CALL Camera_RestoreDefaults(CameraHandle h);
CAM_API int32_t CAM_CALL Camera_ToSlider(CameraHandle h,int32_t id,int32_t value,int32_t *position);
CAM_API int32_t CAM_CALL Camera_FromSlider(CameraHandle h,int32_t id,int32_t position,int32_t *value);
#ifdef __cplusplus
}
#endif
#endif
