/* 只由升级任务读写备用分区。USB 回调不擦写，采集任务归还帧并停 CSI 后才开始。
 * 试运行 120 秒内须收到视频完成事件、锐度查询和主机确认，超时由引导器回退。 */
#include "j15_update.h"
#include "camera_profile.h"
#include "power_log.h"
#include "chip_temperature.h"
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#include <sys/ioctl.h>
#include "esp_video_ioctl.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tusb.h"

_Static_assert(offsetof(esp_app_desc_t,version)==16 && offsetof(esp_app_desc_t,project_name)==48 &&
               offsetof(esp_app_desc_t,app_elf_sha256)==144,"J15 app descriptor");
static atomic_bool ready,freeze,detached,delivered,answered;
extern atomic_bool j15_read_sharp;
static atomic_int stopped;
static atomic_uint last_sent;
static const esp_partition_t *target;
static esp_ota_handle_t handle;
static bool writing,restart,revert;
static atomic_bool pending;
/* 备用区写入后先做第一次校验。选择引导分区前重读一次，避免误选已变化的内容。 */
static uint8_t committed_hash[32];
static uint32_t checked_bytes;
/* 状态位 8..9 标识实际运行区，避免上位机把写入完成误当成切换完成。 */
static uint32_t running_slot;
static uint8_t rx[J15_RECORD],tx[J15_ACK],scratch[1024];

/* 只有完整 UVC 帧回调和成功的锐度查询分别置位，不能代替主机的图像验收。 */
void j15_frame_sent(void)
{
    atomic_store(&last_sent,xTaskGetTickCount());
    atomic_store(&delivered,true);
}
uint32_t j15_health(void)
{
    return chip_temperature_health() | profile_flags() | (1u<<10) | (1u<<11) | (running_slot<<8) | (atomic_load(&delivered)?1u:0u) | (atomic_load(&j15_read_sharp)?2u:0u);
}
void j15_detached(void) { atomic_store(&detached,true); }
void j15_usb_ready(void) { atomic_store(&ready,true); }
bool j15_live_allowed(void)
{
    return atomic_load(&ready) && !atomic_load(&pending) && !atomic_load(&freeze);
}
bool j15_busy(void) { return atomic_load(&freeze); }

/* 在采集任务内停止传感器流。无论结束或放弃升级，均通过重启重建管线。 */
void j15_capture_checkpoint(int fd)
{
    if (!j15_busy()) return;
    int type=V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int result=ioctl(fd,VIDIOC_STREAMOFF,&type);
    atomic_store(&stopped,result==0 ? 1 : -1);
    for (;;) vTaskDelay(pdMS_TO_TICKS(100));
}

/* 从 Flash 重读整个 APP，包含尾部摘要，与上位机给出的文件 SHA-256 逐字节比对。 */
static bool verify_flash(uint32_t length,const uint8_t *expected)
{
    mbedtls_sha256_context c;
    uint8_t actual[32];
    mbedtls_sha256_init(&c);
    int rc=mbedtls_sha256_starts(&c,0);
    for (uint32_t at=0; !rc && at<length; ) {
        uint32_t n=length-at>sizeof(scratch) ? sizeof(scratch) : length-at;
        if (esp_partition_read(target,at,scratch,n)!=ESP_OK) {rc=-1; break;}
        rc=mbedtls_sha256_update(&c,scratch,n);
        at+=n;
    }
    if (!rc) rc=mbedtls_sha256_finish(&c,actual);
    mbedtls_sha256_free(&c);
    return !rc && memcmp(actual,expected,32)==0;
}

/* 部署前先核定整个布局。没有对应双槽及 OTA 数据分区时拒绝启动擦除。 */
static bool layout_matches(void)
{
    const esp_partition_t *a=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_0,NULL);
    const esp_partition_t *b=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_1,NULL);
    const esp_partition_t *meta=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_OTA,NULL);
    const esp_partition_t *running=esp_ota_get_running_partition();
    target=esp_ota_get_next_update_partition(NULL);
    return a && b && meta && running && target && a->address==0xc20000 && b->address==0xe00000 &&
           meta->address==0xc10000 && meta->size==8192 && a->size==J15_LIMIT && b->size==J15_LIMIT &&
           (running->address==0x10000 || running==a || running==b) &&
           (target==a || target==b) && target->address!=running->address;
}

/* 分开验证和选槽。没有收到 BOOT 之前断线，原应用仍然是启动目标。 */
__attribute__((noinline)) int j15_io(int op,const uint8_t *data,uint32_t size)
{
    switch (op) {
    case J15_BEGIN:
        if (pending || writing || j15_busy() || !layout_matches()) return -1;
        if (atomic_load(&delivered) &&
            (TickType_t)(xTaskGetTickCount()-atomic_load(&last_sent))<pdMS_TO_TICKS(750)) return -1;
        if (!profile_pause()) return -1;
        power_pause();
        atomic_store(&freeze,true);
        for (int i=0; i<200 && !atomic_load(&stopped);i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (atomic_load(&stopped)!=1 || esp_ota_begin(target,size,&handle)!=ESP_OK) {
            restart=true;
            return -1;
        }
        checked_bytes=0;
        writing=true;
        return 0;
    case J15_DATA:
        return writing ? esp_ota_write(handle,data,size) : -1;
    case J15_VERIFY:
        if (!writing) return -1;
        writing=false; /* esp_ota_end 成功或失败都消费句柄 */
        if (esp_ota_end(handle)!=ESP_OK || !verify_flash(size,data)) return -1;
        memcpy(committed_hash,data,sizeof(committed_hash));
        checked_bytes=size;
        return 0;
    case J15_BOOT:
        if (!target || writing || !checked_bytes || !verify_flash(checked_bytes,committed_hash)) return -1;
        if (esp_ota_set_boot_partition(target)!=ESP_OK) return -1;
        restart=true;
        return 0;
    case J15_ABORT:
        if (writing) esp_ota_abort(handle);
        checked_bytes=0;
        writing=false;
        restart=true;
        return 0;
    case J15_CONFIRM:
        if (!pending || esp_ota_mark_app_valid_cancel_rollback()!=ESP_OK) return -1;
        pending=false;
        power_confirm();
        return 0;
    case J15_REVERT:
        if (!pending || !esp_ota_check_rollback_is_possible()) return -1;
        restart=revert=true;
        return 0;
    default: return -1;
    }
}

/* 只用端点发送完成事件延后重启。若主机意外断开，不无限等应答。 */
void tud_vendor_tx_cb(uint8_t idx,uint32_t sent)
{
    if (idx==0 && sent==J15_ACK) atomic_store(&answered,true);
}

/* 接收固定长度记录。USB 可将一条记录拆成任意片段，收到完整记录才交给状态机。 */
static void update_task(void *unused)
{
    uint32_t used=0;
    int64_t last=esp_timer_get_time(), deadline=last+120000000;
    while (!restart) {
        int64_t now=esp_timer_get_time();
        if (pending && now>=deadline) {revert=true; break;}
        if (!atomic_load(&ready)) {vTaskDelay(pdMS_TO_TICKS(20)); continue;}
        bool online=tud_ready() && tud_vendor_mounted();
        if (atomic_exchange(&detached,false) || !online || ((used || j15_busy()) && now-last>15000000)) {
            if (used && online) tud_vendor_read_flush();
            used=0;
            j15_cancel();
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (tud_vendor_available()==0) {vTaskDelay(pdMS_TO_TICKS(2)); continue;}
        used+=tud_vendor_read(rx+used,sizeof(rx)-used);
        last=now;
        if (used<sizeof(rx)) continue;
        j15_packet(rx,used,tx);
        used=0;
        last=esp_timer_get_time();
        atomic_store(&answered,false);
        if (tud_vendor_write(tx,sizeof(tx))!=sizeof(tx)) {j15_cancel(); continue;}
        tud_vendor_write_flush();
        for (int i=0; i<400 && !atomic_load(&answered) && tud_ready(); i++) vTaskDelay(pdMS_TO_TICKS(2));
        if (!atomic_load(&answered)) j15_cancel();
    }
    vTaskDelay(pdMS_TO_TICKS(300));
    if (revert) {
        ESP_LOGW("J15","Trial not accepted, rollback requested");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    esp_restart();
}

/* 在摄像头初始化前启动试运行倒计时，保证没有首帧时也能回退。 */
bool j15_start(void)
{
    const esp_partition_t *running=esp_ota_get_running_partition();
    if (!running) return false;
    if (running->address==0x10000) running_slot=1;
    else if (running->address==0xc20000) running_slot=2;
    else if (running->address==0xe00000) running_slot=3;
    else return false;
    esp_ota_img_states_t state;
    if (running->subtype!=ESP_PARTITION_SUBTYPE_APP_FACTORY) {
        if (esp_ota_get_state_partition(running,&state)!=ESP_OK) return false;
        pending=state==ESP_OTA_IMG_PENDING_VERIFY;
    }
    if (!pending) power_confirm();
    j15_open((const uint8_t *)esp_app_get_description(),pending);
    /* 与 TinyUSB 在同一核提交端点，避免两个核并发修改控制器状态。 */
    return xTaskCreatePinnedToCore(update_task,"j15_update",7168,NULL,4,NULL,CONFIG_UVC_TINYUSB_TASK_CORE)==pdPASS;
}
