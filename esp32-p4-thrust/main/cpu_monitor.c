/*
 * 真实 CPU / FPS 监视
 *
 * 为什么不用 LVGL 自带的 perf monitor：
 *   它的 "CPU" 是 LVGL 任务自己的占用指标，实测显示 100% 时系统其实 95% 空闲；
 *   它的 "FPS" 数的是 LV_EVENT_REFR_READY —— 那个事件每个刷新周期都发，
 *   哪怕这一帧什么都没重绘。所以两个数都是假的。
 *
 * 这里：
 *   FPS —— 数 LV_EVENT_RENDER_READY（只有真的渲染了才发）
 *   CPU —— 用 uxTaskGetSystemState 取 IDLE0/IDLE1 的运行微秒数，
 *          占用率 = 100 - 空闲时间 / (经过时间 × 核数)
 */

#include "cpu_monitor.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "hw_probe.h"

static const char *TAG = "cpu_mon";

static lv_obj_t   *s_label;
static uint32_t    s_frames;       /* 本统计周期内渲染完成的帧数 */
static int64_t     s_us_last;
static uint32_t    s_idle_last;    /* 所有核空闲时间之和（us） */
static uint32_t    s_log_div;

/*
 * 充电状态推断。
 *
 * 板上没有充电管理 IC（I2C 只扫到触摸/编解码/麦克风），也没有 STAT 引脚，
 * 只能从电池电压猜。这块板实测：
 *     插 USB（充电）  3.90~3.93 V
 *     拔掉（电池供电） 3.60 V 左右
 *
 * 一开始只用"1 秒内跳变 > 0.15V"识别插拔，结果一直是"未知"——
 * 因为插拔时整板可能掉电重启，状态被清零，而且拔掉 USB 后串口也断了看不到日志。
 * 改成**绝对阈值 + 迟滞**，上电即可判断，不需要先观察到一次跳变：
 *     > 3.80 V  -> 充电中
 *     < 3.70 V  -> 电池供电
 *     中间 100 mV 死区保持原状态，防止在边界抖动
 *
 * 注意：电池充满后（4.1~4.2V）靠电池供电也会被误判成"充电中"。
 * 真要精确得找一个 STAT 引脚或用带电量计的充电 IC。
 */
#define CHG_HI_V   3.80f
#define CHG_LO_V   3.70f

static float s_v_prev;
static int   s_chg_state;   /* 0=未知 1=充电中 2=电池供电 */

/* 每渲染完成一帧 +1 */
static void on_render_ready(lv_event_t *e)
{
    (void)e;
    s_frames++;
}

/* 取所有 IDLE 任务的运行时间之和（单位 us），顺便返回核数 */
static uint32_t read_idle_us(int *cores_out)
{
    enum { MAX_TASKS = 32 };
    static TaskStatus_t arr[MAX_TASKS];

    uint32_t n = uxTaskGetSystemState(arr, MAX_TASKS, NULL);
    uint32_t idle = 0;
    int cores = 0;

    for (uint32_t i = 0; i < n; i++) {
        if (strncmp(arr[i].pcTaskName, "IDLE", 4) == 0) {
            idle += (uint32_t)arr[i].ulRunTimeCounter;
            cores++;
        }
    }

    if (cores_out) *cores_out = cores > 0 ? cores : 1;
    return idle;
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;

    int64_t  now  = esp_timer_get_time();
    int      cores = 1;
    uint32_t idle = read_idle_us(&cores);

    int64_t dt_us = now - s_us_last;
    if (dt_us <= 0) return;

    uint32_t d_idle = idle - s_idle_last;

    /* 两个核的经过时间加起来才是"总可用时间"，不然一核满载一核闲着会被算成 0% */
    uint32_t idle_pct = (uint32_t)((uint64_t)d_idle * 100 /
                                   ((uint64_t)dt_us * (uint64_t)cores));

    if (idle_pct > 100) idle_pct = 100;
    int cpu = 100 - (int)idle_pct;

    uint32_t fps = (uint32_t)((uint64_t)s_frames * 1000000 / (uint64_t)dt_us);

    if (s_label) {
        char buf[64];
        float vbat = hw_bat_voltage();

        /*
         * 判定顺序很重要：
         *   1) 还没判过（state==0）-> 直接按 3.80V 一刀切，必须给出结果
         *      否则拔电后电压落在死区里，会永远停在"未知"（踩过）
         *   2) 已经判过 -> 用迟滞，避免在边界抖动
         */
        if (vbat > 0) {
            if (s_chg_state == 0) {
                s_chg_state = (vbat >= 3.80f) ? 1 : 2;
            } else if (vbat > 3.82f) {
                s_chg_state = 1;
            } else if (vbat < 3.74f) {
                s_chg_state = 2;
            }
        }

        const char *tag = " ?";
        if (s_chg_state == 1)      tag = " CHG";
        else if (s_chg_state == 2) tag = " BAT";

        if (vbat > 0) {
            snprintf(buf, sizeof(buf), "FPS %u  CPU %d%%  %.2fV%s",
                     (unsigned)fps, cpu, (double)vbat, tag);
        } else {
            snprintf(buf, sizeof(buf), "FPS %u  CPU %d%%", (unsigned)fps, cpu);
        }
        if (strcmp(lv_label_get_text(s_label), buf) != 0) {
            lv_label_set_text(s_label, buf);
        }

        s_v_prev = vbat;
    }

    /* 每 5 秒打一次日志，方便和实测对照 */
    if (++s_log_div >= 5) {
        s_log_div = 0;
        float vb = hw_bat_voltage();
        ESP_LOGI(TAG, "fps=%u cpu=%d%% (idle %u%%) bat=%.2fV state=%d",
                 (unsigned)fps, cpu, (unsigned)idle_pct, (double)vb, s_chg_state);
    }

    s_frames = 0;
    s_idle_last = idle;
    s_us_last = now;
}

void cpu_monitor_init(void)
{
    lv_display_t *disp = lv_display_get_default();
    if (!disp) {
        ESP_LOGW(TAG, "no display");
        return;
    }

    lv_display_add_event_cb(disp, on_render_ready, LV_EVENT_RENDER_READY, NULL);

    s_label = lv_label_create(lv_layer_top());
    lv_label_set_text(s_label, "FPS -   CPU -");
    lv_obj_set_style_text_font(s_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_label, lv_color_hex(0x5A6675), 0);
    lv_obj_set_style_bg_opa(s_label, LV_OPA_TRANSP, 0);
    lv_obj_align(s_label, LV_ALIGN_BOTTOM_RIGHT, -8, -6);

    s_us_last = esp_timer_get_time();
    s_idle_last = read_idle_us(NULL);

    lv_timer_create(tick_cb, 1000, NULL);

    ESP_LOGI(TAG, "monitor started");
}
