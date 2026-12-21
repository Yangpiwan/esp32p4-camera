// 离线验证 Linux 描述符解析与 ioctl 参数。只传入内存数据，不枚举设备或访问摄像头。
#include <sys/ioctl.h>
static int fake_ioctl(int fd, unsigned long op, void *arg);
#define ioctl fake_ioctl
#include "../../src/linux_transport.cpp"
#undef ioctl

static int fail_errno, calls, xu_count;
static int mode, exposure, auto_wb, kelvin, pan;
static bool disable_wb;

// 只接受预期的伪文件描述符。模拟 Linux 标量控制和扩展单元查询。
static int fake_ioctl(int fd, unsigned long op, void *arg)
{
    ++calls;
    if (fd!=103) { errno=EBADF; return -1; }
    if (fail_errno) { errno=fail_errno; fail_errno=0; return -1; }
    if (op==VIDIOC_QUERYCTRL) {
        auto q=(v4l2_queryctrl*)arg;
        q->step=1;
        switch (q->id) {
            case V4L2_CID_EXPOSURE_ABSOLUTE:
                q->minimum=3; q->maximum=331; q->default_value=156; break;
            case V4L2_CID_WHITE_BALANCE_TEMPERATURE:
                q->minimum=2600; q->maximum=10000; q->step=100; q->default_value=5700; break;
            case V4L2_CID_PAN_ABSOLUTE:
                q->minimum=-36000; q->maximum=36000; q->step=3600; break;
            case V4L2_CID_AUTO_WHITE_BALANCE:
                if (disable_wb) q->flags=V4L2_CTRL_FLAG_DISABLED;
                break;
            case V4L2_CID_EXPOSURE_AUTO: break;
            default: errno=EINVAL; return -1;
        }
        return 0;
    }
    if (op==VIDIOC_G_CTRL || op==VIDIOC_S_CTRL) {
        auto c=(v4l2_control*)arg;
        int *target=nullptr;
        switch (c->id) {
            case V4L2_CID_EXPOSURE_AUTO: target=&mode; break;
            case V4L2_CID_EXPOSURE_ABSOLUTE:
                if (op==VIDIOC_S_CTRL && mode!=1) { errno=EBUSY; return -1; }
                target=&exposure; break;
            case V4L2_CID_AUTO_WHITE_BALANCE: target=&auto_wb; break;
            case V4L2_CID_WHITE_BALANCE_TEMPERATURE:
                if (op==VIDIOC_S_CTRL && auto_wb) { errno=EBUSY; return -1; }
                target=&kelvin; break;
            case V4L2_CID_PAN_ABSOLUTE: target=&pan; break;
            default: errno=EINVAL; return -1;
        }
        if (op==VIDIOC_S_CTRL) *target=c->value;
        else c->value=*target;
        return 0;
    }
    if (op==UVCIOC_CTRL_QUERY) {
        auto q=(uvc_xu_control_query*)arg;
        ++xu_count;
        if (q->unit==9 && q->selector==1 && q->query==UVC_GET_CUR && q->size==4) {
            q->data[0]=0x77; q->data[1]=1; q->data[2]=1; q->data[3]=0;
            return 0;
        }
        if (q->unit==9 && q->selector==3 && q->query==UVC_SET_CUR && q->size==3 &&
            q->data[0]==48 && q->data[1]==51 && q->data[2]==50) return 0;
    }
    errno=ENOTTY;
    return -1;
}

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while(0)
extern "C" __attribute__((noinline)) int sdk_linux_mock_tests(void)
{
    // 描述符刻意使用非默认 unit 9，防止把 4 写死。
    uint8_t desc[]={9,2,44,0,1,1,0,128,1, 9,4,0,0,0,14,1,0,0,
        26,0x24,6,9,0x80,0x7c,0xa4,0x29,0xf3,0xe6,0xb1,0x4e,
        0x9a,0x82,0x15,0xc5,0x98,0xfe,0x35,0x41,8,1,3,1,0xff,0};
    LinuxDevice d={103,0,0,0};
    CHECK(video_name("video12") && !video_name("video") && !video_name("video1/../video0"));
    CHECK(choose("/dev/audio0",&d)==CAM_E_ARGUMENT);
    CHECK(choose("/dev/video0/../video1",&d)==CAM_E_ARGUMENT);
    CHECK(find_xu(desc,sizeof(desc),2,&d)==CAM_E_UNSUPPORTED);
    for (size_t i=0;i<sizeof(desc);++i) CHECK(find_xu(desc,i,1,&d)!=CAM_OK);
    desc[15]=2; CHECK(find_xu(desc,sizeof(desc),1,&d)==CAM_E_UNSUPPORTED); desc[15]=1;
    desc[22]^=1; CHECK(find_xu(desc,sizeof(desc),1,&d)==CAM_E_UNSUPPORTED); desc[22]^=1;
    desc[39]=5; CHECK(find_xu(desc,sizeof(desc),1,&d)==CAM_E_DATA); desc[39]=1;
    uint8_t duplicate[70];
    memcpy(duplicate,desc,44); memcpy(duplicate+44,desc+18,26); duplicate[2]=70;
    CHECK(find_xu(duplicate,sizeof(duplicate),1,&d)==CAM_E_MULTIPLE);
    CHECK(find_xu(desc,sizeof(desc),1,&d)==CAM_OK && d.unit==9 && d.controls==0xff);
    int32_t a=0,v=0;
    CameraRange r={};
    calls=xu_count=fail_errno=0;
    mode=3; exposure=625; auto_wb=1; kelvin=7300; pan=0; disable_wb=false;
    fail_errno=EINTR;
    CHECK(!range_of(&d,CAM_EXPOSURE,&r) && calls==3 && !last_error(&d));
    CHECK(r.min_value==-11 && r.max_value==-5 && r.step==1 && r.default_value==-6 && r.supports_auto);
    CHECK(!read_control(&d,CAM_EXPOSURE,&v,&a) && a && v==-4);
    CHECK(write_control(&d,CAM_EXPOSURE,-4,0)==CAM_E_RANGE && mode==3);
    int ticks[]={5,10,20,39,78,156,313};
    for (int i=0;i<7;++i) {
        CHECK(!write_control(&d,CAM_EXPOSURE,i-11,0) && exposure==ticks[i] && mode==1);
        CHECK(!read_control(&d,CAM_EXPOSURE,&v,&a) && !a && v==i-11);
    }
    exposure=332; CHECK(read_control(&d,CAM_EXPOSURE,&v,&a)==CAM_E_DATA);
    CHECK(!write_control(&d,CAM_EXPOSURE,-5,1) && mode==3 && exposure==332);
    mode=0; CHECK(read_control(&d,CAM_EXPOSURE,&v,&a)==CAM_E_DATA);
    CHECK(!read_control(&d,CAM_WB,&v,&a) && v==7300 && a);
    CHECK(write_control(&d,CAM_WB,5799,0)==CAM_E_RANGE && auto_wb==1);
    CHECK(!write_control(&d,CAM_WB,5700,0) && kelvin==5700 && auto_wb==0);
    CHECK(!write_control(&d,CAM_WB,5700,1) && auto_wb==1);
    disable_wb=true;
    CHECK(write_control(&d,CAM_WB,6600,0)==CAM_E_UNSUPPORTED && kelvin==5700);
    CHECK(!range_of(&d,CAM_PAN,&r) && r.min_value==-10 && r.max_value==10 && r.step==1);
    CHECK(!write_control(&d,CAM_PAN,-9,0) && pan==-32400);
    CHECK(!read_control(&d,CAM_PAN,&v,&a) && v==-9 && !a);
    pan=30; CHECK(read_control(&d,CAM_PAN,&v,&a)==CAM_E_DATA);
    CHECK(range_of(&d,CAM_ROLL,&r)==CAM_E_UNSUPPORTED && last_error(&d)==EINVAL);
    CHECK(write_control(&d,CAM_PAN,0,1)==CAM_E_UNSUPPORTED);
    fail_errno=ENODEV; CHECK(range_of(&d,CAM_PAN,&r)==CAM_E_NO_DEVICE && last_error(&d)==ENODEV);
    fail_errno=EACCES; CHECK(range_of(&d,CAM_PAN,&r)==CAM_E_PERMISSION);
    uint8_t buf[4]={};
    CHECK(!extension(&d,0,1,buf,4) && buf[0]==0x77 && buf[1]==1 && buf[2]==1);
    CHECK(extension(&d,1,1,buf,4)==CAM_E_UNSUPPORTED);
    CHECK(extension(&d,1,3,buf,4)==CAM_E_ARGUMENT);
    d.controls=1; CHECK(extension(&d,1,3,buf,3)==CAM_E_UNSUPPORTED && xu_count==1);
    d.controls=0xff; buf[0]=48; buf[1]=51; buf[2]=50;
    CHECK(!extension(&d,1,3,buf,3) && xu_count==2);
    return 0;
}

int main()
{
    int line=sdk_linux_mock_tests();
    if (line) fprintf(stderr,"Linux ioctl mock failed at line %d\n",line);
    else puts("PASS: Linux ioctl mock (no camera)");
    return line!=0;
}
