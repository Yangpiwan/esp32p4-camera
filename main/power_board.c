/**
 * @file  power_board.c
 * @brief 识别电源采样板，将引脚上的电压转换成数字，再交给 power_log.c 换算。
 *
 * 【新人导读】J15 是相机的 USB 供电口，J1 是连接采样板的排针。采样板先把信号处理成
 * 芯片可以读取的低电压，不能把 5 V 原信号直接接到采样引脚上。
 *   J1.13 读供电电压的一半。J1.11、J1.12 分别读电流放大器的输出和基准电压。
 *   两路相减后才能换算出电流，少其中任何一路都只报告电压。
 * GPIO 是可读高低电平的引脚，这里用它确认接了哪种板。ADC 是将模拟电压转成数字的电路。
 */
#include "power_board.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "soc/adc_channel.h"
#define SENSE_ID GPIO_NUM_23 /* J1.7 默认读高。插板后通过 1 kΩ 电阻接地，读低表示小板在位。 */
#define CURRENT_ID GPIO_NUM_5 /* J1.16 只有带电流放大器的小板才通过 1 kΩ 接地，读低表示可尝试测电流。 */
static bool current_adc; /* 输出、基准两路都配置和试读成功后置为 true。 */
/* 三路 ADC 输入：0=电压分压 1=INA181A2 电流放大输出 2=INA181A2 基准 */
static const adc_channel_t inputs[]={
    ADC1_GPIO20_CHANNEL, /* J1.13 分压 */
    ADC1_GPIO21_CHANNEL, /* J1.11 INA181A2 OUT */
    ADC1_GPIO22_CHANNEL  /* J1.12 INA181A2 REF */
};
static adc_oneshot_unit_handle_t adc; /* 驱动提供的 ADC1 操作入口，每次调用读取一个通道。 */
static adc_cali_handle_t cal[3];      /* 三路各自的电压校准曲线 */

/**
 * @brief 把指定引脚的原始读数转换成校准后的毫伏值。
 * 先丢弃切换通道后的第一次读数，再用接下来的 8 次取平均，减少单次波动。
 * @param i inputs 表中的下标。0 读分压，1 读放大器输出，2 读基准电压。
 * @param mv 输出的是芯片引脚电压，并非 J15 供电线的原始电压。
 * @return 任一次读取或最后一步校准失败都返回 false，调用方丢弃这一路的读数。
 */
static bool read_mv(int i,int *mv)
{
    int raw=0,total=0;
    if (adc_oneshot_read(adc,inputs[i],&raw)!=ESP_OK) return false;
    for (int j=0;j<8;j++) {
        if (adc_oneshot_read(adc,inputs[i],&raw)!=ESP_OK) return false;
        total+=raw;
    }
    /* 整数除法会去掉小数。先加 4 再除 8，相当于把平均值四舍五入到整数。 */
    return adc_cali_raw_to_voltage(cal[i],(total+4)/8,mv)==ESP_OK;
}

/**
 * @brief 开机配置两根识别脚，再按电压、放大输出、基准电压的顺序逐路配置 ADC。
 * 每个通道都建立独立的校准曲线。试读只确认驱动能否返回数据，结果不作为正式采样。
 * @return 识别脚、ADC 单元或第一路电压初始化失败会返回 false。
 *         只要第一路可用，即使测不了电流也保留电压功能并返回 true。
 */
bool power_board_start(void)
{
    /* 两根识别脚使用内部上拉，没接小板时也有确定的高电平。 */
    gpio_config_t id={.pin_bit_mask=(1ULL<<SENSE_ID)|(1ULL<<CURRENT_ID),.mode=GPIO_MODE_INPUT,.pull_up_en=GPIO_PULLUP_ENABLE};
    adc_oneshot_unit_init_cfg_t unit={.unit_id=ADC_UNIT_1};
    if (gpio_config(&id)!=ESP_OK || adc_oneshot_new_unit(&unit,&adc)!=ESP_OK) return false;
    for (int i=0;i<3;i++) {
        /* 采样时的输入衰减和位数要与校准曲线一致，否则同一数字会换算成错误的电压。 */
        adc_oneshot_chan_cfg_t cfg={.bitwidth=ADC_BITWIDTH_DEFAULT,.atten=ADC_ATTEN_DB_12};
        adc_cali_curve_fitting_config_t curve={.unit_id=ADC_UNIT_1,.chan=inputs[i],
            .atten=cfg.atten,.bitwidth=cfg.bitwidth};
        int discard;
        if (adc_oneshot_config_channel(adc,inputs[i],&cfg)!=ESP_OK ||
            adc_cali_create_scheme_curve_fitting(&curve,&cal[i])!=ESP_OK ||
            !read_mv(i,&discard)) {
            /* i 大于 0 表示电压已就绪，可以保留。若第一路就失败，需释放已分配的校准和采样资源。 */
            if (i>0) return true;
            for (int j=0;j<3;j++) if (cal[j]) adc_cali_delete_scheme_curve_fitting(cal[j]);
            adc_oneshot_del_unit(adc);
            return false;
        }
    }
    current_adc=true;
    return true;
}

/**
 * @brief 读取本轮电源数据。先确认小板在位，测完后再检查，以免把拔板时的波动记成真实读数。
 * @param mv 输出换算后的 J15 供电电压（毫伏）。
 * @param ma 输出换算后的电流（毫安），仅有电压时用 NO_CURRENT 占位。
 * @return POWER_OK 可使用两项。POWER_VOLTAGE 和 POWER_VOLTAGE_FAULT 只使用电压。
 *         未接板、接触未稳定或电压测量失败时，两项都不要使用。
 */
uint32_t power_board_sample(uint16_t *mv,uint16_t *ma)
{
    static unsigned contact; /* 只记录前两次连续在位。第三次才测量，拔出后重新计数。 */
    if (gpio_get_level(SENSE_ID)) { contact=0; return POWER_UNPLUGGED; }
    if (contact<2) { contact++; return POWER_STARTING; }
    int v,i,ref;
    if (!read_mv(0,&v)) return POWER_ADC_ERROR;
    if (gpio_get_level(SENSE_ID)) { contact=0; return POWER_UNPLUGGED; } /* 测后复查：中途拔板 */
    if (!power_voltage(v,mv)) return POWER_RANGE;
    /* 到这里电压已通过量程检查。先标明电流未知，两路都读到并换算成功后才有真实电流。 */
    *ma = NO_CURRENT;
    uint32_t result = POWER_VOLTAGE;
    if (!gpio_get_level(CURRENT_ID)) {
        /* 两路都读通且换算成功，才能使用电流。失败时先保留电压，等下面复查整块板是否还在。 */
        result = POWER_VOLTAGE_FAULT;
        if (current_adc && read_mv(1, &i) && read_mv(2, &ref) && power_scale(v, i, ref, mv, ma)) {
            result = POWER_OK;
        }
    }
    /* 读电流失败也可能是中途拔板。此时两项都要丢弃，重插后重新等两次采样确认在位。 */
    if (gpio_get_level(SENSE_ID)) {
        contact = 0;
        *mv = *ma = 0;
        return POWER_UNPLUGGED;
    }
    /* 仅电流通道在采样中断开时，先前测到的电压仍可用。 */
    if (result == POWER_OK && gpio_get_level(CURRENT_ID)) {
        *ma = NO_CURRENT;
        return POWER_VOLTAGE;
    }
    return result;
}
