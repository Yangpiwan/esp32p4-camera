/**
 * @file  power_log.h
 * @brief 规定电源采样状态、统计记录和查询格式，供采样任务与电脑读取接口共用。
 *
 * 【新人导读】power_board.c 读引脚，power_log.c 换算并统计，power_service.c 负责保存和查询。
 * 通常每 250 毫秒采样一次。第一次统计约 10 秒，之后每段约 60 秒，历史最多保存 32 条。
 * 实时查询读最近一次样本，历史查询读一段时间的平均值、最大值和最小值。
 * 记录内时间是从本次开机起算的毫秒数。跨次开机要先看 session，再比较时间。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
/* 历史有 32 个循环使用的位置。采样间隔以毫秒计。"PWR1" 帮助识别电源记录格式。 */
enum { POWER_SLOTS=32, POWER_PERIOD_MS=250, POWER_MAGIC=0x31525750u };
/* 先看状态，再使用数据。OK 有电压和电流。VOLTAGE 只有电压，VOLTAGE_FAULT 表示电流测量异常但电压可用。
 * STARTING 还在等待稳定，UNPLUGGED 未接板，ADC_ERROR 采样不可用，RANGE 电压超范围。
 * STALE 表示实时读数超过 1.5 秒，MISSING 表示没有查到指定的历史记录。 */
enum { POWER_STARTING, POWER_UNPLUGGED, POWER_OK, POWER_ADC_ERROR, POWER_RANGE, POWER_STALE, POWER_MISSING, POWER_VOLTAGE, POWER_VOLTAGE_FAULT };
/* 这些标志可以同时出现。ADC_READY 表示采样硬件已初始化，SAVE_ERROR 表示保存异常，BAD_RECORD 表示发现坏记录。 */
enum { POWER_ADC_READY=1, POWER_SAVE_ERROR=2, POWER_BAD_RECORD=4 };

/**
 * @brief 一段时间的电源统计。保存时填写完整记录，实时查询只用其中部分字段。
 */
typedef struct {
    uint32_t seq, session, start_ms, end_ms; /* seq 是记录序号。session 取本次开机首条记录的预定序号。后两项是首末样本时间（毫秒）。 */
    uint16_t mv, ma, min_mv, max_mv, min_ma, max_ma, samples, reserved; /* 前六项是电压、电流的均值和极值，单位为毫伏、毫安。最后两项是样本数和固定为 0 的保留位。 */
} power_record_t;

/**
 * @brief 当前统计时段。采样时逐次更新总和与极值，到时间再算平均值。
 */
typedef struct {
    power_record_t row; /* 正在攒的记录 */
    uint32_t sum_mv, sum_ma; /* 均值用的累加器 */
} power_window_t;

/**
 * @brief 内存中的历史表。写满 32 条后从头覆盖，第 33 条会占用第 1 条的位置。
 */
typedef struct {
    power_record_t rows[POWER_SLOTS];
    uint32_t newest, count; /* 最新序号；已用槽位数 */
} power_ring_t;
#define NO_CURRENT UINT16_MAX  /* 65535 只表示缺少电流读数。显示和导出时需要留空，不可当成实测电流。 */

/**
 * @brief 把采样板读到的一半电压还原成供电线上的实际电压。
 * @param divider_mv 分压后的毫伏数，允许 1750～2850。
 * @param mv 换算得到的供电电压，单位为毫伏。
 * @return false 表示读数超出可用范围，本次电压无效。
 */
bool power_voltage(int divider_mv,uint16_t *mv);

/**
 * @brief 用三路引脚电压计算供电电压和负载电流。
 * @param divider_mv 分压，out_mv 为放大器输出，ref_mv 为基准电压，单位均为毫伏。
 * @param mv 输出电压（毫伏），ma 输出电流（毫安）。
 * @return true 表示两项均有效。若仅电流测量失败，采样板模块可以保留先前单独核对过的电压。
 */
bool power_scale(int divider_mv, int out_mv, int ref_mv, uint16_t *mv, uint16_t *ma);

/**
 * @brief 写入或恢复历史前检查单条记录的编号、时间跨度、样本数和取值范围。
 * @return false 表示该记录不宜加入历史表。存储校验值另由 power_service.c 检查。
 */
extern bool power_valid(const power_record_t *r);

/**
 * @brief 把已验证的 row 复制到 ring。序号减 1 后对 32 取余决定放在哪个位置，旧位置会被复用。
 */
void power_insert(power_ring_t *ring,const power_record_t *row);

/**
 * @brief 按序号查历史。位置会被复用，必须再核对存放的记录编号。
 * @return 找不到返回 NULL。找到时返回表内地址，释放访问锁前应先取出需要的字段。
 */
const power_record_t *power_lookup(const power_ring_t *ring,uint32_t seq);

/**
 * @brief 加入一个有效样本，判断该段统计是否完成。
 * @param window 本轮统计使用的临时数据，调用者处理完一条记录后清空。
 * @param elapsed 开机至本次测量的毫秒数。mv 为毫伏，ma 为毫安或 NO_CURRENT。
 * @param first 第一次统计约 10 秒，之后约 60 秒。
 * @return true 表示平均值已算好，还需调用方补齐序号和开机标识、提交并读回。
 */
bool power_collect(power_window_t *window,uint32_t elapsed,uint16_t mv,uint16_t ma,bool first);

/**
 * @brief app_main 第 6 步调用。恢复历史，再启动采样任务。即使监测失败也继续启动视频。
 */
void power_start(void);

/**
 * @brief 升级前等待正在进行的测量或保存结束，再要求采样任务退出。重启后重新建任务。
 */
void power_pause(void);

/**
 * @brief 正常启动或试运行通过后，允许把接下来的有效样本计入历史。
 */
void power_confirm(void);

/**
 * @brief 给 J15 维护接口准备一份电源数据，具体字段见 power_service.c。
 * @param seq 为 0 时查询实时样本，其他值查该序号的历史记录。
 * @param fields 输出 16 个 32 位整数。先读第 1 号字段的状态，再使用测量值。
 *               第 15 号字段在实时查询时表示距采样多久（毫秒），历史查询时表示样本数。
 */
void power_read(uint32_t seq, uint32_t fields[16]);
