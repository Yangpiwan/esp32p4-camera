/**
 * @file  liquid_lens.c
 * @brief 查询当前开发板是否已接入可控制的调焦镜头。
 *
 * 【新人导读】本机没有液体镜头和驱动板。SW2 长按仅计数。电脑可请求 ISP 增强，镜头位置不变。
 */
/* 自研模组目前仅确认手动调焦。SC2336 的 SCCB 不能代替液体镜头驱动。
 * 取得实际驱动规格和安全标定表后在本模块接入，绝不按光学示例猜测驱动码。 */
#include "liquid_lens.h"
#include <stddef.h>

/**
 * @brief 查询板级调焦能力，不向传感器发送调焦命令。
 * @return 当前固定返回 NULL。预览及软件锐度增强仍可独立工作。
 */
const liquid_lens_t *board_liquid_lens(void)
{
    return NULL;
}
