/* 读取 ESP32-P4 芯片内部的温度，供 J15 状态和电压应答使用。
 * 采样只用片内温度驱动。读数不代表环境、图像传感器或灯板温度。 */
#include "chip_temperature.h"
#include <math.h>
#include <stdatomic.h>
#include "driver/temperature_sensor.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { TEMP_START_LOW_C = 20, TEMP_REPORT_LOW_C = 0, TEMP_HIGH_C = 100, TEMP_LIFETIME_US = 3000000 };
enum { TEMP_VALID = 1, TEMP_ERROR, TEMP_STALE, TEMP_STARTING, TEMP_OUTSIDE };

/* 31..28 标记，27..24 状态，23..12 有符号 12 位补码，单位 0.1 °C。 */
#define TEMP_STATUS(code) (0xa0000000u | ((uint32_t)(code) << 24))
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "J15 requires lock-free words");
static atomic_uint generation, sampled_lo, sampled_hi;
static atomic_uint latest = TEMP_STATUS(TEMP_STARTING);

/* 唯一写者先标奇数，再更新温度及 64 位时间戳。P4 上只做 32 位原子读写。 */
static void publish(uint32_t word, uint64_t sampled_us)
{
    atomic_fetch_add(&generation, 1);
    atomic_store(&sampled_lo, (uint32_t)sampled_us);
    atomic_store(&sampled_hi, (uint32_t)(sampled_us >> 32));
    atomic_store(&latest, word);
    atomic_fetch_add(&generation, 1);
}

/* USB 不等待采样。若恰逢写入或距离采样超过 3 秒，返回无数值的过期状态。 */
uint32_t chip_temperature_health(void)
{
    unsigned before = atomic_load(&generation);
    uint32_t word = atomic_load(&latest);
    uint64_t sampled_us = (uint64_t)atomic_load(&sampled_hi) << 32;
    sampled_us |= atomic_load(&sampled_lo);
    if ((before & 1) || before != atomic_load(&generation)) return TEMP_STATUS(TEMP_STALE);
    if ((word >> 24) == 0xa1 && (uint64_t)esp_timer_get_time() - sampled_us > TEMP_LIFETIME_US)
        return TEMP_STATUS(TEMP_STALE);
    return word;
}

/* 驱动异常、非数值、超出请求量程都要覆盖上次读数。先判范围，再舍入。 */
static uint32_t read_temperature(temperature_sensor_handle_t sensor)
{
    float celsius = NAN;
    esp_err_t rc = temperature_sensor_get_celsius(sensor, &celsius);
    if (!isfinite(celsius) || (rc != ESP_OK && rc != ESP_FAIL)) return TEMP_STATUS(TEMP_ERROR);
    if (celsius < TEMP_REPORT_LOW_C || celsius > TEMP_HIGH_C) return TEMP_STATUS(TEMP_OUTSIDE);
    if (rc != ESP_OK) return TEMP_STATUS(TEMP_ERROR);
    int tenths = (int)(celsius * 10.0f + 0.5f);
    return TEMP_STATUS(TEMP_VALID) | (((uint32_t)tenths & 0xfffu) << 12);
}

/* 仅此任务持有驱动句柄。初始化失败停用本次监测，单次读取失败下一秒再试。 */
static void sample_chip_temperature(void *unused)
{
    /* P4 驱动按实测自动换挡。安装时仍请求单档支持的 20～100 °C，
     * 允许驱动成功返回的低温读数，保留 0～100 °C 的协议有效边界。 */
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

bool chip_temperature_start(void)
{
    if (xTaskCreate(sample_chip_temperature, "p4_temp", 4096, NULL, tskIDLE_PRIORITY + 1, NULL) == pdPASS)
        return true;
    publish(TEMP_STATUS(TEMP_ERROR), 0);
    return false;
}
