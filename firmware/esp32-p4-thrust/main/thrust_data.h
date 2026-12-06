#ifndef __THRUST_DATA_H__
#define __THRUST_DATA_H__

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 与上位机 index.html 的实时数据结构一致 */
typedef struct {
    float t;         /* s   */
    float thrust;    /* N   */
    float power;     /* W   */
    float throttle;  /* %   */
    float voltage;   /* V   */
    float current;   /* A   */
} thrust_sample_t;

/**
 * @brief 启动数据层：推力计串口（UART1）+ 演示发生器 + 诊断日志
 *
 * P4 板 40PIN 排座上的接线（本工程默认）：
 *   排座 15 号 GPIO21  <-  推力计 TX     (P4 RX)
 *   排座 17 号 GPIO22  ->  推力计 RX     (P4 TX)
 *   排座 19 号 GND     --- 共地
 *
 * 注意：排座 7/9 号（GPIO37/38）是 UART0 控制台脚，不能拿来接推力计，
 * 否则会把自己的日志读回来形成自激循环。
 */
esp_err_t thrust_data_init(void);

const thrust_sample_t *thrust_data_latest(void);
uint32_t thrust_data_seq(void);
bool     thrust_data_is_live(void);
void     thrust_data_clear(void);

void thrust_demo_set(bool on);
bool thrust_demo_get(void);

esp_err_t thrust_meter_cmd(char cmd);
esp_err_t thrust_meter_send(const char *text);

/**
 * @brief 原样发字节，不追加 \r
 *
 * 用于上位机协议里的 `T=45.0\n` 这类自带终止符的指令（20 Hz）。
 */
esp_err_t thrust_meter_send_raw(const char *text);
bool      thrust_meter_ready(void);

void thrust_data_pause(bool paused);
bool thrust_data_paused(void);

bool thrust_meter_var(int idx, float *out);

/** 串口回环自测：自己发一行数据看能不能解析回来（不接硬件也能验链路） */
esp_err_t thrust_data_selftest(void);

/** 调试开关：每条解析不了的行立刻打印（看推力计原始回复用） */
void thrust_data_set_verbose(bool on);

/**
 * @brief 取出自上次调用以来的新样本（最多 max 个），返回个数
 *
 * 给曲线用：UI 按 20ms 取一次，一次可能拿到 1~3 个点，
 * 这样 50Hz 的数据不会被抽稀成 10Hz。
 */
int thrust_data_drain(thrust_sample_t *out, int max);

/** 串口累计收到的字节数 / 行数（自检页诊断用） */
uint32_t thrust_data_rx_bytes(void);
uint32_t thrust_data_rx_lines(void);

/**
 * @brief 从网络喂入原始字节（Wi-Fi 转发来的串口数据）
 *
 * 和 UART 那条路共用同一套行解析，上层无感。
 */
void thrust_data_feed_net(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif
