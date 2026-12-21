// 用同一头文件与导入库读取 SC2336。默认只运行合成数据自检，--device 只读真机。
#include "SC2336_Camera.h"
#include <stdio.h>
#include <string.h>
#define CALL(x) do { int result=(x); if(result){fprintf(stderr,"%s %d %s\n",#x,result,Camera_ErrorText(result));return 1;} }while(0)
#define CHECK(x) do { if(!(x)){fprintf(stderr,"failed %s\n",#x);return 1;} }while(0)

// 只有显式模拟句柄会进入写入测试，真实机不写参数。
static int exercise(CameraHandle h,bool demo){
    CHECK(Camera_IsDemo(h)==(int)demo);
    int32_t wb,awb,v,a;
    CALL(Camera_Get(h,CAM_WB,&wb,&awb));
    CALL(Camera_Get(h,CAM_EXPOSURE,&v,&a));
    printf("%s WB=%dK AWB=%d exposure=%d AE=%d\n",demo?"SIMULATION":"DEVICE",wb,awb,v,a);
    int rc=Camera_GetTemperature(h,&v,&a);
    if(!rc)printf("P4 temperature=%.1f C\n",v/10.0);
    else fprintf(stderr,"temperature: %s (state=%d)\n",Camera_ErrorText(rc),a);
    if(!demo)return rc==CAM_E_UNAVAILABLE?0:(rc!=0);
    CHECK(!rc && v==367 && a==1);
    CALL(Camera_Set(h,CAM_SATURATION,137));
    CALL(Camera_SetColorEnabled(h,0));
    CALL(Camera_GetLastSaturation(h,&v));
    CHECK(v==137);
    CALL(Camera_SetColorEnabled(h,1));
    CALL(Camera_Get(h,CAM_SATURATION,&v,&a));
    CHECK(v==137);
    CALL(Camera_SetAuto(h,CAM_WB,1));
    CHECK(Camera_SetRGB(h,51,50,50)==CAM_E_AUTO);
    CALL(Camera_Set(h,CAM_GAIN,0));
    CALL(Camera_ResetPage(h,0));
    CALL(Camera_ResetPage(h,1));
    CALL(Camera_Get(h,CAM_EXPOSURE,&v,&a));
    CHECK(!a);
    CALL(Camera_Get(h,CAM_WB,&v,&a));
    CHECK(a==1);
    CALL(Camera_RestoreDefaults(h));
    CALL(Camera_Get(h,CAM_EXPOSURE,&v,&a));
    CHECK(a==1);
    return 0;
}
int main(int argc,char **argv){
    bool demo=argc==1 || (argc==2 && !strcmp(argv[1],"--self-test"));
    if(!demo && (argc!=2 || strcmp(argv[1],"--device")))return 2;
    CameraHandle h=nullptr;
    CHECK(Camera_Version()==0x10600);
    CALL(demo?Camera_OpenDemo(&h):Camera_Open(nullptr,&h));
    int rc=exercise(h,demo);
    CALL(Camera_Close(h));
    CHECK(Camera_Close(h)==CAM_E_ARGUMENT);
    if(!rc)printf("PASS C++ %u-bit %s\n",(unsigned)(8*sizeof(void*)),demo?"SIMULATION":"read");
    return rc;
}
