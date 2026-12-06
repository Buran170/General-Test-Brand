#include "dyno.h"

static volatile uint32_t pulse_us;

void Dyno_BoardInit(void)
{
    /*
     * PE9 已经从「TIM1 输入捕获」改成「TIM1_CH1 PWM 输出」（驱动电调），
     * 所以这里**不能再启动输入捕获**——对一个 PWM 模式的定时器调
     * HAL_TIM_IC_Start 会返回错误，直接进 Error_Handler 卡在启动阶段。
     *
     * 油门反馈改为上报指令值（见 dyno.c 的 sample()）。
     */
    Dyno_SerialInit();
}

void HAL_TIM_IC_CaptureCallback(TIM_HandleTypeDef *h)
{
    if (h == &htim1 && h->Channel == HAL_TIM_ACTIVE_CHANNEL_2) {
        uint32_t end = HAL_TIM_ReadCapturedValue(h, TIM_CHANNEL_2);
        uint32_t start = HAL_TIM_ReadCapturedValue(h, TIM_CHANNEL_1);
        /* 保留原固件计数器跨界时加 65535 的计算方式。 */
        pulse_us = end >= start ? end-start : end+65535u-start;
    }
}

uint32_t Dyno_PulseUs(void) { return pulse_us; }
