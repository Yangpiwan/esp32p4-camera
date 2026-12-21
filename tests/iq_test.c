/* 用内存替代硬件回读，只验 UVC 选择器、范围和错误码，不证明图像变化。 */
#include "camera_iq.h"
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static int32_t values[IQ_COUNT]={ [IQ_AE]=8,[IQ_AWB]=1 };
static bool fail;
int camera_iq_access(iq_control_t id, bool write, int32_t *v)
{
    if (fail) return 1;
    if (write) values[id]=*v; else *v=values[id];
    return 0;
}
int main(void)
{
    uint8_t a[4]={0};
    CHECK(iq_request(1,2,0x84,1,a)==0 && a[0]==9);
    CHECK(iq_request(3,2,0x82,2,a)==0 && a[0]==128 && a[1]==255);
    CHECK(iq_request(3,2,1,2,a)==0 && values[IQ_LIGHT]==-128);
    CHECK(iq_request(3,5,0x81,2,a)==IQ_BAD_REQUEST);
    CHECK(iq_request(4,2,0x81,2,a)==5);
    CHECK(iq_request(3,2,0x81,1,a)==7);
    CHECK(iq_request(3,2,0x86,1,a)==0 && a[0]==3);
    CHECK(iq_request(1,4,0x86,1,a)==0 && a[0]==15);
    CHECK(iq_request(3,5,0x81,1,a)==0 && a[0]==1);
    CHECK(iq_request(3,1,0x83,2,a)==0 && a[0]==4 && a[1]==0);
    a[0]=3; CHECK(iq_request(3,5,1,1,a)==IQ_RANGE);
    a[0]=5; CHECK(iq_request(3,1,1,2,a)==IQ_RANGE);
    a[0]=117;a[1]=a[2]=a[3]=0;
    CHECK(iq_request(1,4,1,4,a)==2);
    a[0]=2;CHECK(iq_request(1,2,1,1,a)==4);
    a[0]=1;CHECK(iq_request(1,2,1,1,a)==0);
    a[0]=156;CHECK(iq_request(1,4,1,4,a)==0 && values[IQ_EXPOSURE]==156);
    a[3]=128;CHECK(iq_request(1,4,1,4,a)==4 && values[IQ_EXPOSURE]==156);
    a[0]=0;CHECK(iq_request(3,11,1,1,a)==0);
    a[0]=0x88;a[1]=0x13;CHECK(iq_request(3,10,1,2,a)==0 && values[IQ_WB]==5000);
    a[0]++;CHECK(iq_request(3,10,1,2,a)==4);
    a[0]=255;a[1]=0;CHECK(iq_request(3,8,1,2,a)==0 && values[IQ_SHARP]==255);
    a[0]=0;a[1]=1;CHECK(iq_request(3,8,1,2,a)==4);
    CHECK(iq_request(3,8,0x87,2,a)==0 && a[0]==52);
    CHECK(iq_request(3,7,0x83,2,a)==0 && a[0]==255);
    CHECK(iq_request(3,3,0x87,2,a)==0 && a[0]==128);
    CHECK(iq_request(3,6,0x82,2,a)==0 && a[0]==0xb0 && a[1]==0xb9);
    CHECK(iq_request(3,6,1,2,a)==0);
    a[0]=1; a[1]=0; CHECK(iq_request(3,6,1,2,a)==IQ_RANGE);
    CHECK(iq_request(3,9,0x83,2,a)==0 && a[0]==244 && a[1]==1);
    CHECK(iq_request(3,4,0x83,2,a)==0 && a[0]==192 && a[1]==0);
    fail=true;
    CHECK(iq_request(3,3,1,2,a)!=0);
    CHECK(iq_request(3,3,0x81,2,a)!=0);
    return 0;
}
