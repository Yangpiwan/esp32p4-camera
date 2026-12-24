/**
 * @file  chip_temperature.c
 * @brief 后台任务测量 ESP32-P4 芯片内部温度，电脑查询时从内存读取最近一次结果。
 *
 * 【新人导读】测温任务与 USB 查询可能同时运行。假如新温度刚写进去、时间却还是旧的，
 * 电脑就会错判读数是否过期。publish 用一个递增的序号把两项数据关联起来。
 *   写入前序号加 1 变成奇数，全部写好再加 1 变回偶数。
 *   读取前后必须看到同一个偶数，否则这一轮不报温度，电脑可稍后再查。
 * 这样查询过程不必等下一次采样，也不需要停下视频。
 */
#include "chip_temperature.h"
#include <math.h>
#include <stdatomic.h>
#include "driver/temperature_sensor.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* 驱动初始化请求 20～100 ℃，通信协议可报告 0～100 ℃。3000000 微秒等于 3 秒。 */
enum { TEMP_START_LOW_C = 20, TEMP_REPORT_LOW_C = 0, TEMP_HIGH_C = 100, TEMP_LIFETIME_US = 3000000 };
/* 先看状态。1 有效，2 任务或驱动出错，3 过期或正在写入，4 尚未取得首次结果，5 超出报告范围。 */
enum { TEMP_VALID = 1, TEMP_ERROR, TEMP_STALE, TEMP_STARTING, TEMP_OUTSIDE };

/* 位 31～28 固定为 0xA，位 27～24 放状态码，位 23～12 放温度（0.1 ℃），低 12 位留给其他模块。 */
#define TEMP_STATUS(code) (0xa0000000u | ((uint32_t)(code) << 24))
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "J15 requires lock-free words"); /* 要求一次完整读写一个 32 位数，且不需要等待锁。 */
static atomic_uint generation, sampled_lo, sampled_hi; /* 更新序号，以及采样时间的低 32 位和高 32 位。 */
static atomic_uint latest = TEMP_STATUS(TEMP_STARTING); /* 第一次采样完成前，查询只返回正在启动的状态。 */

/**
 * @brief 测温任务用同一个更新序号发布温度和时间。
 * 64 位的微秒计数分两次写入。在更新序号再次变回偶数前，读取方会拒绝这组结果。
 * @param word 包含标记、状态和温度的整数。
 * @param sampled_us 开机至本轮开始测量的微秒数。任务启动失败时传 0。
 */
static void publish(uint32_t word, uint64_t sampled_us)
{
    atomic_fetch_add(&generation, 1);
    atomic_store(&sampled_lo, (uint32_t)sampled_us);
    atomic_store(&sampled_hi, (uint32_t)(sampled_us >> 32));
    atomic_store(&latest, word);
    atomic_fetch_add(&generation, 1);
}

/**
 * @brief USB 查询时先取一次序号，读出温度和时间，再次核对序号。
 * @return 如果正在更新或两次序号不同，返回过期状态。只有上次成功测得的温度才按 3 秒期限判断。
 *         驱动故障和超量程等状态保持原样，方便电脑区分原因。
 */
uint32_t chip_temperature_health(void)
{
    unsigned before = atomic_load(&generation);
    uint32_t word = atomic_load(&latest);
    uint64_t sampled_us = (uint64_t)atomic_load(&sampled_hi) << 32;
    sampled_us |= atomic_load(&sampled_lo);
    if ((before & 1) || before != atomic_load(&generation)) return TEMP_STATUS(TEMP_STALE);
    /* 最高字节 0xA1 由固定标记 A 和有效状态 1 组成。超过 3 秒不再显示这次旧读数。 */
    if ((word >> 24) == 0xa1 && (uint64_t)esp_timer_get_time() - sampled_us > TEMP_LIFETIME_US)
        return TEMP_STATUS(TEMP_STALE);
    return word;
}

/**
 * @brief 从传感器读一次温度，先核对驱动结果和范围，再四舍五入到 0.1 ℃。
 * @param sensor 已安装并启用的片内温度传感器。
 * @return 成功时返回包含温度的状态字，失败时返回故障或超范围状态，不能继续沿用上次的温度。
 */
static uint32_t read_temperature(temperature_sensor_handle_t sensor)
{
    float celsius = NAN;
    esp_err_t rc = temperature_sensor_get_celsius(sensor, &celsius);
    /* ESP_FAIL 也可能带回一个数，先判断它是否超出报告范围。只有 ESP_OK 才能发布有效温度。 */
    if (!isfinite(celsius) || (rc != ESP_OK && rc != ESP_FAIL)) return TEMP_STATUS(TEMP_ERROR);
    if (celsius < TEMP_REPORT_LOW_C || celsius > TEMP_HIGH_C) return TEMP_STATUS(TEMP_OUTSIDE);
    if (rc != ESP_OK) return TEMP_STATUS(TEMP_ERROR);
    /* 例如 36.7 ℃ 存成整数 367，再放入为温度预留的 12 位。 */
    int tenths = (int)(celsius * 10.0f + 0.5f);
    return TEMP_STATUS(TEMP_VALID) | (((uint32_t)tenths & 0xfffu) << 12);
}

/**
 * @brief 测温任务先安装、启用传感器，成功后每次测量完等待约 1 秒，再测下一次。
 * 单次读取失败也会更新状态，下一轮继续尝试。安装或启用失败时报告错误并退出任务。
 * @param unused 系统为任务预留的参数，这里不使用。
 */
static void sample_chip_temperature(void *unused)
{
    /* 这里的 20 ℃ 是安装时传给驱动的下限。若驱动成功返回低于 20 ℃ 的值，
     * read_temperature 仍按通信协议的 0～100 ℃ 判断能不能报告。 */
    temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(TEMP_START_LOW_C, TEMP_HIGH_C);
    temperature_sensor_handle_t sensor = NULL;
    if (temperature_sensor_install(&config, &sensor) == ESP_OK) {
        if (temperature_sensor_enable(sensor) == ESP_OK) {
            for (;;) {
                uint64_t sampled_us = esp_timer_get_time();
                publish(read_temperature(sensor), sampled_us);
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
        temperature_sensor_uninstall(sensor);
    }
    publish(TEMP_STATUS(TEMP_ERROR), 0);
    vTaskDelete(NULL);
}

/**
 * @brief 创建低优先级测温任务，由系统安排它在后台运行。
 * @return true 仅表示任务创建成功。创建失败时立即记录故障，方便电脑区分“正在启动”和“无法测量”。
 */
bool chip_temperature_start(void)
{
    if (xTaskCreate(sample_chip_temperature, "p4_temp", 4096, NULL, tskIDLE_PRIORITY + 1, NULL) == pdPASS)
        return true;
    publish(TEMP_STATUS(TEMP_ERROR), 0);
    return false;
}
