/* 每 250 ms 在独立低优先级任务测输入。没有电脑也采样，J15 只读快照，不调用 ADC。
 * 只使用 sc2336_power 下 32 个固定键。提交并回读一致才公布历史，失败保留其他记录。 */
#include "power_board.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <stddef.h>

typedef struct {
    uint32_t magic;
    power_record_t row;
    uint32_t crc;
} stored_t;
static const char *space="sc2336_power";
static SemaphoreHandle_t gate;
static power_ring_t history;
static power_record_t live;
static uint32_t state,flags,session;
static bool paused,store_ready;
static atomic_bool confirmed;

static bool measured(uint32_t s)
{
    return s==POWER_OK || s==POWER_VOLTAGE || s==POWER_VOLTAGE_FAULT;
}
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time()/1000); }
static uint32_t guard(const stored_t *r)
{
    return esp_rom_crc32_le(0,(const uint8_t *)r,offsetof(stored_t,crc));
}

/* 只读打开已存在的命名空间。没有采样板的设备首次启动也不会新建历史记录。 */
static bool restore(void)
{
    nvs_handle_t h;
    esp_err_t result=nvs_open(space,NVS_READONLY,&h);
    if (result==ESP_ERR_NVS_NOT_FOUND) return true;
    if (result!=ESP_OK) return false;
    for (unsigned i=0;i<POWER_SLOTS;i++) {
        char key[12];
        snprintf(key,sizeof(key),"r%02u",i);
        stored_t disk;
        size_t n=sizeof(disk);
        result=nvs_get_blob(h,key,&disk,&n);
        if (result==ESP_ERR_NVS_NOT_FOUND) continue;
        if (result!=ESP_OK || n!=sizeof(disk) || disk.magic!=POWER_MAGIC ||
            disk.crc!=guard(&disk) || !power_valid(&disk.row) || (disk.row.seq-1)%POWER_SLOTS!=i) {
            flags|=POWER_BAD_RECORD;
            continue;
        }
        power_insert(&history,&disk.row);
    }
    nvs_close(h);
    return true;
}

/* NVS 只有 20 KiB。预留空间给相机参数和垃圾回收，空间不足时停止新增记录，不格式化。 */
static bool persist(const power_record_t *r)
{
    nvs_stats_t stats;
    if (!store_ready || !power_valid(r) || nvs_get_stats(NULL,&stats)!=ESP_OK || stats.available_entries<64) return false;
    nvs_handle_t h;
    if (nvs_open(space,NVS_READWRITE,&h)!=ESP_OK) return false;
    char key[12];
    snprintf(key,sizeof(key),"r%02u",(unsigned)((r->seq-1)%POWER_SLOTS));
    stored_t disk={.magic=POWER_MAGIC,.row=*r},readback;
    disk.crc=guard(&disk);
    size_t n=sizeof(readback);
    bool ok=nvs_set_blob(h,key,&disk,sizeof(disk))==ESP_OK && nvs_commit(h)==ESP_OK &&
        nvs_get_blob(h,key,&readback,&n)==ESP_OK && n==sizeof(disk) && !memcmp(&disk,&readback,n);
    nvs_close(h);
    return ok;
}

/* 试运行确认前仅测量。任务与升级入口共用 gate，开始写应用分区后不再启动 ADC 或 NVS 写入。 */
static void monitor(void *arg)
{
    power_window_t window={0};
    bool first=true;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POWER_PERIOD_MS));
        xSemaphoreTake(gate,portMAX_DELAY);
        if (paused) { xSemaphoreGive(gate); vTaskDelete(NULL); return; }
        uint16_t mv=0,ma=0;
        state=power_board_sample(&mv,&ma);
        live=(power_record_t){.session=session,.end_ms=now_ms(),.mv=mv,.ma=ma};
        if (!measured(state) || !atomic_load(&confirmed)) window=(power_window_t){0};
        else if (power_collect(&window,live.end_ms,mv,ma,first)) {
            window.row.session=session;
            window.row.seq=history.newest+1;
            if (persist(&window.row)) {
                power_insert(&history,&window.row);
                flags&=~POWER_SAVE_ERROR;
            } else flags|=POWER_SAVE_ERROR;
            first=false;
            window=(power_window_t){0};
        }
        xSemaphoreGive(gate);
    }
}

void power_start(void)
{
    gate=xSemaphoreCreateMutex();
    if (!gate) { state=POWER_ADC_ERROR; flags=POWER_SAVE_ERROR; return; }
    store_ready=restore();
    if (!store_ready) flags|=POWER_SAVE_ERROR;
    session=history.newest+1; /* 本次上电首条记录序号，未记录过的启动不消耗 NVS。 */
    if (!power_board_start()) { state=POWER_ADC_ERROR; return; }
    flags|=POWER_ADC_READY;
    if (xTaskCreate(monitor,"power_adc",4608,NULL,2,NULL)!=pdPASS) state=POWER_ADC_ERROR;
}
void power_confirm(void) { atomic_store(&confirmed,true); }

void power_pause(void)
{
    if (!gate) return;
    xSemaphoreTake(gate,portMAX_DELAY);
    paused=true;
    xSemaphoreGive(gate);
}

/* J15 返回 16 个小端 32 位字段。序号 0 表示实时，非零只读已提交记录。
 * 0..4 标记/状态/诊断/最新序号/条数，5..14 记录，15 本次采样年龄（毫秒）。 */
void power_read(uint32_t seq,uint32_t f[16])
{
    memset(f,0,16*sizeof(*f));
    f[0]=POWER_MAGIC;
    if (!gate) { f[1]=POWER_ADC_ERROR; f[2]=POWER_SAVE_ERROR; return; }
    xSemaphoreTake(gate,portMAX_DELAY);
    const power_record_t *r=seq?power_lookup(&history,seq):&live;
    uint32_t age=now_ms()-live.end_ms;
    f[1]=seq?(r?(r->ma==NO_CURRENT?POWER_VOLTAGE:POWER_OK):POWER_MISSING):
        (measured(state) && age>1500?POWER_STALE:state);
    f[2]=flags;
    f[3]=history.newest;
    f[4]=history.count;
    if (r && measured(f[1])) {
        f[5]=r->seq; f[6]=r->session; f[7]=r->start_ms; f[8]=r->end_ms;
        f[9]=r->mv; f[10]=r->ma; f[11]=r->min_mv; f[12]=r->max_mv;
        f[13]=r->min_ma; f[14]=r->max_ma;
    }
    f[15]=seq?(r?r->samples:0):age;
    xSemaphoreGive(gate);
}
