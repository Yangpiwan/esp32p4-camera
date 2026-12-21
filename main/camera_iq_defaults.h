/* UVC 的启动值和 GET_DEF。128、128、52 是跟随当前 IPA 曲线的三个基准位置。
 * 亮度是独立的有符号偏移。手动曝光不改变 VTS，色温只在 ECO5 参考点内插值。 */
#pragma once
#define IQ_DEFAULT_BRIGHTNESS    0  /* -128～127 */
#define IQ_DEFAULT_CONTRAST    128  /* 0～255 */
#define IQ_DEFAULT_SATURATION  128  /* 0～255 */
#define IQ_DEFAULT_SHARPNESS    52  /* 0～255，52 保留所选场景的整组锐化参数 */
#ifdef IQ_ORAL
#define IQ_DEFAULT_WB_K       5700  /* 220D 标称色温，按原厂参考点线性内插 */
#define IQ_DEFAULT_AWB           0  /* 口内固定光源，默认锁定白平衡 */
#else
#define IQ_DEFAULT_WB_K       5000  /* 2600～10000 K，100 K 一步 */
#define IQ_DEFAULT_AWB           1  /* 1 自动，0 手动 */
#endif
#define IQ_DEFAULT_EXPOSURE    156  /* 3～331，每单位 100 微秒 */
#define IQ_DEFAULT_AE_MODE       8  /* 8 固定光圈自动曝光，1 手动 */

#if IQ_DEFAULT_BRIGHTNESS < -128 || IQ_DEFAULT_BRIGHTNESS > 127 || IQ_DEFAULT_CONTRAST < 0 || IQ_DEFAULT_CONTRAST > 255 || IQ_DEFAULT_SATURATION < 0 || IQ_DEFAULT_SATURATION > 255
#error "SC2336 color default out of range"
#endif
#if IQ_DEFAULT_SHARPNESS < 0 || IQ_DEFAULT_SHARPNESS > 255
#error "SC2336 sharpness out of range"
#endif
#if IQ_DEFAULT_WB_K < 2600 || IQ_DEFAULT_WB_K > 10000 || IQ_DEFAULT_WB_K % 100 || (IQ_DEFAULT_AWB != 0 && IQ_DEFAULT_AWB != 1)
#error "SC2336 white balance out of range"
#endif
#if IQ_DEFAULT_EXPOSURE < 3 || IQ_DEFAULT_EXPOSURE > 331 || (IQ_DEFAULT_AE_MODE != 1 && IQ_DEFAULT_AE_MODE != 8)
#error "SC2336 exposure out of range"
#endif
