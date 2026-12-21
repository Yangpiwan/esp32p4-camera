// Android 宿主提供已授权的 USB 连接，JNI 仅在当前调用期间同步借用。
// 先核对设备和当前 VC 拓扑，再交给 SDK 读取或写入单个控制项。
#include <jni.h>
#include <stddef.h>
#include "SC2336_Camera.h"

namespace {
// 限定配套 P4 固件的单配置、CT1 → PU3 → XU4，不能误认视频流接口的描述符。
bool verify(const uint8_t *p, size_t n, int vc) {
    static const uint8_t guid[] = {0x80,0x7c,0xa4,0x29,0xf3,0xe6,0xb1,0x4e,
                                   0x9a,0x82,0x15,0xc5,0x98,0xfe,0x35,0x41};
    if (n<27 || p[0]!=18 || p[1]!=1 || p[8]!=0x3a || p[9]!=0x30 ||
        p[10]!=0 || p[11]!=0x80 || p[17]!=1) return false;
    p+=18;
    n-=18;
    if (p[0]!=9 || p[1]!=2 || size_t(p[2]+256*p[3])!=n) return false;
    p+=9;
    n-=9;
    bool active=false, found=false, camera=false, proc=false, xu=false;
    while (n) {
        if (n<2 || p[0]<2 || p[0]>n || p[1]==2) return false;
        size_t len=p[0];
        if (p[1]==4) {
            if (len<9) return false;
            active=p[2]==vc && p[3]==0 && p[5]==14 && p[6]==1;
            if (active && found) return false;
            found |= active;
        } else if (active && p[1]==0x24) {
            if (len<3) return false;
            if (p[2]==2) {
                if (camera || len<15 || p[3]!=1 || p[4]!=1 || p[5]!=2) return false;
                camera=true;
            } else if (p[2]==5) {
                if (proc || len<10 || p[3]!=3 || p[4]!=1) return false;
                proc=true;
            } else if (p[2]==6) {
                if (xu || len<26 || p[3]!=4 ||
                    p[20]!=8 || p[21]!=1 || p[22]!=3 || p[23]!=1 || p[24]!=0xff) return false;
                for (size_t i=0; i<sizeof(guid); ++i) if (p[4+i]!=guid[i]) return false;
                xu=true;
            }
        }
        p+=len;
        n-=len;
    }
    return camera && proc && xu;
}

struct Bridge {
    JNIEnv *env;
    jobject connection;
    jmethodID method;
};

// 原样返回 USB 实际字节数。短包由 SDK 判为 CAM_E_DATA，负值为 CAM_E_IO。
// Java 异常保留到 JNI 返回，失败时不复制输入缓冲区也不重发 SET。
int32_t CAM_CALL transfer(void *user, uint8_t type, uint8_t request, uint16_t value,
                          uint16_t index, uint8_t *bytes, uint16_t n, uint32_t timeout) {
    auto *b=static_cast<Bridge *>(user);
    JNIEnv *env=b->env;
    if (!timeout || timeout>INT32_MAX || env->ExceptionCheck()) return -1;
    jbyteArray data=env->NewByteArray(n);
    if (!data) return -1;
    bool read=(type & 0x80)!=0;
    if (!read) env->SetByteArrayRegion(data,0,n,reinterpret_cast<const jbyte *>(bytes));
    jint got=-1;
    if (!env->ExceptionCheck()) {
        got=env->CallIntMethod(b->connection,b->method,jint(type),jint(request),jint(value),
                               jint(index),data,jint(n),jint(timeout));
        if (!env->ExceptionCheck() && read && got==n)
            env->GetByteArrayRegion(data,0,n,reinterpret_cast<jbyte *>(bytes));
    }
    env->DeleteLocalRef(data);
    return env->ExceptionCheck() ? -1 : got;
}
} // namespace

// 连接、JNI 局部引用和回调仅在这次调用中有效，退出前关闭 SDK 句柄。
extern "C" JNIEXPORT jint JNICALL Java_example_sc2336_Sc2336_control(
    JNIEnv *env, jclass, jobject connection, jbyteArray raw, jint vc, jint operation,
    jint id, jint value, jint extra, jintArray output) {
    int count=operation==4 ? 5 : operation==7 ? 3 : 2;
    if (!connection || !raw || !output || vc<0 || vc>255 || env->GetArrayLength(output)<count)
        return CAM_E_ARGUMENT;
    jsize len=env->GetArrayLength(raw);
    jbyte *data=env->GetByteArrayElements(raw,nullptr);
    if (!data) return CAM_E_MEMORY;
    bool ok=verify(reinterpret_cast<const uint8_t *>(data),len,vc);
    env->ReleaseByteArrayElements(raw,data,JNI_ABORT);
    if (!ok) return CAM_E_NO_DEVICE;
    jclass cls=env->GetObjectClass(connection);
    if (!cls) return CAM_E_IO;
    jmethodID method=env->GetMethodID(cls,"controlTransfer","(IIII[BII)I");
    if (!method) return CAM_E_UNSUPPORTED;
    Bridge bridge{env,connection,method};
    CameraHandle camera=nullptr;
    int rc=Camera_OpenUvc(transfer,&bridge,uint8_t(vc),&camera);
    if (rc) return rc;
    int32_t a=0,b=0,c=0;
    CameraRange range{};
    uint32_t flags=0;
    switch (operation) {
        case 0: rc=Camera_Get(camera,id,&a,&b); break;
        case 1: rc=Camera_GetTemperature(camera,&a,&b); break;
        case 2: rc=Camera_Set(camera,id,value); break;
        case 3: rc=Camera_SetAuto(camera,id,value); break;
        case 4: rc=Camera_GetRange(camera,id,&range); break;
        case 5: rc=Camera_SetColorEnabled(camera,value); break;
        case 6: rc=Camera_GetLastSaturation(camera,&a); break;
        case 7: rc=Camera_GetRGB(camera,&a,&b,&c); break;
        case 8: rc=Camera_SetRGB(camera,id,value,extra); break;
        case 9: rc=Camera_GetVoltage(camera,&a,&b); break;
        case 10: rc=Camera_GetCurrent(camera,&a,&b); break;
        case 11: rc=Camera_GetPersistence(camera,&flags); a=int32_t(flags); break;
        case 12: rc=Camera_GetNotificationCounts(camera,&a,&b); break;
        case 13: rc=Camera_ResetPage(camera,id); break;
        case 14: rc=Camera_RestoreDefaults(camera); break;
        case 15: rc=Camera_ToSlider(camera,id,value,&a); break;
        case 16: rc=Camera_FromSlider(camera,id,value,&a); break;
        default: rc=CAM_E_ARGUMENT; break;
    }
    int closed=Camera_Close(camera);
    if (!env->ExceptionCheck()) {
        const jint result[]={jint(a),jint(b),jint(c)};
        const jint limits[]={jint(range.min_value),jint(range.max_value),jint(range.step),
                             jint(range.default_value),jint(range.supports_auto)};
        env->SetIntArrayRegion(output,0,count,operation==4 ? limits : result);
    }
    return rc ? rc : closed;
}
