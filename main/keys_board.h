/**
 * @file  keys_board.h
 * @brief 把微雪转接板的两颗白键和外部灯控接到 EV 板的 GPIO。
 *
 * 【新人导读】J1 是 EV 板排针，J2 是转接板插座。两板共地，按键松开为 3.3 V，按下为低电平。
 * GPIO4 只向外部开关发指令。灯环的 5 V 工作电流由外部开关承担。
 */
#pragma once
#include "driver/gpio.h"
#define KEYS_SW1_GPIO GPIO_NUM_2  /* J1.21 → J2.2 KEY_PWR */
#define KEYS_SW2_GPIO GPIO_NUM_3  /* J1.19 → J2.1 KEY_NC */
#define KEYS_EN_GPIO  GPIO_NUM_4  /* J1.18 → 3.3 V 高有效开关输入，外接下拉 */
_Static_assert(KEYS_SW1_GPIO != KEYS_SW2_GPIO && KEYS_SW1_GPIO != KEYS_EN_GPIO &&
               KEYS_SW2_GPIO != KEYS_EN_GPIO, "Wrong key mapping");

/**
 * @brief 使用 ESP-IDF 的 GPIO 驱动初始化灯控输出和两路按键输入。
 * @return 三步全部成功才返回 true。任一步失败就停止后续配置，已配置的引脚保持原状。
 */
static bool keys_board_start(void)
{
    gpio_config_t out = {.pin_bit_mask = 1ULL << KEYS_EN_GPIO, .mode = GPIO_MODE_OUTPUT};
    gpio_config_t in = {.pin_bit_mask = (1ULL << KEYS_SW1_GPIO) | (1ULL << KEYS_SW2_GPIO),
                        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    /* 先把输出锁存器置低再启用输出，复位到此之前仍需外部下拉保持关闭。 */
    return gpio_set_level(KEYS_EN_GPIO, 0) == ESP_OK && gpio_config(&out) == ESP_OK &&
           gpio_config(&in) == ESP_OK;
}

/**
 * @brief 写入外部灯环开关的使能电平。
 * @param on 为 true 时输出高电平，false 时输出低电平。
 * @return true 只说明 GPIO 写入成功。板上没有反馈信号判断灯环是否亮起。
 */
static bool keys_board_lamp(bool on) { return gpio_set_level(KEYS_EN_GPIO, on) == ESP_OK; }

/**
 * @brief 读取两路低有效按键，并把电平转换成按下标志。
 * @return 0 表示松开，1 表示 SW1，2 表示 SW2，3 表示两键同时按下。消抖由 scan_action() 完成。
 */
static unsigned keys_board_pressed(void)
{
    return (!gpio_get_level(KEYS_SW1_GPIO) ? 1u : 0u) | (!gpio_get_level(KEYS_SW2_GPIO) ? 2u : 0u);
}
