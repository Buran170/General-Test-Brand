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

/* ---------------- 硬件配置 ---------------- */

/*
 * PE9 = TIM1_CH1，PWM 输出。
 *
 * 定时器和引脚**由 CubeMX 生成**（.ioc 里 TIM1 Channel1 = PWM Generation CH1），
 * 这里只复用生成的 htim1 句柄，不再自己配 GPIO/时钟——否则会和
 * HAL_TIM_MspPostInit() 抢同一根脚。
 *
 * 注意 TIM1 是高级定时器：Init 里多一个 RepetitionCounter，
 * 且 HAL_TIM_PWM_Start 只启动主通道输出。
 */
#define ESC_TIM                 (&htim1)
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

static float    s_out;            /* 实际输出 % */
static float    s_target;         /* 目标 % */
static uint32_t s_last_tick;      /* 上次 Update 的时刻 */
static uint32_t s_last_cmd_ms;    /* 上次收到指令的时刻 */
static bool     s_armed;
static bool     s_timed_out;

/* TIM1 挂 APB2：1 us 计数基准（APB2 分频不为 1 时定时器时钟是 PCLK2 的两倍） */
static uint32_t esc_timer_clock(void)
{
    uint32_t pclk2 = HAL_RCC_GetPCLK2Freq();
    uint32_t hclk  = HAL_RCC_GetHCLKFreq();
    return (pclk2 == hclk) ? pclk2 : (pclk2 * 2U);
}

static void esc_write_pulse_us(uint32_t us)
{
    uint32_t min_us = ESC_PULSE_MIN_US;
    uint32_t max_us = ESC_PULSE_MAX_US;

    if (us < min_us) us = min_us;
    if (us > max_us) us = max_us;

    __HAL_TIM_SET_COMPARE(ESC_TIM, ESC_CHANNEL, us);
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
    /*
     * htim1 由 MX_TIM1_Init() 建好（.ioc 里 Channel1 = PWM Generation），
     * 但 Period 可能还是输入捕获时代的值（65535 → 15.3 Hz），
     * 这里强制把 PSC/ARR 改成 1 us 基准 + 50 Hz，避免依赖 .ioc 手填正确。
     */
    uint32_t tim_clk = esc_timer_clock();
    if (tim_clk < 1000000U) tim_clk = 1000000U;

    uint32_t psc = (tim_clk / 1000000U) - 1U;
    uint32_t arr = (1000000U / ESC_FRAME_HZ) - 1U;   /* 19999 */

    __HAL_TIM_SET_PRESCALER(ESC_TIM, psc);
    __HAL_TIM_SET_AUTORELOAD(ESC_TIM, arr);
    __HAL_TIM_SET_COMPARE(ESC_TIM, ESC_CHANNEL, ESC_PULSE_MIN_US);

    /* 若 .ioc 没把 TIM1 配成 PWM，这里补一次通道配置（幂等） */
    TIM_OC_InitTypeDef oc = {0};
    oc.OCMode     = TIM_OCMODE_PWM1;
    oc.Pulse      = ESC_PULSE_MIN_US;    /* 上电先给 0% */
    oc.OCPolarity = TIM_OCPOLARITY_HIGH;
    oc.OCFastMode = TIM_OCFAST_DISABLE;
    HAL_TIM_PWM_ConfigChannel(ESC_TIM, &oc, ESC_CHANNEL);

    s_out          = 0.0f;
    s_target       = 0.0f;
    s_armed        = false;
    s_timed_out    = false;
    s_last_tick    = HAL_GetTick();
    s_last_cmd_ms  = 0;

    /* 立刻开始输出 1000 us：电调解锁靠的就是这个 */
    if (HAL_TIM_PWM_Start(ESC_TIM, ESC_CHANNEL) != HAL_OK) {
        /* 起不来就别发指令，宁可不动 */
        return;
    }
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
