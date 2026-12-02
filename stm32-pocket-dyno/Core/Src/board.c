#include "dyno.h"

static volatile uint32_t pulse_us;

void Dyno_BoardInit(void)
{
    /* CubeMX 已配置输入捕获；外设就绪后启动计数和串口接收。 */
    if (HAL_TIM_IC_Start(&htim1, TIM_CHANNEL_1) != HAL_OK ||
        HAL_TIM_IC_Start_IT(&htim1, TIM_CHANNEL_2) != HAL_OK) Error_Handler();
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
