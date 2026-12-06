#ifndef __ESC_PWM_H__
#define __ESC_PWM_H__

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 标准电调 PWM 输出
 *   50 Hz 帧频，脉宽 1000 us = 0%，2000 us = 100%（中点 1500 us = 50%）
 *
 * 上电即输出 1000 us（0%），符合电调的解锁/待机约定；
 * 收到第一条 T= 指令后才跟随真实值。
 */

void ESC_Init(void);

/** 设置目标油门（0~100），内部按斜率限制，超范围自动截断 */
void ESC_SetThrottle(float pct);

/** 主循环里常调：推进斜坡 + 指令超时看门狗 */
void ESC_Update(void);

/** 当前实际输出（%），用于回显/调试 */
float ESC_GetOutput(void);

/** 是否已经收到过油门指令（没收到前一直输出 0%） */
bool ESC_Armed(void);

#ifdef __cplusplus
}
#endif

#endif
