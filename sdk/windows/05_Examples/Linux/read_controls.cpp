// 从同一个相机控制 SDK 读取设备能力、自动值及温度。无参数时只跑离线示例。
// 显式传入 /dev/videoN 才打开实机。本例不改设置，也不打开视频流。
#include "SC2336_Camera.h"
#include <stdio.h>
#include <string.h>

int main(int argc,char **argv)
{
    if (argc>2 || (argc==2 && strncmp(argv[1],"/dev/video",10))) {
        fprintf(stderr,"usage: read_controls [/dev/videoN]\n");
        return 2;
    }
    CameraHandle h=nullptr;
    int rc=argc==1 ? Camera_OpenDemo(&h) : Camera_Open(argv[1],&h);
    if (rc) { fprintf(stderr,"open: %s\n",Camera_ErrorText(rc)); return 1; }
    printf("source: %s\n",Camera_IsDemo(h) ? "DEMO (simulated)" : argv[1]);
    bool failure=false;
    for (int id=0;id<CAM_CONTROL_COUNT;++id) {
        CameraRange r={};
        rc=Camera_GetRange(h,id,&r);
        if (rc==CAM_E_UNSUPPORTED) {
            printf("id=%02d unsupported\n",id);
            continue;
        }
        int32_t value=0,automatic=0;
        if (!rc) rc=Camera_Get(h,id,&value,&automatic);
        if (rc) {
            fprintf(stderr,"id=%02d %s (errno=%d)\n",id,Camera_ErrorText(rc),Camera_LastNativeError(h));
            failure=true;
        } else {
            printf("id=%02d [%d..%d step %d] value=%d auto=%d\n",
                id,r.min_value,r.max_value,r.step,value,automatic);
        }
    }
    int32_t tenths=0,state=0;
    rc=Camera_GetTemperature(h,&tenths,&state);
    if (rc) {
        fprintf(stderr,"P4 temperature: %s (state=%d)\n",Camera_ErrorText(rc),state);
        failure=true;
    } else {
        printf("P4 temperature: %.1f C (state=%d)\n",tenths/10.0,state);
    }
    rc=Camera_Close(h);
    return (failure || rc) ? 1 : 0;
}
