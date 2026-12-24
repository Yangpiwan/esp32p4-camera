/**
 * @file  camera_iq_defaults.h
 * @brief 图像参数的出厂起点。电脑点“恢复默认”时可以查询这些值。
 *
 * 【新人导读】
 * 打开相机时，camera_iq_start() 先用这里的设置。随后 camera_profile.c 会尝试恢复已保存的偏好。
 * 例如口内档默认使用固定白平衡，给同一盏灯下拍摄的牙面一个一致的颜色起点。
 * 曝光默认交给相机自动调节，因此下面的 156 不能用来推算某张照片实际曝光了多久。
 * 这里列出 8 项默认值。色调、伽马和增益的默认值在 camera_iq.c 的 spec[] 表中。
 */
#pragma once
#define IQ_DEFAULT_BRIGHTNESS    0  /* 亮度可在 -128～127 之间调整。0 表示不额外提亮或压暗。 */
#define IQ_DEFAULT_CONTRAST    128  /* 对比度控制明暗反差。0～255 档，128 沿用当前场景给出的反差。 */
#define IQ_DEFAULT_SATURATION  128  /* 饱和度控制颜色浓淡。0 为黑白，128 沿用场景值，最高 255。 */
#define IQ_DEFAULT_SHARPNESS    52  /* 清晰度 0～255。52 保留原锐化设置，低于它会柔化，高于它加强边缘。 */
#ifdef IQ_ORAL
#define IQ_DEFAULT_WB_K       5700  /* 口内档白平衡参考色温为 5700 K。K 是色温单位开尔文。 */
#define IQ_DEFAULT_AWB           0  /* 0 表示手动白平衡，避免相机随画面内容自动改变红、蓝通道的强度。 */
#else
#define IQ_DEFAULT_WB_K       5000  /* 通用档的默认色温为 5000 K。两种场景均可选 2600～10000 K，每步 100 K。 */
#define IQ_DEFAULT_AWB           1  /* 1 表示开启自动白平衡，算法会根据画面调整颜色。 */
#endif
#define IQ_DEFAULT_EXPOSURE    156  /* 每单位 100 微秒，156 即 15.6 毫秒。手动曝光允许 3～331。 */
#define IQ_DEFAULT_AE_MODE       8  /* USB 视频协议用 8 表示固定光圈自动曝光，用 1 表示手动曝光。 */

/* 编译时先检查默认值。比如色温必须是 100 K 的整数倍，写错会在这里报错。 */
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
