// Windows 控制传输层。独立打开时只绑定唯一的 SC2336，亦可借用宿主的 DirectShow 源。
// IAM 处理标准滑条，KS 处理工频、低亮度补偿和 XU。图表、预览和线程由宿主管理。
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dshow.h>
#include <ks.h>
#include <ksproxy.h>
#if __has_include(<vidcap.h>)
#include <vidcap.h>
#elif defined(__MINGW32__)
// 某些 Qt MinGW 套件缺少 vidcap.h。按 Windows IKsTopologyInfo 二进制顺序声明所有槽。
struct IKsTopologyInfo : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE get_NumCategories(DWORD*)=0;
    virtual HRESULT STDMETHODCALLTYPE get_Category(DWORD,GUID*)=0;
    virtual HRESULT STDMETHODCALLTYPE get_NumConnections(DWORD*)=0;
    virtual HRESULT STDMETHODCALLTYPE get_ConnectionInfo(DWORD,KSTOPOLOGY_CONNECTION*)=0;
    virtual HRESULT STDMETHODCALLTYPE get_NodeName(DWORD,WCHAR*,DWORD,DWORD*)=0;
    virtual HRESULT STDMETHODCALLTYPE get_NumNodes(DWORD*)=0;
    virtual HRESULT STDMETHODCALLTYPE get_NodeType(DWORD,GUID*)=0;
    virtual HRESULT STDMETHODCALLTYPE CreateNodeInstance(DWORD,REFIID,void**)=0;
};
__CRT_UUID_DECL(IKsTopologyInfo,0x720d4ac0,0x7533,0x11d0,0xa5,0xd6,0x28,0xdb,0x04,0xc1,0x00,0x00)
#else
#error Install the Windows SDK with vidcap.h
#endif
#include <stdlib.h>
#include "transport.h"

namespace {
const GUID systemEnumerator = {0x62be5d10,0x60eb,0x11d0,{0xbd,0x3b,0,0xa0,0xc9,0x11,0xce,0x86}};
const GUID videoCategory = {0x860bb310,0x5d01,0x11d0,{0xbd,0x3b,0,0xa0,0xc9,0x11,0xce,0x86}};
const GUID ksControl = {0x28f54685,0x06fd,0x11d2,{0xb2,0x7a,0,0xa0,0xc9,0x22,0x31,0x96}};
const GUID deviceSpecific = {0x941c7ac0,0xc559,0x11d0,{0x8a,0x2b,0,0xa0,0xc9,0x25,0x5a,0xc1}};
const GUID extension = {0x29a47c80,0xe6f3,0x4eb1,{0x9a,0x82,0x15,0xc5,0x98,0xfe,0x35,0x41}};

// 临时引用在离开函数或迭代时释放。
template<class T> struct Ref {
    T *p = nullptr;
    Ref() = default;
    Ref(const Ref &) = delete;
    Ref &operator=(const Ref &) = delete;
    ~Ref() { if (p) p->Release(); }
    void **put() { return reinterpret_cast<void **>(&p); }
};

struct KsChannel {
    DWORD support, lastFlags;
    bool ready, viaProps, scalar;
};
struct WinState {
    IAMVideoProcAmp *proc;
    IAMCameraControl *camera;
    IKsPropertySet *props;
    IKsControl *ks;
    DWORD node;
    KsChannel frequency, priority;
    HRESULT last;
    bool uninit;
};

// S_FALSE 不能当作成功回读，未识别的错误保留原 HRESULT 供调用方诊断。
int result(WinState *s, HRESULT hr) {
    s->last = hr;
    switch (hr) {
    case S_OK: return CAM_OK;
    case S_FALSE: case E_NOINTERFACE: case E_NOTIMPL:
    case HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED):
    case HRESULT_FROM_WIN32(ERROR_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_NO_MATCH): return CAM_E_UNSUPPORTED;
    case E_ACCESSDENIED: return CAM_E_PERMISSION;
    case E_OUTOFMEMORY: return CAM_E_MEMORY;
    case HRESULT_FROM_WIN32(ERROR_BUSY):
    case HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION): return CAM_E_BUSY;
    case HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED):
    case RPC_E_DISCONNECTED: return CAM_E_NO_DEVICE;
    case RPC_E_WRONG_THREAD: return CAM_E_THREAD;
    case HRESULT_FROM_WIN32(ERROR_INVALID_DATA): return CAM_E_DATA;
    default: return CAM_E_IO;
    }
}

int32_t last_error(void *ctx) { return static_cast<WinState *>(ctx)->last; }

// 只释放自己申请的引用。宿主传入的源和既有 COM 环境归宿主管理。
void close_win(void *ctx) {
    auto *s = static_cast<WinState *>(ctx);
    if (s->props) s->props->Release();
    if (s->ks) s->ks->Release();
    if (s->camera) s->camera->Release();
    if (s->proc) s->proc->Release();
    if (s->uninit) CoUninitialize();
    free(s);
}

// 允许原始 DevicePath 或包含 DirectShow 前缀的完整路径，禁止用名称或路径片段选机。
bool matches_path(const wchar_t *path, const wchar_t *wanted) {
    const wchar_t *prefix = L"@device:pnp:";
    if (!_wcsnicmp(path,prefix,wcslen(prefix))) path += wcslen(prefix);
    if (wanted && !_wcsnicmp(wanted,prefix,wcslen(prefix))) wanted += wcslen(prefix);
    const wchar_t *uvc = L"\\\\?\\usb#vid_303a&pid_8000&mi_00#";
    return !_wcsnicmp(path,uvc,wcslen(uvc)) &&
           (!wanted || CompareStringOrdinal(path,-1,wanted,-1,TRUE)==CSTR_EQUAL);
}

// 先读取设备描述，识别 USB 摄像头接口与型号，不打开候选设备的视频流。
bool matches(IMoniker *m, const wchar_t *wanted) {
    Ref<IPropertyBag> bag;
    if (m->BindToStorage(nullptr,nullptr,__uuidof(IPropertyBag),bag.put()) != S_OK) return false;
    VARIANT name;
    VariantInit(&name);
    bool model = false;
    if (bag.p->Read(L"FriendlyName",&name,nullptr)==S_OK && name.vt==VT_BSTR && name.bstrVal) {
        for (const wchar_t *p = name.bstrVal; *p; ++p) {
            if (!_wcsnicmp(p,L"SC2336",6)) { model = true; break; }
        }
    }
    VariantClear(&name);
    if (!model) return false;
    VARIANT path;
    VariantInit(&path);
    bool matched;
    if (bag.p->Read(L"DevicePath",&path,nullptr)==S_OK && path.vt==VT_BSTR && path.bstrVal) {
        matched = matches_path(path.bstrVal,wanted);
    } else {
        LPOLESTR display = nullptr;
        matched = m->GetDisplayName(nullptr,nullptr,&display)==S_OK && display && matches_path(display,wanted);
        CoTaskMemFree(display);
    }
    VariantClear(&path);
    return matched;
}

// 枚举结束才绑定唯一匹配的源。多机时调用方必须明确指定完整路径。
int find_source(WinState *s, const wchar_t *wanted, Ref<IBaseFilter> &source) {
    Ref<ICreateDevEnum> factory;
    HRESULT hr = CoCreateInstance(systemEnumerator,nullptr,CLSCTX_INPROC_SERVER,
                                  __uuidof(ICreateDevEnum),factory.put());
    if (hr!=S_OK) return result(s,hr);
    Ref<IEnumMoniker> devices;
    hr = factory.p->CreateClassEnumerator(videoCategory,&devices.p,0);
    if (hr==S_FALSE) return CAM_E_NO_DEVICE;
    if (hr!=S_OK) return result(s,hr);
    Ref<IMoniker> chosen;
    for (;;) {
        Ref<IMoniker> item;
        hr = devices.p->Next(1,&item.p,nullptr);
        if (hr==S_FALSE) break;
        if (hr!=S_OK) return result(s,hr);
        if (!matches(item.p,wanted)) continue;
        if (chosen.p) return CAM_E_MULTIPLE;
        chosen.p = item.p;
        item.p = nullptr;
    }
    if (!chosen.p) return CAM_E_NO_DEVICE;
    return result(s,chosen.p->BindToObject(nullptr,nullptr,__uuidof(IBaseFilter),source.put()));
}

// XU 读回长度必须精确匹配。写入只发送一次，实际效果由公共层回读。
int transfer_xu(void *ctx, int write, int selector, uint8_t *data, int n) {
    auto *s = static_cast<WinState *>(ctx);
    static const uint8_t sizes[] = {0,4,4,3,1,4,4,4,1};
    if (!data || selector<1 || selector>8 || sizes[selector]!=n) return CAM_E_ARGUMENT;
    if (write && selector!=3 && !(selector==4 && data[0]==1)) return CAM_E_ARGUMENT;
    KSP_NODE req = {};
    static_assert(sizeof(req)==32,"KS node layout");
    req.Property.Set = extension;
    req.Property.Id = selector;
    req.Property.Flags = KSPROPERTY_TYPE_TOPOLOGY | (write ? KSPROPERTY_TYPE_SET : KSPROPERTY_TYPE_GET);
    req.NodeId = s->node;
    ULONG copied = 0;
    HRESULT hr = s->ks->KsProperty(&req.Property,sizeof(req),data,n,&copied);
    if (hr==S_OK && !write && copied!=static_cast<ULONG>(n)) hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    return result(s,hr);
}

// Windows 动态分配 KS 节点号。对宿主传入的源也只读探测 XU4 和 XU5，避免误写其他设备。
int attach(WinState *s, IBaseFilter *source) {
    Ref<IKsTopologyInfo> topo;
    HRESULT hr = source->QueryInterface(__uuidof(IKsTopologyInfo),topo.put());
    if (hr!=S_OK) return result(s,hr);
    hr = source->QueryInterface(ksControl,reinterpret_cast<void **>(&s->ks));
    if (hr!=S_OK) return result(s,hr);
    DWORD count = 0, found = MAXDWORD;
    hr = topo.p->get_NumNodes(&count);
    if (hr!=S_OK) return result(s,hr);
    if (count>256) return CAM_E_DATA;
    int failure = CAM_E_UNSUPPORTED;
    for (DWORD i=0; i<count; ++i) {
        GUID type = {};
        hr = topo.p->get_NodeType(i,&type);
        if (hr!=S_OK) return result(s,hr);
        if (!IsEqualGUID(type,deviceSpecific) && !IsEqualGUID(type,extension)) continue;
        s->node = i;
        uint8_t code = 255, profile[4] = {};
        failure = transfer_xu(s,0,4,&code,1);
        if (failure!=CAM_OK) continue;
        if (code!=0) { failure = CAM_E_DATA; continue; }
        failure = transfer_xu(s,0,5,profile,4);
        if (failure!=CAM_OK) continue;
        if (found!=MAXDWORD) return CAM_E_MULTIPLE;
        found = i;
    }
    if (found==MAXDWORD) return failure;
    s->node = found;
    hr = source->QueryInterface(__uuidof(IAMVideoProcAmp),reinterpret_cast<void **>(&s->proc));
    if (hr!=S_OK) return result(s,hr);
    hr = source->QueryInterface(__uuidof(IAMCameraControl),reinterpret_cast<void **>(&s->camera));
    if (hr!=S_OK) return result(s,hr);
    // 属性集接口可选，缺少时通过已取得的 IKsControl 读写。
    source->QueryInterface(__uuidof(IKsPropertySet),reinterpret_cast<void **>(&s->props));
    return result(s,S_OK);
}

// 工频与低照度对应的 KS 属性在 x86 和 x64 下均传入完整的 40 字节结构。
struct alignas(8) KsValue {
    KSPROPERTY property;
    LONG value;
    ULONG flags, caps;
};
static_assert(sizeof(KsValue)==40,"KS property layout");

// 低照度驱动也可能只返回 4 字节。首次确认格式后，后续 SET 使用同一格式和通道。
int ks_request(WinState *s, KsChannel &ch, bool low, bool write, LONG &v) {
    const GUID &set = low ? __uuidof(IAMCameraControl) : __uuidof(IAMVideoProcAmp);
    DWORD id = low ? 19 : 13;
    KsValue input = {};
    input.property.Set = set;
    input.property.Id = id;
    input.property.Flags = write ? KSPROPERTY_TYPE_SET : KSPROPERTY_TYPE_GET;
    input.value = write ? v : -1;
    input.flags = write ? (ch.lastFlags ? ch.lastFlags : 2) : 0;
    KsValue data = input;
    if (ch.scalar) data.property.Set.Data1 = static_cast<DWORD>(input.value);
    DWORD count = 0, length = ch.scalar ? sizeof(DWORD) : sizeof(data);
    HRESULT hr;
    if (ch.viaProps) {
        if (write && !(ch.support & 2)) return result(s,E_NOTIMPL);
        hr = write ? s->props->Set(set,id,&input,sizeof(input),&data,length)
                   : s->props->Get(set,id,&input,sizeof(input),&data,length,&count);
    } else {
        hr = s->ks->KsProperty(&input.property,sizeof(input),&data,length,&count);
    }
    if (hr!=S_OK || write) return result(s,hr);
    bool scalar = low && count==sizeof(DWORD);
    if (scalar) {
        data.value = static_cast<LONG>(data.property.Set.Data1);
        data.flags = 0;
    } else if (count<32 || count>length) return result(s,HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
    if (data.value<0 || data.value>(low ? 1 : 2) ||
        (data.flags!=0 && data.flags!=2 && !(low && data.flags==1)))
        return result(s,HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
    ch.scalar = scalar;
    ch.lastFlags = data.flags;
    ch.ready = true;
    v = data.value;
    return result(s,S_OK);
}

// 只有首次 GET 可以尝试不同的 KS 接口，不重发 SET。
int ks_read(WinState *s, bool low, LONG &v) {
    KsChannel &ch = low ? s->priority : s->frequency;
    if (!ch.ready && s->props) {
        const GUID &set = low ? __uuidof(IAMCameraControl) : __uuidof(IAMVideoProcAmp);
        if (s->props->QuerySupported(set,low ? 19 : 13,&ch.support)==S_OK && (ch.support & 1)) {
            ch.viaProps = true;
            if (ks_request(s,ch,low,false,v)==CAM_OK) return CAM_OK;
            ch.viaProps = false;
        }
    }
    return ks_request(s,ch,low,false,v);
}

// 左段为 VideoProcAmp，跳过 ColorEnable。右段为 CameraControl，按 SDK 的公开 ID 排列。
const LONG iamId[] = {0,1,2,3,4,5,7,8,9, 4,3,0,1,2};
static_assert(sizeof(iamId)/sizeof(iamId[0])==CAM_FREQUENCY,"IAM control ordering");

// 检查驱动是否提供手动控制。自动低照度允许读到 -4，手动曝光上限仍为 -5。
int get_range(void *ctx, int id, CameraRange *out) {
    auto *s = static_cast<WinState *>(ctx);
    if (id>=CAM_FREQUENCY) {
        LONG v = 0;
        bool low = id==CAM_LOW_LIGHT;
        int rc = ks_read(s,low,v);
        if (rc==CAM_OK) *out = CameraRange{0,low ? 1 : 2,1,low ? 0 : 1,0};
        return rc;
    }
    LONG lo=0, hi=0, step=0, initial=0, caps=0;
    HRESULT hr = id<CAM_EXPOSURE
        ? s->proc->GetRange(iamId[id],&lo,&hi,&step,&initial,&caps)
        : s->camera->GetRange(iamId[id],&lo,&hi,&step,&initial,&caps);
    if (hr!=S_OK) return result(s,hr);
    if (!(caps & 2)) return result(s,E_NOTIMPL);
    if (id==CAM_EXPOSURE && hi==-4) hi = -5;
    *out = CameraRange{int32_t(lo),int32_t(hi),int32_t(step),int32_t(initial),int32_t(caps & 1)};
    return result(s,S_OK);
}

// 只交付成功回读的值，自动运行时的实时值由宿主按需轮询。
int get_value(void *ctx, int id, int32_t *value, int32_t *automatic) {
    auto *s = static_cast<WinState *>(ctx);
    LONG v = 0, flags = 2;
    if (id>=CAM_FREQUENCY) {
        int rc = ks_read(s,id==CAM_LOW_LIGHT,v);
        if (rc!=CAM_OK) return rc;
    } else {
        HRESULT hr = id<CAM_EXPOSURE ? s->proc->Get(iamId[id],&v,&flags)
                                     : s->camera->Get(iamId[id],&v,&flags);
        if (hr!=S_OK) return result(s,hr);
        if (flags!=1 && flags!=2) return result(s,HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
    }
    *value = v;
    *automatic = flags==1;
    return result(s,S_OK);
}

// 仅提交一次参数，回读和超时在公共层处理。
int set_value(void *ctx, int id, int32_t value, int32_t automatic) {
    auto *s = static_cast<WinState *>(ctx);
    if (id>=CAM_FREQUENCY) {
        bool low = id==CAM_LOW_LIGHT;
        LONG current = 0, target = value;
        int rc = ks_read(s,low,current);
        if (rc!=CAM_OK || current==target) return rc;
        return ks_request(s,low ? s->priority : s->frequency,low,true,target);
    }
    LONG flags = automatic ? 1 : 2;
    return result(s,id<CAM_EXPOSURE ? s->proc->Set(iamId[id],value,flags)
                                    : s->camera->Set(iamId[id],value,flags));
}
} // namespace

// 仅 Camera_Open 枚举。借用源时跳过枚举，兼容宿主已经初始化的 STA 或 MTA。
int platform_open(Transport *out, const char *device, void *source) {
    wchar_t path[2048];
    if (device && !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,device,-1,path,2048))
        return CAM_E_ARGUMENT;
    auto *s = static_cast<WinState *>(calloc(1,sizeof(WinState)));
    if (!s) return CAM_E_MEMORY;
    HRESULT hr = CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    s->uninit = SUCCEEDED(hr);
    int rc = CAM_OK;
    if (FAILED(hr) && hr!=RPC_E_CHANGED_MODE) rc = result(s,hr);
    else if (source) rc = attach(s,static_cast<IBaseFilter *>(source));
    else {
        Ref<IBaseFilter> owned;
        rc = find_source(s,device ? path : nullptr,owned);
        if (rc==CAM_OK) rc = attach(s,owned.p);
    }
    if (rc!=CAM_OK) {
        close_win(s);
        return rc;
    }
    *out = Transport{s,get_range,get_value,set_value,transfer_xu,close_win,last_error};
    return CAM_OK;
}

