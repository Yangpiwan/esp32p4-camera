// Linux 桌面端只持有控制用的 V4L2 描述符。视频流由宿主管理。
// 设备身份、可用属性和扩展单元均在本次连接查询。没有映射的属性返回不支持。
#if defined(__linux__) && !defined(__ANDROID__) && !defined(SC2336_USB_ONLY)
#include "transport.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/video.h>
#include <linux/uvcvideo.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace {
struct LinuxDevice {
    int fd;
    int last_error;
    uint8_t unit, controls;
};

static const uint32_t ids[] = {
    V4L2_CID_BRIGHTNESS, V4L2_CID_CONTRAST, V4L2_CID_HUE, V4L2_CID_SATURATION,
    V4L2_CID_SHARPNESS, V4L2_CID_GAMMA, V4L2_CID_WHITE_BALANCE_TEMPERATURE,
    V4L2_CID_BACKLIGHT_COMPENSATION, V4L2_CID_GAIN, V4L2_CID_EXPOSURE_ABSOLUTE,
    V4L2_CID_ZOOM_ABSOLUTE, V4L2_CID_PAN_ABSOLUTE, V4L2_CID_TILT_ABSOLUTE,
    V4L2_CID_ROTATE, V4L2_CID_POWER_LINE_FREQUENCY, V4L2_CID_EXPOSURE_AUTO_PRIORITY
};
static_assert(sizeof(ids)/sizeof(ids[0]) == CAM_CONTROL_COUNT, "control ids");

// 只有内核返回的 errno 进入 last_error。参数与协议校验由 SDK 错误码表达。
static int translate(int e)
{
    switch (e) {
        case EACCES: case EPERM: return CAM_E_PERMISSION;
        case ENOENT: case ENXIO: case ENODEV: return CAM_E_NO_DEVICE;
        case ENOTTY: case EINVAL: case EOPNOTSUPP: return CAM_E_UNSUPPORTED;
        case EBUSY: case EAGAIN: return CAM_E_BUSY;
        case ERANGE: return CAM_E_RANGE;
        case ENOMEM: return CAM_E_MEMORY;
        case ENOBUFS: case EPROTO: case EOVERFLOW: return CAM_E_DATA;
        default: return CAM_E_IO;
    }
}

// ioctl 成功由驱动保证长度。UVCIOC_CTRL_QUERY 使用协议表规定的长度。
static int request(LinuxDevice *d, unsigned long op, void *data)
{
    int rc;
    do { rc=ioctl(d->fd, op, data); } while (rc<0 && errno==EINTR);
    d->last_error=rc<0 ? errno : 0;
    return rc<0 ? translate(d->last_error) : CAM_OK;
}

// 只匹配当前配置下视频控制接口的 XU，不能把流接口的同类子描述符当作 XU。
static int find_xu(const uint8_t *p, size_t bytes, unsigned active, LinuxDevice *d)
{
    static const uint8_t guid[16]={0x80,0x7c,0xa4,0x29,0xf3,0xe6,0xb1,0x4e,
                                    0x9a,0x82,0x15,0xc5,0x98,0xfe,0x35,0x41};
    bool configuration=false, vc=false;
    uint8_t unit=0, controls=0;
    while (bytes) {
        if (bytes<2 || p[0]<2 || p[0]>bytes) return CAM_E_DATA;
        const unsigned len=p[0];
        if (p[1]==2) {
            if (len<9) return CAM_E_DATA;
            configuration=p[5]==active;
            vc=false;
        } else if (p[1]==4) {
            if (len<9) return CAM_E_DATA;
            vc=configuration && p[5]==14 && p[6]==1;
        } else if (vc && p[1]==0x24 && len>=3 && p[2]==UVC_VC_EXTENSION_UNIT) {
            if (len<24) return CAM_E_DATA;
            if (!memcmp(p+4,guid,sizeof(guid))) {
                const unsigned size_at=22u+p[21];
                if (!p[3] || !p[21] || size_at>=len || !p[size_at] ||
                    size_at+2u+p[size_at]>len || !p[20]) return CAM_E_DATA;
                if (unit) return CAM_E_MULTIPLE;
                unit=p[3];
                controls=p[size_at+1];
            }
        }
        bytes-=len;
        p+=len;
    }
    if (!unit || !controls) return CAM_E_UNSUPPORTED;
    d->unit=unit;
    d->controls=controls;
    return CAM_OK;
}

// 仅接受 /dev/videoN 的节点名，不把传入字符串拼成任意 sysfs 路径。
static bool video_name(const char *name)
{
    if (strncmp(name,"video",5) || !name[5]) return false;
    for (size_t i=5; name[i]; ++i)
        if (i>=15 || name[i]<'0' || name[i]>'9') return false;
    return true;
}

// sysfs 可能分段返回二进制描述符。到达容量上限时明确报错，避免使用截断内容。
static int read_attr(const char *name, const char *field, void *buf, size_t capacity, size_t *count)
{
    char path[192];
    int n=snprintf(path,sizeof(path),"/sys/class/video4linux/%s/%s",name,field);
    if (n<0 || n>=(int)sizeof(path)) return CAM_E_ARGUMENT;
    int fd=open(path,O_RDONLY|O_CLOEXEC);
    if (fd<0) return translate(errno);
    size_t used=0;
    int rc=CAM_OK;
    while (used<capacity) {
        ssize_t got=read(fd,(uint8_t*)buf+used,capacity-used);
        if (got<0 && errno==EINTR) continue;
        if (got<0) { rc=translate(errno); break; }
        if (!got) break;
        used+=(size_t)got;
    }
    close(fd);
    *count=used;
    return used==capacity ? CAM_E_DATA : rc;
}

static int text_attr(const char *name, const char *field, char (&buf)[128])
{
    size_t size=0;
    int rc=read_attr(name,field,buf,sizeof(buf),&size);
    if (rc) return rc;
    while (size && (buf[size-1]=='\r' || buf[size-1]=='\n')) --size;
    if (!size || memchr(buf,0,size)) return CAM_E_DATA;
    buf[size]=0;
    return CAM_OK;
}

// 先查 USB 身份再打开视频节点，防止误选普通摄像头、维护通道或元数据节点。
static int probe(const char *name, LinuxDevice *d)
{
    char buf[128];
    const char *fields[]={"device/../idVendor","device/../idProduct","device/../product"};
    const char *want[]={"303a","8000","Function EV SC2336 USB Camera"};
    for (int i=0;i<3;++i) {
        int rc=text_attr(name,fields[i],buf);
        if (rc) return rc;
        if (strcmp(buf,want[i])) return CAM_E_NO_DEVICE;
    }
    int rc=text_attr(name,"device/../bConfigurationValue",buf);
    if (rc) return rc;
    char *end=nullptr;
    unsigned long active=strtoul(buf,&end,10);
    if (*end || active==0 || active>255) return CAM_E_DATA;
    // 针对本设备单配置，允许 64 KiB 描述符和一个设备描述符。
    const size_t limit=65536+18;
    uint8_t *bytes=(uint8_t*)malloc(limit);
    if (!bytes) return CAM_E_MEMORY;
    size_t size=0;
    rc=read_attr(name,"device/../descriptors",bytes,limit,&size);
    if (!rc) rc=find_xu(bytes,size,(unsigned)active,d);
    free(bytes);
    if (rc) return rc;
    char path[32];
    snprintf(path,sizeof(path),"/dev/%s",name);
    d->fd=open(path,O_RDWR|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
    if (d->fd<0) return translate(errno);
    struct stat st={};
    v4l2_capability caps={};
    rc=text_attr(name,"dev",buf);
    if (!rc && fstat(d->fd,&st)) rc=translate(errno);
    if (!rc) {
        char number[48];
        snprintf(number,sizeof(number),"%u:%u",major(st.st_rdev),minor(st.st_rdev));
        if (!S_ISCHR(st.st_mode) || strcmp(number,buf)) rc=CAM_E_NO_DEVICE;
    }
    if (!rc) rc=request(d,VIDIOC_QUERYCAP,&caps);
    const uint32_t flags=(caps.capabilities&V4L2_CAP_DEVICE_CAPS) ? caps.device_caps : caps.capabilities;
    if (!rc && (strncmp((char*)caps.driver,"uvcvideo",sizeof(caps.driver)) ||
                !(flags&V4L2_CAP_VIDEO_CAPTURE))) rc=CAM_E_NO_DEVICE;
    if (rc) { close(d->fd); d->fd=-1; }
    return rc;
}

// 未指定路径时要求恰好一台可识别的设备。跳过无关硬件，不用首个摄像头兜底。
static int choose(const char *path, LinuxDevice *found)
{
    if (path) {
        if (strncmp(path,"/dev/",5) || !video_name(path+5)) return CAM_E_ARGUMENT;
        return probe(path+5,found);
    }
    DIR *dir=opendir("/sys/class/video4linux");
    if (!dir) return translate(errno);
    int result=CAM_E_NO_DEVICE;
    for (;;) {
        errno=0;
        dirent *entry=readdir(dir);
        if (!entry) {
            if (errno) result=translate(errno);
            break;
        }
        if (!video_name(entry->d_name)) continue;
        LinuxDevice candidate={-1,0,0,0};
        int rc=probe(entry->d_name,&candidate);
        if (rc) {
            if (rc!=CAM_E_NO_DEVICE && result==CAM_E_NO_DEVICE) result=rc;
            continue;
        }
        if (found->fd>=0) {
            close(candidate.fd);
            result=CAM_E_MULTIPLE;
            break;
        }
        *found=candidate;
        result=CAM_OK;
    }
    closedir(dir);
    if (result && found->fd>=0) { close(found->fd); found->fd=-1; }
    return result;
}

static uint32_t mode_id(int id)
{
    if (id==CAM_WB) return V4L2_CID_AUTO_WHITE_BALANCE;
    if (id==CAM_EXPOSURE) return V4L2_CID_EXPOSURE_AUTO;
    return 0;
}

// 等价曝光按最接近的 log2 档位返回。固定光圈自动模式的 V4L2 菜单编号是 3。
static const int32_t exposure_ticks[]={5,10,20,39,78,156,313,625};
static int from_native(int id, int32_t raw, int32_t *value)
{
    if (id==CAM_PAN || id==CAM_TILT) {
        if (raw%3600) return CAM_E_DATA;
        *value=raw/3600;
    } else if (id==CAM_EXPOSURE) {
        if (raw<3 || raw>665) return CAM_E_DATA;
        int pos=0;
        while (pos<7 && raw*raw>exposure_ticks[pos]*exposure_ticks[pos+1]) ++pos;
        *value=pos-11;
    } else {
        *value=raw;
    }
    return CAM_OK;
}

// 内核未公布的功能返回 UNSUPPORTED。尤其是部分 uvcvideo 没有映射滚转角。
static int range_of(void *ctx, int id, CameraRange *out)
{
    if ((unsigned)id>=CAM_CONTROL_COUNT || !out) return CAM_E_ARGUMENT;
    LinuxDevice *d=(LinuxDevice*)ctx;
    v4l2_queryctrl q={};
    q.id=ids[id];
    int rc=request(d,VIDIOC_QUERYCTRL,&q);
    if (rc) return rc;
    if (q.flags&V4L2_CTRL_FLAG_DISABLED) return CAM_E_UNSUPPORTED;
    CameraRange r={q.minimum,q.maximum,q.step,q.default_value,0};
    if (id==CAM_EXPOSURE) {
        if (q.minimum>5 || q.maximum<313 || q.step!=1) return CAM_E_UNSUPPORTED;
        r.min_value=-11;
        r.max_value=-5;
    } else if (id==CAM_PAN || id==CAM_TILT) {
        if (from_native(id,q.minimum,&r.min_value) || from_native(id,q.maximum,&r.max_value) ||
            from_native(id,q.step,&r.step)) return CAM_E_DATA;
    } else if (id==CAM_ROLL && (q.minimum!=-180 || q.maximum!=180)) {
        return CAM_E_UNSUPPORTED;
    }
    if (from_native(id,q.default_value,&r.default_value) || r.step<1 ||
        r.default_value<r.min_value || r.default_value>r.max_value) return CAM_E_DATA;
    if (mode_id(id)) {
        v4l2_queryctrl mode={};
        mode.id=mode_id(id);
        rc=request(d,VIDIOC_QUERYCTRL,&mode);
        if (rc) return rc;
        if (mode.flags&V4L2_CTRL_FLAG_DISABLED) return CAM_E_UNSUPPORTED;
        r.supports_auto=1;
        d->last_error=0;
    }
    *out=r;
    return CAM_OK;
}

// 不把另一种自动模式误报为本板支持的 AE，模式或属性失败时不提交部分结果。
static int mode_of(LinuxDevice *d, int id, int32_t *automatic)
{
    *automatic=0;
    if (!mode_id(id)) return CAM_OK;
    v4l2_control c={mode_id(id),0};
    int rc=request(d,VIDIOC_G_CTRL,&c);
    if (rc) return rc;
    const int off=id==CAM_EXPOSURE ? (int)V4L2_EXPOSURE_MANUAL : 0;
    const int on=id==CAM_EXPOSURE ? (int)V4L2_EXPOSURE_APERTURE_PRIORITY : 1;
    if (c.value!=off && c.value!=on) return CAM_E_DATA;
    *automatic=c.value==on;
    return CAM_OK;
}

static int read_control(void *ctx, int id, int32_t *value, int32_t *automatic)
{
    if ((unsigned)id>=CAM_CONTROL_COUNT || !value || !automatic) return CAM_E_ARGUMENT;
    LinuxDevice *d=(LinuxDevice*)ctx;
    int32_t mode;
    int rc=mode_of(d,id,&mode);
    if (rc) return rc;
    v4l2_control c={ids[id],0};
    rc=request(d,VIDIOC_G_CTRL,&c);
    if (!rc && id==CAM_EXPOSURE && !mode && c.value>331) return CAM_E_DATA;
    if (!rc) rc=from_native(id,c.value,value);
    if (!rc) *automatic=mode;
    return rc;
}

// 手动写入先取消同一属性的自动模式。后续写入失败可能已切为手动，宿主须重读。
static int write_control(void *ctx, int id, int32_t value, int32_t automatic)
{
    if ((unsigned)id>=CAM_CONTROL_COUNT || (unsigned)automatic>1) return CAM_E_ARGUMENT;
    if (automatic && !mode_id(id)) return CAM_E_UNSUPPORTED;
    LinuxDevice *d=(LinuxDevice*)ctx;
    CameraRange r={};
    int rc=range_of(ctx,id,&r);
    if (rc) return rc;
    if (!automatic && (value<r.min_value || value>r.max_value ||
        ((int64_t)value-r.min_value)%r.step)) return CAM_E_RANGE;
    if (mode_id(id) && !r.supports_auto) return CAM_E_UNSUPPORTED;
    if (r.supports_auto) {
        int32_t current;
        rc=mode_of(d,id,&current);
        if (rc) return rc;
        if (current!=automatic) {
            v4l2_control c={mode_id(id),automatic};
            if (id==CAM_EXPOSURE)
                c.value=automatic ? V4L2_EXPOSURE_APERTURE_PRIORITY : V4L2_EXPOSURE_MANUAL;
            rc=request(d,VIDIOC_S_CTRL,&c);
            if (rc) return rc;
        }
        if (automatic) return CAM_OK;
    }
    v4l2_control c={ids[id],value};
    if (id==CAM_PAN || id==CAM_TILT) c.value=value*3600;
    if (id==CAM_EXPOSURE) c.value=exposure_ticks[value+11];
    return request(d,VIDIOC_S_CTRL,&c);
}

// 不注册系统级 XU 映射。按声明的权限、精确长度和单元 ID 向当前视频节点发送请求。
static int extension(void *ctx, int writing, int selector, uint8_t *data, int n)
{
    static const uint8_t lengths[]={0,4,4,3,1,4,4,4,1};
    LinuxDevice *d=(LinuxDevice*)ctx;
    if (!data || (unsigned)writing>1) return CAM_E_ARGUMENT;
    if (selector<1 || selector>8 || !(d->controls&(1u<<(selector-1)))) return CAM_E_UNSUPPORTED;
    if (lengths[selector]!=n) return CAM_E_ARGUMENT;
    if (writing && selector!=3 && selector!=4) return CAM_E_UNSUPPORTED;
    uvc_xu_control_query q={};
    q.unit=d->unit;
    q.selector=(uint8_t)selector;
    q.query=writing ? UVC_SET_CUR : UVC_GET_CUR;
    q.data=data;
    q.size=(uint16_t)n;
    return request(d,UVCIOC_CTRL_QUERY,&q);
}

static int32_t last_error(void *ctx) { return ((LinuxDevice*)ctx)->last_error; }

static void close_device(void *ctx)
{
    LinuxDevice *d=(LinuxDevice*)ctx;
    close(d->fd);
    free(d);
}
} // namespace

int platform_open(Transport *out, const char *device, void *source)
{
    if (!out) return CAM_E_ARGUMENT;
    *out={};
    if (source) return CAM_E_UNSUPPORTED;
    LinuxDevice *d=(LinuxDevice*)calloc(1,sizeof(*d));
    if (!d) return CAM_E_MEMORY;
    d->fd=-1;
    int rc=choose(device,d);
    if (rc) { free(d); return rc; }
    *out={d,range_of,read_control,write_control,extension,close_device,last_error};
    return CAM_OK;
}
#endif
