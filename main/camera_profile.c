/* 从 UVC 和 RGB 接口接收已经生效的设置。静置 1.2 秒后把同一份配置写入 NVS。
 * 每个场景使用独立键 IQ_KEY，切换固件不串用校色。只写 sc2336_iq 命名空间。读取、格式或提交出错时不擦除整个分区。 */
#include "camera_profile.h"
#include "camera_iq.h"
#include <stddef.h>
#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_rom_crc.h"
#include "esp_log.h"

typedef struct {
    uint32_t magic;
    int32_t value[IQ_COUNT];
    uint8_t rgb[3], schema;
    uint32_t crc;
} record_t;
static nvs_handle_t store;
static record_t last;
/* 单独的 NVS 键使 v1.7.1 的校色记录保持兼容，读回校验两项都成功才清除脏位。 */
#define METER_KEY IQ_KEY "_ae"
static uint8_t last_meter=CAMERA_METER_DEFAULT;
static SemaphoreHandle_t lock;
static TickType_t changed;
static atomic_uint flags;
static bool frozen,available;
static unsigned retries,revision;
uint32_t profile_flags(void) { return atomic_load(&flags); }
static uint32_t crc(const record_t *r)
{
    return esp_rom_crc32_le(0,(const uint8_t *)r,offsetof(record_t,crc));
}
static bool valid(const record_t *r)
{
    if (r->magic!=0x53434951 || r->schema!=1 || r->crc!=crc(r)) return false;
    for (int i=0;i<IQ_COUNT;i++) if (!camera_iq_valid(i,r->value[i])) return false;
    for (int i=0;i<3;i++) if (r->rgb[i]>100) return false;
    return true;
}
static bool apply(record_t *r)
{
    int32_t *v=r->value;
    const int order[]={IQ_LIGHT,IQ_CONTRAST,IQ_SAT,IQ_SHARP,IQ_HUE,IQ_GAMMA,IQ_AE,IQ_AWB,IQ_WB,IQ_EXPOSURE,IQ_GAIN};
    for (int j=0;j<sizeof(order)/sizeof(order[0]);j++) {
        int i=order[j];
        if ((i==IQ_WB && v[IQ_AWB]) || ((i==IQ_EXPOSURE || i==IQ_GAIN) && v[IQ_AE]!=1)) continue;
        if (camera_iq_access(i,true,&v[i])) return false;
    }
    return camera_rgb(r->rgb,true)==IQ_OK;
}

/* 维护模式和最后一次参数修改互斥，保存未结束时拒绝开始更新。 */
bool profile_pause(void)
{
    if (!lock || !xSemaphoreTake(lock,pdMS_TO_TICKS(150))) return false;
    bool ok=!frozen && !(flags & PROFILE_DIRTY);
    if (ok) frozen=true;
    xSemaphoreGive(lock);
    return ok;
}
void profile_resume(void)
{
    if (lock && xSemaphoreTake(lock,portMAX_DELAY)) {frozen=false;xSemaphoreGive(lock);}
}
bool profile_begin_edit(void)
{
    if (!lock || !xSemaphoreTake(lock,pdMS_TO_TICKS(130))) return false;
    if (!frozen) return true;
    xSemaphoreGive(lock);
    return false;
}
void profile_end_edit(bool ok)
{
    if (ok && available) {
        changed=xTaskGetTickCount();
        retries=0;
        revision++;
        atomic_fetch_or(&flags,PROFILE_DIRTY);
    }
    xSemaphoreGive(lock);
}

/* 先做完整快照，随后释放锁。Flash 写入时若又有调整，下一轮仍会重新提交。 */
static void save_task(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (!(flags & PROFILE_DIRTY)) continue;
        xSemaphoreTake(lock,portMAX_DELAY);
        if (frozen || retries>=3 || (TickType_t)(xTaskGetTickCount()-changed)<pdMS_TO_TICKS(1200)) {
            xSemaphoreGive(lock); continue;
        }
        unsigned rev=revision;
        record_t r={.magic=0x53434951,.schema=1},back={0};
        camera_snapshot(r.value,r.rgb);
        uint8_t meter=camera_meter_read();
        if (r.value[IQ_AWB]) {
            r.value[IQ_WB]=IQ_DEFAULT_WB_K;
            /* 自动模式下保留校色微调，只有切回手动才参与 CCM。 */
        }
        /* 手动曝光仅本次会话生效，避免把旧快门和增益带到下一次开机。 */
        r.value[IQ_AE]=IQ_DEFAULT_AE_MODE;
        if (r.value[IQ_AE]!=1) {
            r.value[IQ_EXPOSURE]=IQ_DEFAULT_EXPOSURE;
            r.value[IQ_GAIN]=0;
        }
        r.crc=crc(&r);
        xSemaphoreGive(lock);
        bool ok=valid(&r);
        size_t n=sizeof(back);
        if (ok && (!(flags & PROFILE_STORED) || memcmp(&last,&r,sizeof(r)))) {
            ok=nvs_set_blob(store,IQ_KEY,&r,sizeof(r))==ESP_OK && nvs_commit(store)==ESP_OK &&
               nvs_get_blob(store,IQ_KEY,&back,&n)==ESP_OK && n==sizeof(r) && !memcmp(&r,&back,n);
        }
        if (ok && meter!=last_meter) {
            uint8_t saved=0xff;
            ok=nvs_set_u8(store,METER_KEY,meter)==ESP_OK && nvs_commit(store)==ESP_OK &&
               nvs_get_u8(store,METER_KEY,&saved)==ESP_OK && saved==meter;
        }
        xSemaphoreTake(lock,portMAX_DELAY);
        if (ok) {
            last_meter=meter;
            last=r;
            atomic_fetch_or(&flags,PROFILE_STORED);
            atomic_fetch_and(&flags,~PROFILE_ERROR);
            if (rev==revision) atomic_fetch_and(&flags,~PROFILE_DIRTY);
        } else if (rev==revision) {
            retries++;
            changed=xTaskGetTickCount();
            atomic_fetch_or(&flags,PROFILE_ERROR);
        }
        xSemaphoreGive(lock);
    }
}

void profile_start(void)
{
    lock=xSemaphoreCreateMutex();
    flags=PROFILE_PRESENT|PROFILE_ERROR;
    if (!lock || nvs_flash_init()!=ESP_OK || nvs_open("sc2336_iq",NVS_READWRITE,&store)!=ESP_OK) return;
    size_t n=sizeof(last);
    esp_err_t rc=nvs_get_blob(store,IQ_KEY,&last,&n);
    if (rc==ESP_ERR_NVS_NOT_FOUND) flags=PROFILE_PRESENT;
    else if (rc==ESP_OK && n==sizeof(last) && valid(&last)) {
        /* 启动优先使用默认曝光模式，旧记录保留作校验和后续去重。 */
        record_t startup=last;
        startup.value[IQ_AE]=IQ_DEFAULT_AE_MODE;
        /* 旧固件可能只存下黑白的 0，没有恢复档可追溯。 */
        if (startup.value[IQ_SAT]==0) startup.value[IQ_SAT]=IQ_DEFAULT_SATURATION;
        if (apply(&startup)) flags=PROFILE_PRESENT|PROFILE_LOADED|PROFILE_STORED;
        else {
            record_t defaults={.rgb={50,50,50}};
            for (int i=0;i<IQ_COUNT;i++) defaults.value[i]=camera_iq_default(i);
            ESP_LOGE("SC2336_IQ","profile rejected, fallback=%d",apply(&defaults));
        }
    }
    uint8_t meter;
    rc=nvs_get_u8(store,METER_KEY,&meter);
    if (rc==ESP_OK && camera_meter_apply(meter)==IQ_OK) last_meter=meter;
    else if (rc!=ESP_ERR_NVS_NOT_FOUND) {
        last_meter=0xff;
        atomic_fetch_or(&flags,PROFILE_ERROR);
    }
    available=xTaskCreate(save_task,"camera_store",5120,NULL,3,NULL)==pdPASS;
    if (!available) atomic_fetch_or(&flags,PROFILE_ERROR);
}
