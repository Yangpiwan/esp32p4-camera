/**
 * @file  power_service.c
 * @brief 定时读取相机的供电电压和电流，保存统计结果，供电脑通过 J15 接口查询。
 *
 * 【新人导读】实时值和历史记录来自同一项测量，但更新时间不同。
 *   monitor 每次等待 250 毫秒，再调用 power_board.c 读取采样板，更新内存中的实时值。
 *   只有允许保存且样本有效，才由 power_log.c 累计统计。到期后 persist 将结果写入
 *   NVS（断电后仍能保存数据的存储区）。提交并读回一致后，才把这条记录加入历史表。
 *   下次开机由 restore 恢复历史。电脑查询时 power_read 只读取内存，不临时测量。
 * 找不到采样板也能查已有的历史记录。保存失败时保留其他记录，不清空存储区。
 */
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

/**
 * @brief 保存在 NVS 中的一条完整数据。固定标记用来认格式，校验值用来发现内容损坏。
 */
typedef struct {
    uint32_t magic;         /* 固定标记 POWER_MAGIC，对应字符 PWR1。 */
    power_record_t row;     /* 电源记录本体 */
    uint32_t crc;           /* 按固定标记和电源记录计算的 32 位校验值（CRC32）。 */
} stored_t;
static const char *space="sc2336_power"; /* 电源记录在 NVS 中单独分组，使用 r00～r31 共 32 个名称。 */
static SemaphoreHandle_t gate; /* 采样和查询共用这把锁。一个任务在修改时，另一个先等待，避免读到半条记录。 */
static power_ring_t history;   /* 32 条环形历史 */
static power_record_t live;    /* 实时快照（最近一次采样） */
static uint32_t state,flags,session; /* 最近测量状态；诊断位；本次开机场次号 */
static bool paused,store_ready;      /* 升级暂停标志；NVS 是否可用 */
static atomic_bool confirmed;        /* 正常启动或新程序得到确认后置位，此前只更新实时读数。 */

/**
 * @brief 判断这次测量是否至少取得了有效电压。只有 POWER_OK 还能使用电流数值。
 */
static bool measured(uint32_t s)
{
    return s==POWER_OK || s==POWER_VOLTAGE || s==POWER_VOLTAGE_FAULT;
}
/**
 * @brief 将开机以来的微秒数换成毫秒。只取低 32 位，计算间隔时用无符号减法处理计数回绕。
 */
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time()/1000); }
/**
 * @brief 根据 r 中 crc 字段之前的内容计算校验值。写入和读回使用同一算法。
 */
static uint32_t guard(const stored_t *r)
{
    return esp_rom_crc32_le(0,(const uint8_t *)r,offsetof(stored_t,crc));
}

/**
 * @brief 开机逐一检查 32 个历史位置，把有效记录载入内存。只读打开，首次使用时允许没有历史。
 * @return 找不到电源记录组或已完成遍历都返回 true。组打开出错时返回 false，禁止本次启动继续保存。
 *         单条记录读取或检查出错只标 POWER_BAD_RECORD，仍会检查后续记录。
 */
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
        /* 检查长度、格式、校验值、数值范围和存放位置。损坏的记录不能用来计算下一条序号。 */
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

/**
 * @brief 保存一条统计记录。先检查格式和剩余空间，再写入、提交，最后读回来逐字节核对。
 * NVS 共 20 KiB，还要存相机参数。少于 64 个可用存储条目时跳过本次写入，避免把空间用尽。
 * @param r 待保存记录，必须已填写本次开机标识和记录序号。
 * @return true 表示已提交且读回一致。失败时不更新内存历史，下一统计时段结束后再尝试保存新记录。
 */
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
    /* 上一步成功才继续下一步。提交成功后仍可能读回失败，返回 false 不能证明存储内容没变。 */
    bool ok=nvs_set_blob(h,key,&disk,sizeof(disk))==ESP_OK && nvs_commit(h)==ESP_OK &&
        nvs_get_blob(h,key,&readback,&n)==ESP_OK && n==sizeof(disk) && !memcmp(&disk,&readback,n);
    nvs_close(h);
    return ok;
}

/**
 * @brief 持续采样的后台任务。先更新实时值，再决定能否计入历史。
 * 检测板拔出、没有有效电压或新程序还没得到确认时，丢弃未统计完的一段，避免拼接不连续的数据。
 * 测量和保存期间持有 gate。升级前要等本轮操作结束，收到暂停通知后任务会退出。
 * @param arg 系统为任务预留的参数，这里不使用。
 */
static void monitor(void *arg)
{
    power_window_t window={0};
    bool first=true; /* 第一段约 10 秒。即使首次保存失败，下一段也按约 60 秒统计。 */
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POWER_PERIOD_MS));
        xSemaphoreTake(gate,portMAX_DELAY);
        if (paused) { xSemaphoreGive(gate); vTaskDelete(NULL); return; } /* 先释放锁再退出，等设备重启后重新建任务。 */
        uint16_t mv=0,ma=0;
        state=power_board_sample(&mv,&ma);
        live=(power_record_t){.session=session,.end_ms=now_ms(),.mv=mv,.ma=ma};
        if (!measured(state) || !atomic_load(&confirmed)) window=(power_window_t){0}; /* 实时状态仍可查，下次有效采样再重新累计。 */
        else if (power_collect(&window,live.end_ms,mv,ma,first)) {
            window.row.session=session;
            window.row.seq=history.newest+1;
            /* 保存成功才公布新序号并清除失败标志。失败则保持原历史，本段不会原样反复写入。 */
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

/**
 * @brief app_main 第 6 步调用。先建锁并恢复旧记录，再准备模拟信号采样电路（ADC）和后台任务。
 * 存储不可用时仍可报告实时值。采样初始化或任务创建失败时记录错误，不影响视频启动。
 * 采样板是否接入，要等后台任务读到识别引脚才能确定。
 */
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
/**
 * @brief 正常启动或电脑确认试运行后，允许电源任务从下一次有效采样开始统计历史。
 */
void power_confirm(void) { atomic_store(&confirmed,true); }

/**
 * @brief 升级前先等本轮采样和保存结束，再设置暂停标志。任务下次取得锁时自行退出。
 */
void power_pause(void)
{
    if (!gate) return;
    xSemaphoreTake(gate,portMAX_DELAY);
    paused=true;
    xSemaphoreGive(gate);
}

/**
 * @brief 为 J15 准备 16 个整数，由 j15_update.c 按低字节在前的顺序发给电脑。
 * @param seq 0 查询最近一次测量，非零按历史序号精确查找。
 * @param f 调用方提供的 16 个 32 位整数。下标 0～4 是格式标记、状态、诊断位、最新序号和记录数。
 *          5～8 是记录号、开机标识、起止时间。9～14 是电压、电流与各自极值。
 *          15 在实时查询时表示距上次测量多少毫秒，在历史查询时表示样本数。
 * 实时样本只填开机标识、测量时间和本次读数。先看状态再用数字，空字段的 0 不能解释成实测值。
 */
void power_read(uint32_t seq,uint32_t f[16])
{
    memset(f,0,16*sizeof(*f));
    f[0]=POWER_MAGIC;
    if (!gate) { f[1]=POWER_ADC_ERROR; f[2]=POWER_SAVE_ERROR; return; }
    xSemaphoreTake(gate,portMAX_DELAY);
    /* 和采样任务共用 gate。若当前正提交 NVS，查询要等写入和回读结束才会拿到一致的记录。 */
    const power_record_t *r=seq?power_lookup(&history,seq):&live;
    uint32_t age=now_ms()-live.end_ms;
    /* 历史记录只区分有无电流，未保存当时缺少电流的具体原因。实时读数才检查是否过期。 */
    f[1]=seq?(r?(r->ma==NO_CURRENT?POWER_VOLTAGE:POWER_OK):POWER_MISSING):
        (measured(state) && age>1500?POWER_STALE:state); /* 实时数据超 1.5 秒算过期 */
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
