/*
 * 推力测试界面（ESP32-P4-WIFI6-Touch-LCD-4.3，横屏 800x480）
 *
 * 逻辑照上位机 index.html 的实时页：
 *   推力(N) 走左轴（自适应上限），油门(%) 走右轴（固定 0~100）
 *   功率只给数字：LVGL 的 chart 只有两个 Y 轴，三种量纲塞不下
 *
 * 布局：
 *   左上 标题 + 右上 LIVE 标记
 *   左侧 580x310 曲线区，四周是坐标尺
 *   右侧一列数字：Thrust / Power / Throttle / Voltage / Current
 *   底部按钮：START-STOP / Reset / Tare / Set / Clear
 */

#include "ui_thrust.h"

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bsp/esp-bsp.h"
#include "recorder.h"
#include "thrust_data.h"
#include "ui_settings.h"

static const char *TAG = "ui_thrust";

#define SCR_W 800
#define SCR_H 480

/* 曲线区几何 */
#define CH_X 16
#define CH_Y 60
#define CH_W 584
#define CH_H 284

#define COL_BG     lv_color_hex(0x0E1216)
#define COL_PANEL  lv_color_hex(0x1A2028)
#define COL_TEXT   lv_color_hex(0xE8EEF5)
#define COL_DIM    lv_color_hex(0x8FA0B5)
#define COL_THRUST lv_color_hex(0x4C9AFF)
#define COL_THROT  lv_color_hex(0xFFB84C)
#define COL_OK     lv_color_hex(0x3DD68C)
#define COL_WARN   lv_color_hex(0xFFB020)
#define COL_ACCENT lv_color_hex(0x3D8BFD)

/* ---------------- 可显示的曲线 ---------------- */

typedef struct {
    const char *name;
    const char *unit;
    uint32_t    color;
    float       scale;   /* 图表单位 / 实际单位（整数化时保留精度） */
    float       max;     /* 纵轴上限（实际单位） */
    bool        fixed;   /* true = 不自动缩放（百分比这类固定量程） */
    float       val;     /* 最新值 */
} channel_t;

enum { CH_THRUST, CH_THROTTLE, CH_POWER, CH_VOLTAGE, CH_CURRENT, CH_NUM };

static channel_t s_ch[CH_NUM] = {
    [CH_THRUST]   = { "Thrust",   "N", 0x4C9AFF, 10.0f,  20.0f, false, 0 },
    [CH_THROTTLE] = { "Throttle", "%", 0xFFB84C,  1.0f, 100.0f, true,  0 },
    [CH_POWER]    = { "Power",    "W", 0xFF6B6B,  1.0f, 200.0f, false, 0 },
    [CH_VOLTAGE]  = { "Voltage",  "V", 0x3DD68C, 10.0f,  20.0f, false, 0 },
    [CH_CURRENT]  = { "Current",  "A", 0xB48CFF, 10.0f,  20.0f, false, 0 },
};

/* 两个槽位：slot0 -> 左轴，slot1 -> 右轴；最多同时两条 */
static int s_sel[2] = { CH_THRUST, CH_THROTTLE };
static int s_sel_n  = 2;

static lv_obj_t *s_chart;
static lv_chart_series_t *s_ser_a;   /* 左轴 */
static lv_chart_series_t *s_ser_b;   /* 右轴 */
static lv_obj_t *s_chip[CH_NUM];

static lv_obj_t *s_axis_max;
static lv_obj_t *s_axis_max_b;
static lv_obj_t *s_tag;
static lv_obj_t *s_run_btn;

static lv_obj_t *s_val_thrust;
static lv_obj_t *s_val_power;
static lv_obj_t *s_val_throttle;
static lv_obj_t *s_val_voltage;
static lv_obj_t *s_val_current;

static bool     s_running = false;
static int      s_top_state = -1;

/* 弹窗 */
static lv_obj_t *s_tare_modal = NULL;
static lv_obj_t *s_set_overlay = NULL;
static lv_obj_t *s_edit_modal = NULL;
static lv_obj_t *s_edit_ta = NULL;
static lv_obj_t *s_var_label[5] = {0};
static int       s_edit_idx = -1;
static char      s_pending_val[40];

static void update_run_btn(void);

/* ---------------- 小工具 ---------------- */

static lv_obj_t *make_label(lv_obj_t *parent, const char *txt, const lv_font_t *font,
                            lv_color_t color, int x, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t *make_button(lv_obj_t *parent, int x, int y, int w, int h,
                             const char *txt, lv_color_t bg, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

static lv_obj_t *make_modal(void)
{
    lv_obj_t *m = lv_obj_create(lv_screen_active());
    lv_obj_set_size(m, SCR_W, SCR_H);
    lv_obj_set_pos(m, 0, 0);
    lv_obj_set_style_bg_color(m, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(m, LV_OPA_70, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_radius(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);
    lv_obj_clear_flag(m, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(m, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(m, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(m, COL_TEXT, 0);
    return m;
}

/* ---------------- 保存到 SD 卡 ---------------- */

static lv_obj_t *s_toast;

static void toast_hide_cb(lv_timer_t *t)
{
    lv_timer_del(t);
    if (s_toast) { lv_obj_del(s_toast); s_toast = NULL; }
}

static void toast(const char *msg)
{
    if (s_toast) { lv_obj_del(s_toast); s_toast = NULL; }

    s_toast = lv_obj_create(lv_screen_active());
    /* 关键：不设 LV_SIZE_CONTENT 的话容器是默认固定尺寸，长文本会被裁掉只露中间 */
    lv_obj_set_size(s_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x2A3340), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_toast, 0, 0);
    lv_obj_set_style_radius(s_toast, 10, 0);
    lv_obj_set_style_pad_all(s_toast, 16, 0);
    lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = lv_label_create(s_toast);
    lv_label_set_text(l, msg);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, COL_TEXT, 0);
    lv_obj_center(l);

    lv_obj_align(s_toast, LV_ALIGN_CENTER, 0, 40);
    lv_obj_move_foreground(s_toast);

    lv_timer_create(toast_hide_cb, 2800, NULL);
}

/* SD 卡挂载 + 写文件要几十到几百毫秒，放独立任务，别卡 LVGL */
static void save_task(void *arg)
{
    (void)arg;

    char name[32] = {0};
    int n = recorder_save(name, sizeof(name));

    bsp_display_lock(0);
    if (n > 0) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%s   %d KB", name, n / 1024);
        toast(buf);
    } else if (n == -1) {
        toast("nothing recorded");
    } else if (n == -2) {
        toast("SD card not found");
    } else if (n == -4) {
        toast("PC is using the card - unplug USB");
    } else {
        toast("save failed");
    }
    bsp_display_unlock();

    vTaskDelete(NULL);
}

/* Save 按钮和自动保存共用这一条路径 */
static void save_now(bool quiet)
{
    if (recorder_active()) {
        if (!quiet) toast("still recording - press STOP first");
        return;
    }
    if (recorder_size() == 0) {
        if (!quiet) toast("nothing recorded - press START first");
        return;
    }

    toast("saving...");
    xTaskCreate(save_task, "save", 8192, NULL, 2, NULL);
}

static void save_btn_cb(lv_event_t *e)
{
    (void)e;
    save_now(false);
}

/* ---------------- 进入动画 ---------------- */

static void anim_opa_cb(void *o, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, 0);
}

static void anim_y_cb(void *o, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)o, v);
}

static void anim_run(lv_obj_t *o, lv_anim_exec_xcb_t cb, int32_t from, int32_t to,
                     uint32_t dur, uint32_t delay, lv_anim_path_cb_t path)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, dur);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_path_cb(&a, path);
    lv_anim_start(&a);
}

/* ---------------- 状态刷新 ---------------- */

static void set_tag(const char *txt, lv_color_t color)
{
    if (!s_tag) return;
    if (strcmp(lv_label_get_text(s_tag), txt) == 0) return;
    lv_label_set_text(s_tag, txt);
    lv_obj_set_style_text_color(s_tag, color, 0);
}

/* 自动缩放：超过当前上限 95% 就抬高 */
static bool ch_track(int i)
{
    if (s_ch[i].fixed) return false;

    float v = s_ch[i].val;
    if (v <= s_ch[i].max * 0.95f) return false;

    s_ch[i].max = v * 1.2f;
    return true;
}

static void refresh_axis_labels(void)
{
    char buf[24];

    if (s_axis_max) {
        if (s_sel_n >= 1) {
            int c = s_sel[0];
            snprintf(buf, sizeof(buf), "%.1f %s", s_ch[c].max, s_ch[c].unit);
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        lv_label_set_text(s_axis_max, buf);
    }

    if (s_axis_max_b) {
        if (s_sel_n >= 2) {
            int c = s_sel[1];
            snprintf(buf, sizeof(buf), "%.1f %s", s_ch[c].max, s_ch[c].unit);
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        lv_label_set_text(s_axis_max_b, buf);
    }
}

static void style_chips(void)
{
    for (int i = 0; i < CH_NUM; i++) {
        if (!s_chip[i]) continue;

        bool on = (s_sel_n >= 1 && s_sel[0] == i) || (s_sel_n >= 2 && s_sel[1] == i);
        lv_obj_set_style_bg_color(s_chip[i],
                                  on ? lv_color_hex(s_ch[i].color) : COL_PANEL, 0);

        lv_obj_t *l = lv_obj_get_child(s_chip[i], 0);
        if (l) {
            lv_obj_set_style_text_color(l, on ? lv_color_hex(0x0E1216) : COL_DIM, 0);
        }
    }
}

/* 按当前选择把两条曲线绑到左右两个轴上 */
static void apply_selection(void)
{
    if (!s_chart) return;

    if (s_sel_n >= 1) {
        int c = s_sel[0];
        lv_chart_hide_series(s_chart, s_ser_a, false);
        lv_chart_set_series_color(s_chart, s_ser_a, lv_color_hex(s_ch[c].color));
        lv_chart_set_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, 0,
                           (lv_coord_t)(s_ch[c].max * s_ch[c].scale));
    } else {
        lv_chart_hide_series(s_chart, s_ser_a, true);
    }

    if (s_sel_n >= 2) {
        int c = s_sel[1];
        lv_chart_hide_series(s_chart, s_ser_b, false);
        lv_chart_set_series_color(s_chart, s_ser_b, lv_color_hex(s_ch[c].color));
        lv_chart_set_range(s_chart, LV_CHART_AXIS_SECONDARY_Y, 0,
                           (lv_coord_t)(s_ch[c].max * s_ch[c].scale));
    } else {
        lv_chart_hide_series(s_chart, s_ser_b, true);
    }

    refresh_axis_labels();
    style_chips();
}

/* 勾选 / 取消一条曲线；选满两条后再选新的，最早那条自动取消 */
static void ch_toggle(int idx)
{
    int old0 = (s_sel_n >= 1) ? s_sel[0] : -1;
    int old1 = (s_sel_n >= 2) ? s_sel[1] : -1;

    int pos = -1;
    for (int i = 0; i < s_sel_n; i++) {
        if (s_sel[i] == idx) { pos = i; break; }
    }

    if (pos >= 0) {
        for (int i = pos; i < s_sel_n - 1; i++) s_sel[i] = s_sel[i + 1];
        s_sel_n--;
        ESP_LOGI(TAG, "curve off: %s", s_ch[idx].name);
    } else if (s_sel_n < 2) {
        s_sel[s_sel_n++] = idx;
        ESP_LOGI(TAG, "curve on: %s (slot %d)", s_ch[idx].name, s_sel_n - 1);
    } else {
        ESP_LOGI(TAG, "curve on: %s -> drop oldest '%s'",
                 s_ch[idx].name, s_ch[s_sel[0]].name);
        s_sel[0] = s_sel[1];
        s_sel[1] = idx;
    }

    /* 槽位换人了就清掉旧曲线的历史，免得画出一条不相干的线 */
    if (s_ser_a && (s_sel_n < 1 ? old0 >= 0 : old0 != s_sel[0])) {
        lv_chart_set_all_values(s_chart, s_ser_a, 0);
    }
    if (s_ser_b && (s_sel_n < 2 ? old1 >= 0 : old1 != s_sel[1])) {
        lv_chart_set_all_values(s_chart, s_ser_b, 0);
    }

    apply_selection();
}

static void chip_cb(lv_event_t *e)
{
    ch_toggle((int)(intptr_t)lv_event_get_user_data(e));
}

static void update_run_btn(void)
{
    if (!s_run_btn) return;

    int st = s_running ? 1 : 0;
    if (st == s_top_state) return;
    s_top_state = st;

    lv_obj_t *l = lv_obj_get_child(s_run_btn, 0);
    if (l) lv_label_set_text(l, s_running ? "STOP" : "START");
    lv_obj_set_style_bg_color(s_run_btn, s_running ? COL_WARN : COL_OK, 0);
}

static void ui_tick_cb(lv_timer_t *t)
{
    (void)t;

    /*
     * 一次取一批：20ms 一次，50Hz 的数据每批约 1 个点；
     * 偶发卡顿后会攒 2~3 个，一次补齐，不会把曲线抽稀。
     */
    thrust_sample_t batch[8];
    int n = thrust_data_drain(batch, 8);

    if (n > 0) {
        bool scaled = false;
        int ca = (s_sel_n >= 1) ? s_sel[0] : -1;
        int cb = (s_sel_n >= 2) ? s_sel[1] : -1;

        for (int k = 0; k < n; k++) {
            const thrust_sample_t *s = &batch[k];

            s_ch[CH_THRUST].val   = s->thrust;
            s_ch[CH_THROTTLE].val = s->throttle > 100 ? 100 : s->throttle;
            s_ch[CH_POWER].val    = s->power;
            s_ch[CH_VOLTAGE].val  = s->voltage;
            s_ch[CH_CURRENT].val  = s->current;

            for (int i = 0; i < CH_NUM; i++) scaled |= ch_track(i);

            /* 两条系列都要推进，否则历史长度会错位 */
            lv_chart_set_next_value(s_chart, s_ser_a,
                                    ca < 0 ? 0 : (lv_coord_t)(s_ch[ca].val * s_ch[ca].scale));
            lv_chart_set_next_value(s_chart, s_ser_b,
                                    cb < 0 ? 0 : (lv_coord_t)(s_ch[cb].val * s_ch[cb].scale));
        }

        if (scaled) apply_selection();

        /* 数字只反映最后一个样本，没必要每个点都刷一遍标签 */
        const thrust_sample_t *s = &batch[n - 1];
        char buf[24];
        snprintf(buf, sizeof(buf), "%.2f", s->thrust);
        lv_label_set_text(s_val_thrust, buf);
        snprintf(buf, sizeof(buf), "%.1f", s->power);
        lv_label_set_text(s_val_power, buf);
        snprintf(buf, sizeof(buf), "%.0f %%", s->throttle);
        lv_label_set_text(s_val_throttle, buf);
        snprintf(buf, sizeof(buf), "%.2f V", s->voltage);
        lv_label_set_text(s_val_voltage, buf);
        snprintf(buf, sizeof(buf), "%.2f A", s->current);
        lv_label_set_text(s_val_current, buf);
    }

    if (thrust_data_is_live()) set_tag("LIVE", COL_OK);
    else                       set_tag("NO DATA", COL_DIM);

    update_run_btn();
}

/* ---------------- 油门（上位机 HTML 的 T= 协议） ---------------- */

/*
 * HTML 油门模块的做法（index.html / CTRL_HZ）：
 *   - 指令格式 `T=<值一位小数>\n`
 *   - 20 Hz 连续发（不是只在变化时发）
 *   - 停止时发 T=0，再隔 60 ms 补一发
 *
 * 这里照抄同一套，好让 P4 能替代 PC 做油门控制。
 * 注意：**发之前要确认对端固件认识 T=**，否则单字符解析器会把
 * "T=45.0" 里的 '4' 当成"进设置菜单"、'5' 当成"选第 5 项"，
 * '0'+回车就成了"把标定值改成 0"。
 */
#define THR_HZ          20
#define THR_PERIOD_MS   (1000 / THR_HZ)

/*
 * 软限速（很重要）。
 *
 * 滑杆是"目标值"，真正发出去的是 s_thr_out —— 它以有限斜率追目标：
 *   - 上升 100 %/s：0 到 100 要 1 秒，防误触一下拉满
 *   - 下降  35 %/s：100 到 0 要 2.9 秒，**故意比上升慢**
 *
 * 为什么下降要慢：电机急减速会变成发电机，动能灌回母线。
 * 母线电容吃不下就是电压尖峰，轻则过压保护，重则炸电容。
 * 所以"松手即归零"这个直觉在这类台子上是错的。
 */
#define THR_SLEW_UP     100.0f   /* %/s */
#define THR_SLEW_DOWN    35.0f   /* %/s */

static lv_obj_t   *s_thr_slider;
static lv_obj_t   *s_thr_val;
static lv_obj_t   *s_thr_btn;
static lv_timer_t *s_thr_timer;
static bool        s_thr_on;      /* 目标：是否允许输出 */
static float       s_thr_target;  /* 滑杆设的目标值 */
static float       s_thr_out;     /* 实际发出去的值（斜坡） */

static void thr_send(float v)
{
    char buf[20];
    snprintf(buf, sizeof(buf), "T=%.1f\n", (double)v);
    thrust_meter_send_raw(buf);
}

/* 关机时显示目标值，开机时显示实际输出（能看见它爬坡） */
static void thr_show_value(void)
{
    if (!s_thr_val) return;

    float v = s_thr_on ? s_thr_out : s_thr_target;
    char buf[16];
    snprintf(buf, sizeof(buf), "%.0f%%", (double)v);
    lv_label_set_text(s_thr_val, buf);
}

/* 和 HTML 的 finishStop 一致：归零后 60 ms 再补一发 */
static void thr_zero_retry_cb(lv_timer_t *t)
{
    lv_timer_del(t);
    thr_send(0.0f);
}

static void thr_update_btn(void)
{
    if (!s_thr_btn) return;

    /* 竖条只有 56px 宽，标签用短词 */
    lv_obj_t *l = lv_obj_get_child(s_thr_btn, 0);
    if (l) lv_label_set_text(l, s_thr_on ? "ON" : "OFF");

    lv_obj_set_style_bg_color(s_thr_btn, s_thr_on ? COL_WARN : COL_PANEL, 0);
}

static void thr_timer_cb(lv_timer_t *t)
{
    float target = s_thr_on ? s_thr_target : 0.0f;

    float up   = THR_SLEW_UP   / (float)THR_HZ;
    float down = THR_SLEW_DOWN / (float)THR_HZ;

    float d = target - s_thr_out;
    if (d >  up)   d =  up;
    if (d < -down) d = -down;

    s_thr_out += d;
    if (s_thr_out < 0.0f)   s_thr_out = 0.0f;
    if (s_thr_out > 100.0f) s_thr_out = 100.0f;

    thr_send(s_thr_out);
    thr_show_value();

    /* 关闭状态下已经斜坡降到 0：收尾，停发并补一发 0 */
    if (!s_thr_on && s_thr_out <= 0.05f) {
        s_thr_out = 0.0f;
        thr_send(0.0f);

        lv_timer_del(t);
        s_thr_timer = NULL;
        lv_timer_create(thr_zero_retry_cb, 60, NULL);

        ESP_LOGI(TAG, "throttle ramp-down complete");
    }
}

static void thr_engage(bool on)
{
    if (on) {
        if (s_thr_on) return;
        s_thr_on = true;

        if (!s_thr_timer) s_thr_timer = lv_timer_create(thr_timer_cb, THR_PERIOD_MS, NULL);
        ESP_LOGI(TAG, "throttle ON  target=%.1f%% (ramp up %.0f%%/s)",
                 (double)s_thr_target, (double)THR_SLEW_UP);
    } else {
        if (!s_thr_on) return;
        s_thr_on = false;

        /*
         * 注意：这里**不发 0**。定时器会按 THR_SLEW_DOWN 斜坡降下来，
         * 降到 0 才真正停发——直接切 0 就是前面说的反电动势隐患。
         */
        if (!s_thr_timer) {
            thr_send(0.0f);
            lv_timer_create(thr_zero_retry_cb, 60, NULL);
        }
        ESP_LOGI(TAG, "throttle OFF -> ramping down at %.0f%%/s", (double)THR_SLEW_DOWN);
    }

    thr_update_btn();
    thr_show_value();
}

static void thr_slider_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    s_thr_target = (float)(int)lv_slider_get_value(sl);

    /* 只改目标值：真正发出去的值由定时器按斜率追上来 */
    thr_show_value();
}

static void thr_btn_cb(lv_event_t *e)
{
    (void)e;
    thr_engage(!s_thr_on);
}

/* ---------------- START / STOP ---------------- */

static void run_btn_cb(lv_event_t *e)
{
    (void)e;
    s_running = !s_running;

    /* 录制跟着 START/STOP 走：START 清空并开始录，STOP 收尾 */
    if (s_running) {
        recorder_start();
    } else {
        recorder_stop();
        /* STOP 时把油门也收掉：停止测试就别再持续发 T= 了 */
        thr_engage(false);
        /*
         * 开了自动保存就在 STOP 时直接落盘（设置页里的开关）。
         * 注意不要静默：录到 0 字节时必须说出来，否则用户会以为存了。
         */
        if (recorder_autosave()) {
            if (recorder_size() == 0) toast("auto-save: no data captured");
            else                       save_now(true);
        }
    }

    esp_err_t err = thrust_meter_cmd(s_running ? '1' : '0');
    ESP_LOGI(TAG, "%s -> %s", s_running ? "START" : "STOP", esp_err_to_name(err));
    update_run_btn();
}

/* ---------------- Reset ---------------- */

static void reset_btn_cb(lv_event_t *e)
{
    (void)e;
    thrust_meter_cmd('2');
}

/* ---------------- Clear ---------------- */

static void clear_btn_cb(lv_event_t *e)
{
    (void)e;
    thrust_data_clear();
    lv_chart_set_all_values(s_chart, s_ser_a, 0);
    lv_chart_set_all_values(s_chart, s_ser_b, 0);
    lv_chart_refresh(s_chart);
    lv_label_set_text(s_val_thrust, "0.00");
    lv_label_set_text(s_val_power, "0.0");
    lv_label_set_text(s_val_throttle, "0 %");
    lv_label_set_text(s_val_voltage, "0.00 V");
    lv_label_set_text(s_val_current, "0.00 A");
    set_tag("NO DATA", COL_DIM);
    ESP_LOGI(TAG, "cleared");
}

/* ---------------- Tare 确认框 ---------------- */

static void close_tare(void)
{
    if (s_tare_modal) { lv_obj_del_async(s_tare_modal); s_tare_modal = NULL; }
}

static void tare_yes_cb(lv_event_t *e)
{
    (void)e;
    esp_err_t err = thrust_meter_cmd('3');
    ESP_LOGI(TAG, "tare -> %s", esp_err_to_name(err));
    close_tare();
}

static void tare_no_cb(lv_event_t *e) { (void)e; close_tare(); }

static void tare_btn_cb(lv_event_t *e)
{
    (void)e;
    if (s_tare_modal) return;

    s_tare_modal = make_modal();

    lv_obj_t *panel = lv_obj_create(s_tare_modal);
    lv_obj_set_size(panel, 460, 240);
    lv_obj_center(panel);
    lv_obj_set_style_bg_color(panel, COL_PANEL, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 12, 0);
    lv_obj_set_style_pad_all(panel, 16, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    make_label(panel, "Tare = zero current thrust?", &lv_font_montserrat_20, COL_TEXT, 0, 0);

    const thrust_sample_t *s = thrust_data_latest();
    char buf[40];
    if (s) snprintf(buf, sizeof(buf), "now %.2f N", s->thrust);
    else   snprintf(buf, sizeof(buf), "-- N");
    make_label(panel, buf, &lv_font_montserrat_24, COL_THRUST, 0, 50);

    make_button(panel, 10,  150, 200, 56, "Cancel", COL_PANEL, tare_no_cb, NULL);
    make_button(panel, 230, 150, 200, 56, "Tare",   lv_color_hex(0xB3261E), tare_yes_cb, NULL);
}

/* ---------------- Set 变量页 ---------------- */

static const char *k_var_name[5] = {
    "AD7190 Sensitivity",
    "PWM Min (us)",
    "PWM Max (us)",
    "INA228 Max Current",
    "INA228 R_Shunt (Ohm)",
};

static void close_edit(void)
{
    if (s_edit_modal) { lv_obj_del_async(s_edit_modal); s_edit_modal = NULL; }
    s_edit_ta = NULL;
    s_edit_idx = -1;
}

static void send_value_timer_cb(lv_timer_t *t)
{
    lv_timer_del(t);
    if (s_pending_val[0]) {
        thrust_meter_send(s_pending_val);
        s_pending_val[0] = '\0';
    }
}

static void edit_cancel_cb(lv_event_t *e) { (void)e; close_edit(); }

static void edit_write_cb(lv_event_t *e)
{
    (void)e;
    if (s_edit_idx < 0 || s_edit_idx >= 5 || !s_edit_ta) { close_edit(); return; }

    strncpy(s_pending_val, lv_textarea_get_text(s_edit_ta), sizeof(s_pending_val) - 1);
    s_pending_val[sizeof(s_pending_val) - 1] = '\0';

    char idxbuf[2] = { (char)('1' + s_edit_idx), '\0' };
    thrust_meter_send(idxbuf);
    ESP_LOGI(TAG, "set var %d = \"%s\" (value delayed 400ms)", s_edit_idx + 1, s_pending_val);
    lv_timer_create(send_value_timer_cb, 400, NULL);

    close_edit();
}

static void open_edit(int idx)
{
    if (s_edit_modal) { lv_obj_del_async(s_edit_modal); s_edit_modal = NULL; }
    s_edit_idx = idx;

    s_edit_modal = make_modal();

    lv_obj_t *panel = lv_obj_create(s_edit_modal);
    lv_obj_set_size(panel, 520, 190);
    lv_obj_align(panel, LV_ALIGN_TOP_MID, 0, 24);
    lv_obj_set_style_bg_color(panel, COL_PANEL, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 12, 0);
    lv_obj_set_style_pad_all(panel, 14, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    make_label(panel, k_var_name[idx], &lv_font_montserrat_20, COL_TEXT, 0, 0);

    s_edit_ta = lv_textarea_create(panel);
    lv_obj_set_size(s_edit_ta, 480, 52);
    lv_obj_set_pos(s_edit_ta, 0, 34);
    lv_textarea_set_one_line(s_edit_ta, true);

    float cur;
    if (thrust_meter_var(idx, &cur)) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%.6g", cur);
        lv_textarea_set_text(s_edit_ta, buf);
    }

    make_button(panel, 10,  108, 220, 56, "Cancel", COL_PANEL, edit_cancel_cb, NULL);
    make_button(panel, 250, 108, 220, 56, "Write",  COL_ACCENT, edit_write_cb, NULL);

    lv_obj_t *kb = lv_keyboard_create(s_edit_modal);
    lv_obj_set_size(kb, SCR_W, SCR_H - 250);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_NUMBER);
    lv_keyboard_set_textarea(kb, s_edit_ta);
}

static void var_row_cb(lv_event_t *e)
{
    open_edit((int)(intptr_t)lv_event_get_user_data(e));
}

static void set_overlay_timer_cb(lv_timer_t *t)
{
    if (!s_set_overlay) { lv_timer_del(t); return; }
    for (int i = 0; i < 5; i++) {
        if (!s_var_label[i]) continue;
        float v;
        char buf[24];
        if (thrust_meter_var(i, &v)) snprintf(buf, sizeof(buf), "%.6g", v);
        else                         snprintf(buf, sizeof(buf), "--");
        lv_label_set_text(s_var_label[i], buf);
    }
}

static void close_set_overlay(void)
{
    thrust_meter_cmd('s');
    if (s_set_overlay) { lv_obj_del_async(s_set_overlay); s_set_overlay = NULL; }
    for (int i = 0; i < 5; i++) s_var_label[i] = NULL;
}

static void set_back_cb(lv_event_t *e) { (void)e; close_set_overlay(); }

static void set_btn_cb(lv_event_t *e)
{
    (void)e;
    if (s_set_overlay) return;

    thrust_meter_cmd('4');

    s_set_overlay = make_modal();

    make_label(s_set_overlay, "Meter Settings", &lv_font_montserrat_24, COL_TEXT, 24, 16);
    make_button(s_set_overlay, 660, 14, 116, 48, "Back", COL_PANEL, set_back_cb, NULL);

    for (int i = 0; i < 5; i++) {
        lv_obj_t *row = lv_button_create(s_set_overlay);
        lv_obj_set_pos(row, 24, 80 + i * 62);
        lv_obj_set_size(row, 740, 54);
        lv_obj_set_style_bg_color(row, COL_PANEL, 0);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_add_event_cb(row, var_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        make_label(row, k_var_name[i], &lv_font_montserrat_16, COL_TEXT, 12, 6);

        s_var_label[i] = lv_label_create(row);
        lv_label_set_text(s_var_label[i], "--");
        lv_obj_set_style_text_color(s_var_label[i], COL_THROT, 0);
        lv_obj_set_style_text_font(s_var_label[i], &lv_font_montserrat_20, 0);
        lv_obj_align(s_var_label[i], LV_ALIGN_RIGHT_MID, -12, 0);
    }

    make_label(s_set_overlay, "tap a row to edit - Back sends 's'",
               &lv_font_montserrat_16, COL_DIM, 24, 400);

    lv_timer_create(set_overlay_timer_cb, 500, NULL);
}

static void settings_btn_cb(lv_event_t *e)
{
    (void)e;
    /* 离开主界面前把油门收掉，免得在设置页里还持续发 T= */
    thr_engage(false);
    ui_settings_open(lv_screen_active());
}

/* ---------------- 构建界面 ---------------- */

static void anim_x_cb(void *o, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)o, v);
}

/* 透明分组容器：整组一起做入场动画 */
static lv_obj_t *mk_group(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *g = lv_obj_create(parent);
    lv_obj_set_pos(g, x, y);
    lv_obj_set_size(g, w, h);
    lv_obj_set_style_bg_opa(g, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g, 0, 0);
    lv_obj_set_style_radius(g, 0, 0);
    lv_obj_set_style_pad_all(g, 0, 0);
    lv_obj_clear_flag(g, LV_OBJ_FLAG_SCROLLABLE);
    return g;
}

void ui_thrust_create(lv_obj_t *parent)
{
    lv_obj_set_style_bg_color(parent, COL_BG, 0);
    lv_obj_set_style_border_width(parent, 0, 0);
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_clear_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_text_color(parent, COL_TEXT, 0);

    /* 三块容器：曲线（左）、数字（右）、控件（下），入场时各从不同方向滑进来 */
    lv_obj_t *left   = mk_group(parent, 0,   0,   SCR_W, 370);
    lv_obj_t *right  = mk_group(parent, 600, 0,   112,   370);
    lv_obj_t *thr    = mk_group(parent, 712, 0,    72,   370);
    lv_obj_t *bottom = mk_group(parent, 0,   370, SCR_W, 110);

    /* 标题 + 数据状态 */
    make_label(left, "THRUST CURVE", &lv_font_montserrat_24, COL_TEXT, 16, 12);

    s_tag = lv_label_create(left);
    lv_label_set_text(s_tag, "NO DATA");
    lv_obj_set_style_text_color(s_tag, COL_DIM, 0);
    lv_obj_set_style_text_font(s_tag, &lv_font_montserrat_20, 0);
    lv_obj_align(s_tag, LV_ALIGN_TOP_RIGHT, -96, 14);   /* 让开右侧油门竖条 */

    /* 坐标尺（上沿）：左边跟槽位0，右边跟槽位1 */
    s_axis_max = make_label(left, "20.0 N", &lv_font_montserrat_16, COL_DIM, CH_X, CH_Y - 22);

    s_axis_max_b = lv_label_create(left);
    lv_label_set_text(s_axis_max_b, "100.0 %");
    lv_obj_set_style_text_font(s_axis_max_b, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_axis_max_b, COL_DIM, 0);
    lv_obj_align(s_axis_max_b, LV_ALIGN_TOP_RIGHT, -(SCR_W - (CH_X + CH_W)), CH_Y - 22);

    /* 曲线 */
    s_chart = lv_chart_create(left);
    lv_obj_set_size(s_chart, CH_W, CH_H);
    lv_obj_set_pos(s_chart, CH_X, CH_Y);
    lv_chart_set_type(s_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_chart, 300);
    lv_chart_set_update_mode(s_chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(s_chart, 4, 6);
    lv_obj_set_style_bg_color(s_chart, COL_PANEL, 0);
    lv_obj_set_style_border_width(s_chart, 0, 0);
    lv_obj_set_style_radius(s_chart, 10, 0);
    lv_obj_set_style_pad_all(s_chart, 8, 0);
    /* 细线、不画点 */
    lv_obj_set_style_line_width(s_chart, 1, LV_PART_ITEMS);
    lv_obj_set_style_width(s_chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(s_chart, 0, LV_PART_INDICATOR);

    s_ser_a = lv_chart_add_series(s_chart, lv_color_hex(0x4C9AFF), LV_CHART_AXIS_PRIMARY_Y);
    s_ser_b = lv_chart_add_series(s_chart, lv_color_hex(0xFFB84C), LV_CHART_AXIS_SECONDARY_Y);
    lv_chart_set_all_values(s_chart, s_ser_a, 0);
    lv_chart_set_all_values(s_chart, s_ser_b, 0);

    /* 坐标尺（下沿） */
    make_label(left, "0", &lv_font_montserrat_16, COL_DIM, CH_X, CH_Y + CH_H + 4);

    lv_obj_t *ax_br = lv_label_create(left);
    lv_label_set_text(ax_br, "0");
    lv_obj_set_style_text_font(ax_br, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(ax_br, COL_DIM, 0);
    lv_obj_align(ax_br, LV_ALIGN_TOP_RIGHT, -(SCR_W - (CH_X + CH_W)), CH_Y + CH_H + 4);

    /* 曲线选择：最多同时两条，选第三条会把最早的取消（放进 bottom 组） */
    for (int i = 0; i < CH_NUM; i++) {
        lv_obj_t *b = lv_button_create(bottom);
        lv_obj_set_pos(b, CH_X + i * 154, 6);
        lv_obj_set_size(b, 146, 34);
        lv_obj_set_style_bg_color(b, COL_PANEL, 0);
        lv_obj_set_style_radius(b, 8, 0);
        lv_obj_add_event_cb(b, chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        char buf[32];
        snprintf(buf, sizeof(buf), "%s (%s)", s_ch[i].name, s_ch[i].unit);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, buf);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, COL_DIM, 0);
        lv_obj_center(l);

        s_chip[i] = b;
    }

    apply_selection();

    /* 右侧数字列（x 相对 right 容器，620-596 = 24） */
    const int px = 16;
    int py = CH_Y - 10;

    make_label(right, "Thrust (N)", &lv_font_montserrat_16, COL_DIM, px, py);
    s_val_thrust = make_label(right, "0.00", &lv_font_montserrat_24, COL_THRUST, px, py + 20);

    py += 70;
    make_label(right, "Power (W)", &lv_font_montserrat_16, COL_DIM, px, py);
    s_val_power = make_label(right, "0.0", &lv_font_montserrat_24, COL_THROT, px, py + 20);

    py += 70;
    make_label(right, "Throttle", &lv_font_montserrat_16, COL_DIM, px, py);
    s_val_throttle = make_label(right, "0 %", &lv_font_montserrat_20, COL_TEXT, px, py + 20);

    py += 52;
    make_label(right, "Voltage", &lv_font_montserrat_16, COL_DIM, px, py);
    s_val_voltage = make_label(right, "0.00 V", &lv_font_montserrat_20, COL_TEXT, px, py + 20);

    py += 52;
    make_label(right, "Current", &lv_font_montserrat_16, COL_DIM, px, py);
    s_val_current = make_label(right, "0.00 A", &lv_font_montserrat_20, COL_TEXT, px, py + 20);

    /*
     * 油门竖滑杆：照上位机 HTML 油门模块的协议，T=xx.x\n @20Hz。
     * 放最右侧一条 56px 宽的竖条——横着放底部会挤爆（之前就溢出过）。
     */
    make_label(thr, "Thr", &lv_font_montserrat_14, COL_DIM, 8, 74);

    s_thr_slider = lv_slider_create(thr);
    /* 底端固定在 298（下方还有数值和 ON/OFF），只把上端往下收，便于触到 100% */
    lv_obj_set_pos(s_thr_slider, 14, 96);
    lv_obj_set_size(s_thr_slider, 36, 202);   /* 宽 < 高 -> LVGL 自动按竖直方向排 */
    lv_slider_set_range(s_thr_slider, 0, 100);
    lv_slider_set_value(s_thr_slider, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_thr_slider, COL_PANEL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_thr_slider, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_thr_slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_add_event_cb(s_thr_slider, thr_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    s_thr_val = make_label(thr, "0%", &lv_font_montserrat_16, COL_TEXT, 12, 304);

    s_thr_btn = make_button(thr, 4, 332, 56, 34, "OFF", COL_PANEL, thr_btn_cb, NULL);

    /* 底部按钮（y 相对 bottom 容器）：7 个，START + 6 个功能键 */
    s_run_btn = make_button(bottom, 16,  60, 150, 42, "START",   COL_OK,     run_btn_cb, NULL);
    make_button(bottom, 174, 60,  96, 42, "Save",    COL_ACCENT, save_btn_cb, NULL);
    make_button(bottom, 278, 60,  96, 42, "Reset",   COL_PANEL,  reset_btn_cb, NULL);
    make_button(bottom, 382, 60,  96, 42, "Tare",    COL_PANEL,  tare_btn_cb, NULL);
    make_button(bottom, 486, 60,  96, 42, "Set",     COL_PANEL,  set_btn_cb, NULL);
    make_button(bottom, 590, 60,  96, 42, "Clear",   COL_PANEL,  clear_btn_cb, NULL);
    make_button(bottom, 694, 60,  90, 42, "Setting", COL_PANEL,  settings_btn_cb, NULL);

    lv_timer_create(ui_tick_cb, 20, NULL);

    /*
     * 分组错时入场，全部 ease_out（先快后慢的非线性）：
     *   曲线区  ← 从左滑入（40ms 起）
     *   数字列  → 从右滑入（90ms 起）
     *   控件区  ↑ 从下升起（140ms 起）
     * 总时长 140 + 260 ≈ 0.4s。
     */
    const uint32_t DUR = 260;

    lv_obj_set_x(left, -120);
    lv_obj_set_style_opa(left, LV_OPA_TRANSP, 0);
    anim_run(left, anim_x_cb, -120, 0, DUR, 40, lv_anim_path_ease_out);
    anim_run(left, anim_opa_cb, 0, 255, 200, 40, lv_anim_path_ease_out);

    lv_obj_set_x(right, 596 + 120);
    lv_obj_set_style_opa(right, LV_OPA_TRANSP, 0);
    anim_run(right, anim_x_cb, 596 + 120, 596, DUR, 90, lv_anim_path_ease_out);
    anim_run(right, anim_opa_cb, 0, 255, 200, 90, lv_anim_path_ease_out);

    lv_obj_set_y(bottom, 370 + 120);
    lv_obj_set_style_opa(bottom, LV_OPA_TRANSP, 0);
    anim_run(bottom, anim_y_cb, 370 + 120, 370, DUR, 140, lv_anim_path_ease_out);
    anim_run(bottom, anim_opa_cb, 0, 255, 200, 140, lv_anim_path_ease_out);

    ESP_LOGI(TAG, "thrust page created (%dx%d)", SCR_W, SCR_H);
}
