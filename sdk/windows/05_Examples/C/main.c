/* 纯 C 调用示例，仅访问合成会话。演示读取自动标志、手动设置和释放。 */
#include "SC2336_Camera.h"
#include <stdio.h>

/* 用模拟设备验证手动白平衡 5500 K 的写入和读回，出错也要关闭会话。 */
int main(void)
{
    CameraHandle h = NULL;
    int32_t kelvin = 0, automatic = 0;
    int rc = Camera_OpenDemo(&h);
    if (rc == CAM_OK) {
        rc = Camera_Set(h, CAM_WB, 5500);
        if (rc == CAM_OK) rc = Camera_Get(h, CAM_WB, &kelvin, &automatic);
        int close_rc = Camera_Close(h);
        if (rc == CAM_OK) rc = close_rc;
    }
    if (rc != CAM_OK) {
        fprintf(stderr,"%s\n",Camera_ErrorText(rc));
        return 1;
    }
    if (kelvin != 5500 || automatic != 0) return 2;
    printf("PASS C %u-bit SIMULATION WB=%d K\n",(unsigned)(sizeof(void*)*8),(int)kelvin);
    return 0;
}
