/* Function EV V1.6 J1 外接模拟采样板。仅本文件接触 P4 引脚和 IDF 的 ADC 校准句柄。
 * 采样板在 J15 高侧测电流，送出电压分压、电流放大值和缓冲基准。J1 不接 5 V 原信号。 */
#include "power_board.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "soc/adc_channel.h"
#define SENSE_ID GPIO_NUM_23 /* J1.7  内部上拉，采样板用 1 kΩ 接地。 */
#define CURRENT_ID GPIO_NUM_5 /* J1.16 只有带电流放大器的小板通过 1 kΩ 接地。 */
static bool current_adc;
static const adc_channel_t inputs[]={
    ADC1_GPIO20_CHANNEL, /* J1.13 分压 */
    ADC1_GPIO21_CHANNEL, /* J1.11 INA181A2 OUT */
    ADC1_GPIO22_CHANNEL  /* J1.12 INA181A2 REF */
};
static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t cal[3];

/* 同通道先丢弃一次转换，再对八次读数做平均。任一路超时都不使用这组数据。 */
static bool read_mv(int i,int *mv)
{
    int raw=0,total=0;
    if (adc_oneshot_read(adc,inputs[i],&raw)!=ESP_OK) return false;
    for (int j=0;j<8;j++) {
        if (adc_oneshot_read(adc,inputs[i],&raw)!=ESP_OK) return false;
        total+=raw;
    }
    return adc_cali_raw_to_voltage(cal[i],(total+4)/8,mv)==ESP_OK;
}

/* 每个通道单独建立曲线校准。启动试读仅验证驱动能返回，绝不作为电源读数。 */
bool power_board_start(void)
{
    gpio_config_t id={.pin_bit_mask=(1ULL<<SENSE_ID)|(1ULL<<CURRENT_ID),.mode=GPIO_MODE_INPUT,.pull_up_en=GPIO_PULLUP_ENABLE};
    adc_oneshot_unit_init_cfg_t unit={.unit_id=ADC_UNIT_1};
    if (gpio_config(&id)!=ESP_OK || adc_oneshot_new_unit(&unit,&adc)!=ESP_OK) return false;
    for (int i=0;i<3;i++) {
        adc_oneshot_chan_cfg_t cfg={.bitwidth=ADC_BITWIDTH_DEFAULT,.atten=ADC_ATTEN_DB_12};
        adc_cali_curve_fitting_config_t curve={.unit_id=ADC_UNIT_1,.chan=inputs[i],
            .atten=cfg.atten,.bitwidth=cfg.bitwidth};
        int discard;
        if (adc_oneshot_config_channel(adc,inputs[i],&cfg)!=ESP_OK ||
            adc_cali_create_scheme_curve_fitting(&curve,&cal[i])!=ESP_OK ||
            !read_mv(i,&discard)) {
            /* 电流测量通道不可用时，保留已就绪的电压通道。 */
            if (i>0) return true;
            for (int j=0;j<3;j++) if (cal[j]) adc_cali_delete_scheme_curve_fitting(cal[j]);
            adc_oneshot_del_unit(adc);
            return false;
        }
    }
    current_adc=true;
    return true;
}

/* 接入稳定三次后才换算，在测量前后都检查识别脚。缺板不发布任何电压或电流。 */
uint32_t power_board_sample(uint16_t *mv,uint16_t *ma)
{
    static unsigned contact;
    if (gpio_get_level(SENSE_ID)) { contact=0; return POWER_UNPLUGGED; }
    if (contact<2) { contact++; return POWER_STARTING; }
    int v,i,ref;
    if (!read_mv(0,&v)) return POWER_ADC_ERROR;
    if (gpio_get_level(SENSE_ID)) { contact=0; return POWER_UNPLUGGED; }
    if (!power_voltage(v,mv)) return POWER_RANGE;
    *ma=NO_CURRENT;
    if (gpio_get_level(CURRENT_ID)) return POWER_VOLTAGE;
    if (!current_adc || !read_mv(1,&i) || !read_mv(2,&ref) || !power_scale(v,i,ref,mv,ma)) {
        return POWER_VOLTAGE_FAULT;
    }
    if (gpio_get_level(SENSE_ID)) { contact=0; *mv=*ma=0; return POWER_UNPLUGGED; }
    if (gpio_get_level(CURRENT_ID)) { *ma=NO_CURRENT; return POWER_VOLTAGE; }
    return POWER_OK;
}
