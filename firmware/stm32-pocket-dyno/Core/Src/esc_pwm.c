/*
 * 标准电调 PWM 输出（50 Hz，1000~2000 us）
 *
 * ── 为什么是 50 Hz / 1000~2000 us ──
 * 这是航模/车模电调的通用协议：每 20 ms 一帧，脉宽 1000 us 对应油门 0%，
 * 2000 us 对应 100%。上电后必须先持续给 1000 us 一小段时间让电调完成解锁，
 * 期间给别的值电调要么不动，要么进入保护。
 *
 * ── 为什么要有斜率限制 ──
 * 电机急减速会变成发电机，动能倒灌回母线。母线电容吃不下就是电压尖峰，
 * 轻则过压保护、重则炸电容。所以下降斜率故意比上升慢得多。
 * 这一层是在 MCU 侧再兜一道底：即使上位机发来一个跳变值，也不会原样打到电调上。
 *
 * ── 为什么要有看门狗 ──
 * 上位机（P4 / PC）掉线后如果一直保持最后的油门，电机就停不下来。
 * 超过 ESC_TIMEOUT_MS 没收到新指令，就按下降斜率自动回到 0。
 */
#include "esc_pwm.h"
#include "dyno.h"
#include "main.h"

/* ---------------- 硬件配置：换引脚只改这一段 ---------------- */

#define ESC_TIM                 TIM4
#define ESC_TIM_CLK_ENABLE()    __HAL_RCC_TIM4_CLK_ENABLE()
#define ESC_GPIO_CLK_ENABLE()   __HAL_RCC_GPIOD_CLK_ENABLE()
#define ESC_GPIO_PORT           GPIOD
#define ESC_GPIO_PIN            GPIO_PIN_12
#define ESC_GPIO_AF             GPIO_AF2_TIM4
#define ESC_CHANNEL             TIM_CHANNEL_1

/* ---------------- 协议参数 ---------------- */

#define ESC_FRAME_HZ            50U        /* 20 ms 一帧 */
#define ESC_PULSE_MIN_US        1000U      /* 0%   */
#define ESC_PULSE_MAX_US        2000U      /* 100% */

/* ---------------- 安全参数 ---------------- */

#define ESC_SLEW_UP_PCT_S       100.0f     /* 上升 100 %/s：0→100 要 1 s */
#define ESC_SLEW_DOWN_PCT_S      35.0f     /* 下降  35 %/s：100→0 要 2.9 s（更慢） */
#define ESC_TIMEOUT_MS          500U       /* 500 ms 没新指令就自动回落 */
#define ESC_MAX_TARGET_JUMP     50.0f      /* 单条指令允许的最大跳变（%，保险丝） */

static TIM_HandleTypeDef s_htim;

static float    s_out;            /* 实际输出 % */
static float    s_target;         /* 目标 % */
static uint32_t s_last_tick;      /* 上次 Update 的时刻 */
static uint32_t s_last_cmd_ms;    /* 上次收到指令的时刻 */
static bool     s_armed;
static bool     s_timed_out;

/* 1 us 计数基准：APB1 定时器时钟（PCLK1 x2，除数为 1 时就是 PCLK1） */
static uint32_t esc_timer_clock(void)
{
    uint32_t pclk1 = HAL_RCC_GetPCLK1Freq();
    uint32_t hclk  = HAL_RCC_GetHCLKFreq();
    return (pclk1 == hclk) ? pclk1 : (pclk1 * 2U);
}

static void esc_write_pulse_us(uint32_t us)
{
    uint32_t min_us = ESC_PULSE_MIN_US;
    uint32_t max_us = ESC_PULSE_MAX_US;

    if (us < min_us) us = min_us;
    if (us > max_us) us = max_us;

    __HAL_TIM_SET_COMPARE(&s_htim, ESC_CHANNEL, us);
}

static void esc_write_percent(float pct)
{
    if (pct < 0.0f)   pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;

    float span = (float)(ESC_PULSE_MAX_US - ESC_PULSE_MIN_US);
    esc_write_pulse_us((uint32_t)((float)ESC_PULSE_MIN_US + pct * span / 100.0f + 0.5f));
}

void ESC_Init(void)
{
    ESC_GPIO_CLK_ENABLE();
    ESC_TIM_CLK_ENABLE();

    /* 引脚复用推挽 */
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin       = ESC_GPIO_PIN;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_NOPULL;
    gpio.Speed     = GPIO_SPEED_FREQ_HIGH;
    gpio.Alternate = ESC_GPIO_AF;
    HAL_GPIO_Init(ESC_GPIO_PORT, &gpio);

    /*
     * 计时基准做成 1 us/Tick：
     *   PSC = tim_clk / 1MHz - 1
     *   ARR = 1MHz / 50Hz - 1 = 19999  -> 一帧 20 ms
     *   于是 CCR 直接就是脉宽微秒数，改油门不用再算。
     */
    uint32_t tim_clk = esc_timer_clock();
    if (tim_clk < 1000000U) tim_clk = 1000000U;

    s_htim.Instance               = ESC_TIM;
    s_htim.Init.Prescaler         = (tim_clk / 1000000U) - 1U;
    s_htim.Init.CounterMode       = TIM_COUNTERMODE_UP;
    s_htim.Init.Period            = (1000000U / ESC_FRAME_HZ) - 1U;
    s_htim.Init.ClockDivision     = TIM_CLOCKDIVISION_DIV1;
    s_htim.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;
    if (HAL_TIM_PWM_Init(&s_htim) != HAL_OK) {
        /* 初始化失败就别开输出，宁可不动 */
        return;
    }

    TIM_OC_InitTypeDef oc = {0};
    oc.OCMode     = TIM_OCMODE_PWM1;
    oc.Pulse      = ESC_PULSE_MIN_US;    /* 上电先给 0% */
    oc.OCPolarity = TIM_OCPOLARITY_HIGH;
    oc.OCFastMode = TIM_OCFAST_DISABLE;
    if (HAL_TIM_PWM_ConfigChannel(&s_htim, &oc, ESC_CHANNEL) != HAL_OK) {
        return;
    }

    s_out          = 0.0f;
    s_target       = 0.0f;
    s_armed        = false;
    s_timed_out    = false;
    s_last_tick    = HAL_GetTick();
    s_last_cmd_ms  = 0;

    /* 立刻开始输出 1000 us：电调解锁靠的就是这个 */
    HAL_TIM_PWM_Start(&s_htim, ESC_CHANNEL);
    esc_write_pulse_us(ESC_PULSE_MIN_US);
}

void ESC_SetThrottle(float pct)
{
    if (pct < 0.0f)   pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;

    /* 第一道校验：单条指令不许跳太多（防止协议错乱/位翻转造成满油门） */
    if (s_armed) {
        float jump = pct - s_target;
        if (jump >  ESC_MAX_TARGET_JUMP) pct = s_target + ESC_MAX_TARGET_JUMP;
        if (jump < -ESC_MAX_TARGET_JUMP) pct = s_target - ESC_MAX_TARGET_JUMP;
    }

    s_target      = pct;
    s_armed       = true;
    s_timed_out   = false;
    s_last_cmd_ms = HAL_GetTick();
}

void ESC_Update(void)
{
    uint32_t now = HAL_GetTick();
    uint32_t dt_ms = now - s_last_tick;

    if (dt_ms == 0U) return;
    if (dt_ms > 100U) dt_ms = 100U;    /* 卡住过就别一次补太多步 */
    s_last_tick = now;

    /* 第二道：指令超时 -> 目标归零，再按下降斜率慢慢退 */
    float target = s_target;
    if (s_armed && (now - s_last_cmd_ms) > ESC_TIMEOUT_MS) {
        if (!s_timed_out) {
            s_timed_out = true;
            Dyno_Print("ESC: throttle timeout, ramping to 0\r\n");
        }
        target = 0.0f;
    }

    /* 斜坡：按 %/s 折算到本帧 */
    float step_up   = ESC_SLEW_UP_PCT_S   * (float)dt_ms / 1000.0f;
    float step_down = ESC_SLEW_DOWN_PCT_S * (float)dt_ms / 1000.0f;

    float d = target - s_out;
    if (d >  step_up)   d =  step_up;
    if (d < -step_down) d = -step_down;

    s_out += d;
    if (s_out < 0.0f)   s_out = 0.0f;
    if (s_out > 100.0f) s_out = 100.0f;

    esc_write_percent(s_out);
}

float ESC_GetOutput(void) { return s_out; }

bool ESC_Armed(void) { return s_armed; }
