/**
 * @file  camera_profile.c
 * @brief 把图像设置写到断电后仍能保留数据的 Flash 存储器，下次开机时再读回来。
 *
 * 【新人导读】电脑上调亮度，画面立即变亮，只说明新参数已经生效。
 *   1. profile_end_edit() 记下修改时间，标记“还有改动没保存”（DIRTY）。
 *   2. save_task() 等用户停止调整至少 1.2 秒，再取出整组参数，写入并读回核对。
 *   3. 下次上电，profile_start() 验证存档再恢复。曝光仍从自动模式开始。
 *
 * 这里用 NVS（按名称读写数据的存储服务）。主设置和工频、逆光分开存。
 * 只操作 sc2336_iq 下的记录，读写异常时不会擦掉整个存储分区。
 */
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

/**
 * @brief 一份主存档。把同一次读取的图像参数、红绿蓝微调值和校验值放在一起。
 */
typedef struct {
    uint32_t magic;        /* 固定标记 0x53434951，先用它判断读到的是否为预期格式 */
    int32_t value[IQ_COUNT]; /* 按 camera_iq.h 定义的顺序存 11 项，自动曝光等项目按开机策略调整后再存 */
    uint8_t rgb[3], schema;  /* RGB 微调三通道；schema=格式版本号（当前 1） */
    uint32_t crc;            /* 前面所有字段的 CRC32，读回时校验防坏数据 */
} record_t;
static nvs_handle_t store; /* 打开 sc2336_iq 后得到的句柄，后面用它指定读写哪一组记录 */
static record_t last;      /* 开机读入的主存档或上次确认保存的副本。配合 STORED 标记判断内容是否变化 */
/* 单独的 NVS 键使 v1.7.1 的校色记录保持兼容，读回校验两项都成功才清除脏位。 */
#define METER_KEY IQ_KEY "_ae" /* 工频/逆光单独存（与 11 项参数分开） */
static uint8_t last_meter=CAMERA_METER_DEFAULT; /* 最近一次认可的工频和逆光组合值，供下次写入前比较。 */
static SemaphoreHandle_t lock; /* 互斥锁：保护编辑状态、脏位、快照过程 */
static TickType_t changed;     /* 最后一次参数改动的时刻（1.2 秒静置判据） */
static atomic_uint flags;      /* 状态位图（PROFILE_*），J15 健康字直接引用 */
static bool frozen,available;  /* frozen=维护暂停中；available=保存任务已建 */
static unsigned retries,revision; /* 失败重试计数；改动代数（防写入期间又有新改动） */

/**
 * @brief 一次读出当前状态位，调用者不需要先取得编辑锁。
 * @return 各位含义见 camera_profile.h，同一个数里可以包含多种状态。
 */
uint32_t profile_flags(void) { return atomic_load(&flags); }

/**
 * @brief 根据存档内容算一个 32 位校验值（CRC32），读回后再算一次，检查数据是否发生变化。
 * @param r 待检查的主存档
 * @return 从开头到 crc 字段之前的校验值，计算时排除校验值本身。
 */
static uint32_t crc(const record_t *r)
{
    return esp_rom_crc32_le(0,(const uint8_t *)r,offsetof(record_t,crc));
}

/**
 * @brief 先核对标记、格式版本和校验值，再逐个检查设置范围。任何一项越界就提前结束。
 * @param r 从存储器读出的记录，或即将写入的记录
 * @return true 表示格式和数值合法。false 时不使用这组设置。
 */
static bool valid(const record_t *r)
{
    if (r->magic!=0x53434951 || r->schema!=1 || r->crc!=crc(r)) return false;
    for (int i=0;i<IQ_COUNT;i++) if (!camera_iq_valid(i,r->value[i])) return false;
    for (int i=0;i<3;i++) if (r->rgb[i]>100) return false;
    return true;
}

/**
 * @brief 把验证过的设置逐项交给图像驱动，最后写入红、绿、蓝三路微调。
 *
 * @param r 准备恢复的参数副本，也可以是存档应用失败后准备的默认值
 * @return true 表示需要写的项目都成功。中途失败立即返回 false，前面写入的值可能已经生效。
 */
static bool apply(record_t *r)
{
    int32_t *v=r->value;
    /* 应用顺序：亮度→对比度→饱和度→清晰度→色调→伽马→AE 模式→AWB→色温→曝光→增益 */
    const int order[]={IQ_LIGHT,IQ_CONTRAST,IQ_SAT,IQ_SHARP,IQ_HUE,IQ_GAMMA,IQ_AE,IQ_AWB,IQ_WB,IQ_EXPOSURE,IQ_GAIN};
    for (int j=0;j<sizeof(order)/sizeof(order[0]);j++) {
        int i=order[j];
        /* 先恢复自动开关。自动白平衡开启时让算法选色温，曝光不在手动模式（1）时也跳过快门和增益。 */
        if ((i==IQ_WB && v[IQ_AWB]) || ((i==IQ_EXPOSURE || i==IQ_GAIN) && v[IQ_AE]!=1)) continue;
        if (camera_iq_access(i,true,&v[i])) return false;
    }
    return camera_rgb(r->rgb,true)==IQ_OK;
}

/**
 * @brief 固件升级前，最多等 150 毫秒取得编辑锁，检查是否仍有改动待保存。
 * @return true 表示已暂停参数修改。拿不到锁、已经暂停或仍有待保存的改动时返回 false。
 */
bool profile_pause(void)
{
    if (!lock || !xSemaphoreTake(lock,pdMS_TO_TICKS(150))) return false;
    bool ok=!frozen && !(flags & PROFILE_DIRTY);
    if (ok) frozen=true;
    xSemaphoreGive(lock);
    return ok;
}
/**
 * @brief 维护结束后，在锁内解除暂停。后面的请求可以重新申请修改参数。
 */
void profile_resume(void)
{
    if (lock && xSemaphoreTake(lock,portMAX_DELAY)) {frozen=false;xSemaphoreGive(lock);}
}
/**
 * @brief 申请修改参数。最多等 130 毫秒，避免电脑的控制请求一直等下去。
 * @return true 时调用者仍持有锁，必须调用 profile_end_edit() 释放。false 时不要修改参数。
 */
bool profile_begin_edit(void)
{
    if (!lock || !xSemaphoreTake(lock,pdMS_TO_TICKS(130))) return false;
    if (!frozen) return true;
    xSemaphoreGive(lock);
    return false;
}
/**
 * @brief 结束本次编辑并释放锁。只有修改成功且后台保存任务可用时，才安排保存。
 * @param ok 本次修改是否生效。传 false 不会取消之前等待保存的其他修改。
 */
void profile_end_edit(bool ok)
{
    if (ok && available) {
        changed=xTaskGetTickCount();
        retries=0;
        /* 每次成功修改都换一个版本号。保存任务稍后靠它判断写入期间有没有新的改动。 */
        revision++;
        atomic_fetch_or(&flags,PROFILE_DIRTY);
    }
    xSemaphoreGive(lock);
}

/**
 * @brief 每隔约 100 毫秒看一次是否需要保存。上电创建后持续运行，空闲时让出处理器。
 *
 * 先在锁内取一份参数副本，再放开锁去写存储器，这样用户可以继续调画面。
 * 写完后重新加锁，核对这份副本是否仍是最新版本。写入旧版本成功时，仍要保留新版本的待保存标记。
 *
 * @param arg 系统创建任务时传入的参数，这里没有用到
 */
static void save_task(void *arg)
{
    /* 只有本任务读写这个标记。上轮可能已部分落盘，两条记录都核对成功后才能重新去重。 */
    bool recheck_store=false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (!(flags & PROFILE_DIRTY)) continue;
        xSemaphoreTake(lock,portMAX_DELAY);
        /* 维护期间、同一版已失败 3 次，或距修改或上次失败不足 1.2 秒，都先放开锁，跳过本轮 */
        if (frozen || retries>=3 || (TickType_t)(xTaskGetTickCount()-changed)<pdMS_TO_TICKS(1200)) {
            xSemaphoreGive(lock); continue;
        }
        unsigned rev=revision; /* 只给这次保存用。写入结束后要与最新的 revision 比较。 */
        record_t r={.magic=0x53434951,.schema=1},back={0};
        camera_snapshot(r.value,r.rgb); /* 复制参数，饱和度取最近一次非零值。这里不拍照 */
        uint8_t meter=camera_meter_read();
        if (r.value[IQ_AWB]) {
            r.value[IQ_WB]=IQ_DEFAULT_WB_K;
            /* 自动白平衡下，存档用默认色温占位，另外保留用户调过的红绿蓝数值。 */
        }
        /* 只改要保存的副本。重启后从自动曝光开始，不把当前光线下的手动快门和增益带到下次开机。 */
        r.value[IQ_AE]=IQ_DEFAULT_AE_MODE;
        if (r.value[IQ_AE]!=1) {
            r.value[IQ_EXPOSURE]=IQ_DEFAULT_EXPOSURE;
            r.value[IQ_GAIN]=0;
        }
        r.crc=crc(&r);
        xSemaphoreGive(lock);
        bool ok=valid(&r);
        size_t n=sizeof(back);
        /* 上次保存可信且已有相同记录时省去写入。否则依次写入、提交、读回，再核对长度和全部字节，任一步失败都停止。 */
        if (ok && (recheck_store || !(flags & PROFILE_STORED) || memcmp(&last,&r,sizeof(r)))) {
            ok=nvs_set_blob(store,IQ_KEY,&r,sizeof(r))==ESP_OK && nvs_commit(store)==ESP_OK &&
               nvs_get_blob(store,IQ_KEY,&back,&n)==ESP_OK && n==sizeof(r) && !memcmp(&r,&back,n);
        }
        /* 主存档处理成功后，再保存有变化或待复核的工频和逆光。两次提交彼此独立，后者失败时主存档可能已写入。 */
        if (ok && (recheck_store || meter!=last_meter)) {
            uint8_t saved=0xff;
            ok=nvs_set_u8(store,METER_KEY,meter)==ESP_OK && nvs_commit(store)==ESP_OK &&
               nvs_get_u8(store,METER_KEY,&saved)==ESP_OK && saved==meter;
        }
        /* 即使写入期间又有人改回旧值，失败后的下轮也必须重写并读回两项。 */
        recheck_store=!ok;
        xSemaphoreTake(lock,portMAX_DELAY);
        if (ok) {
            last_meter=meter;
            last=r;
            atomic_fetch_or(&flags,PROFILE_STORED);
            atomic_fetch_and(&flags,~PROFILE_ERROR);
            if (rev==revision) atomic_fetch_and(&flags,~PROFILE_DIRTY); /* 只在写入期间无人再调参数时清掉待保存标记 */
        } else if (rev==revision) {
            retries++;
            changed=xTaskGetTickCount(); /* 从失败时重新计时。同一版失败满 3 次后，等下次参数改动再试 */
            atomic_fetch_or(&flags,PROFILE_ERROR);
        }
        xSemaphoreGive(lock);
    }
}

/**
 * @brief 上电时先恢复主设置，再单独读取工频和逆光，最后创建保存任务。
 *
 * 没有存档时继续用初始化的设置。存档内容不合法时跳过恢复，不会因此擦掉旧记录。
 * 函数没有返回值。调用者可读 profile_flags() 判断是否成功恢复，存档错误不阻止视频启动。
 */
void profile_start(void)
{
    lock=xSemaphoreCreateMutex();
    /* 先按“已开始但尚未成功”记录，建锁或打开存储区失败时直接返回，保留错误标志。 */
    flags=PROFILE_PRESENT|PROFILE_ERROR;
    if (!lock || nvs_flash_init()!=ESP_OK || nvs_open("sc2336_iq",NVS_READWRITE,&store)!=ESP_OK) return;
    size_t n=sizeof(last);
    esp_err_t rc=nvs_get_blob(store,IQ_KEY,&last,&n);
    if (rc==ESP_ERR_NVS_NOT_FOUND) flags=PROFILE_PRESENT; /* 没有主存档是正常情况，例如第一次开机。后面仍会单独检查工频和逆光 */
    else if (rc==ESP_OK && n==sizeof(last) && valid(&last)) {
        /* 启动优先使用默认曝光模式，旧记录保留作校验和后续去重。 */
        record_t startup=last;
        startup.value[IQ_AE]=IQ_DEFAULT_AE_MODE;
        /* 遇到只有黑白值 0 的旧记录，改用默认彩色饱和度，避免每次开机都显示黑白画面。 */
        if (startup.value[IQ_SAT]==0) startup.value[IQ_SAT]=IQ_DEFAULT_SATURATION;
        if (apply(&startup)) flags=PROFILE_PRESENT|PROFILE_LOADED|PROFILE_STORED;
        else {
            /* 部分设置可能已生效，再尝试应用整套默认值。fallback=1 表示这次补救成功，原来的错误标志仍保留。 */
            record_t defaults={.rgb={50,50,50}};
            for (int i=0;i<IQ_COUNT;i++) defaults.value[i]=camera_iq_default(i);
            ESP_LOGE("SC2336_IQ","profile rejected, fallback=%d",apply(&defaults));
        }
    }
    uint8_t meter;
    rc=nvs_get_u8(store,METER_KEY,&meter);
    if (rc==ESP_OK && camera_meter_apply(meter)==IQ_OK) last_meter=meter;
    else if (rc!=ESP_ERR_NVS_NOT_FOUND) {
        /* 读不到有效组合值时用 0xff 标记异常，使下次保存时能识别出差异。 */
        last_meter=0xff;
        atomic_fetch_or(&flags,PROFILE_ERROR);
    }
    /* 分配 5120 字节任务栈，优先级为 3。若创建失败，后续即使能在屏幕上调出效果，也没有后台任务将其写入存储器。 */
    available=xTaskCreate(save_task,"camera_store",5120,NULL,3,NULL)==pdPASS;
    if (!available) atomic_fetch_or(&flags,PROFILE_ERROR);
}
