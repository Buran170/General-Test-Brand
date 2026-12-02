/*
 * 数据分析页（横屏 800x480）
 *
 * 两个视图：
 *   1. 文件列表：扫 /sdcard/dyno_*.txt
 *   2. 曲线视图：全程数据可拖动/缩放，右侧统计（最大推力、最大功率、总冲量…）
 *
 * 两个关键取舍：
 *   - 采样点存 PSRAM（一条 8 分钟的记录约 24000 点 x 24 字节 = 576 KB）。
 *   - LVGL chart 画点数是硬开销，所以**窗口超过约 1000 点就按步长抽稀**，
 *     不抽稀的话 20000 点会让这一帧卡到几百毫秒。
 *
 * 曲线纵轴固定成「整份文件的最大值」，这样拖动时不跳变，好对比。
 */

#include "ui_analysis.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "sd_storage.h"

static const char *TAG = "ui_analysis";

#define SCR_W 800
#define SCR_H 480

#define COL_BG     lv_color_hex(0x0E1216)
#define COL_PANEL  lv_color_hex(0x1A2028)
#define COL_TEXT   lv_color_hex(0xE8EEF5)
#define COL_DIM    lv_color_hex(0x8FA0B5)
#define COL_ACCENT lv_color_hex(0x3D8BFD)
#define COL_THRUST lv_color_hex(0x4C9AFF)
#define COL_THROT  lv_color_hex(0xFFB84C)
#define COL_OK     lv_color_hex(0x3DD68C)
#define COL_WARN   lv_color_hex(0xFF6B6B)

/* 图上一个窗口最多画这么多点，超了就抽稀 */
#define MAX_PLOT_POINTS 1000
/* 单文件最多读这么多采样（约 24000 点 = 8 分钟 @50Hz） */
#define MAX_SAMPLES (24000 * 2)
#define MAX_FILES   64

/* ---------------- 数据 ---------------- */

typedef struct {
    float t;
    float thrust;
    float throttle;
    float power;
    float voltage;
    float current;
} ana_sample_t;

typedef struct {
    float  max_thrust, max_thrust_t;
    float  max_power,  max_power_t;
    float  max_current, max_current_t;
    float  duration;
    float  avg_thrust;
    float  impulse;          /* ∫F dt，N·s */
    size_t n;
} ana_stats_t;

static ana_sample_t *s_data;
static size_t        s_n;
static ana_stats_t   s_st;

static size_t s_cursor;          /* 窗口起点（采样序号） */
static size_t s_window = 800;    /* 窗口宽度（采样点数） */

/* ---------------- 控件 ---------------- */

static lv_obj_t *s_page;
static lv_obj_t *s_list_view;
static lv_obj_t *s_chart_view;
static lv_obj_t *s_chart;
static lv_chart_series_t *s_ser_thrust;
static lv_chart_series_t *s_ser_thr;
static lv_obj_t *s_slider;
static lv_obj_t *s_range_label;
static lv_obj_t *s_title;
static lv_obj_t *s_stat_val[6];
static lv_obj_t *s_stat_sub[6];

/* ---------------- 工具 ---------------- */

static lv_obj_t *mk_label(lv_obj_t *p, const char *txt, const lv_font_t *f,
                          lv_color_t col, int x, int y)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, col, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t *mk_button(lv_obj_t *p, int x, int y, int w, int h,
                           const char *txt, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(p);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, COL_PANEL, 0);
    lv_obj_set_style_radius(b, 8, 0);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_center(l);
    return b;
}

static void free_data(void)
{
    if (s_data) {
        heap_caps_free(s_data);
        s_data = NULL;
    }
    s_n = 0;
    s_cursor = 0;
}

/* ---------------- 解析 / 统计 ---------------- */

static bool parse_line(const char *line, ana_sample_t *s)
{
    const char *p;

    s->t = s->thrust = s->throttle = s->power = s->voltage = s->current = 0.0f;

    bool got_t = false;
    if ((p = strstr(line, "Time=")))     { s->t        = strtof(p + 5, NULL); got_t = true; }
    if ((p = strstr(line, "Thrust=")))   { s->thrust   = strtof(p + 7, NULL); }
    if ((p = strstr(line, "Throttle="))) { s->throttle = strtof(p + 9, NULL); }
    if ((p = strstr(line, "Power=")))    { s->power    = strtof(p + 6, NULL); }
    if ((p = strstr(line, "Voltage=")))  { s->voltage  = strtof(p + 8, NULL); }
    if ((p = strstr(line, "Current=")))  { s->current  = strtof(p + 8, NULL); }

    return got_t;
}

/* @return 采样数；<0 失败（-1 打不开 / -2 没有有效行 / -3 内存不够 / -4 卡被 PC 占用） */
static int load_file(const char *path)
{
    if (sd_storage_pc_owns()) return -4;

    FILE *f = fopen(path, "r");
    if (!f) {
        ESP_LOGE(TAG, "cannot open %s", path);
        return -1;
    }

    char line[256];
    size_t n = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "Time=")) n++;
    }
    if (n == 0) {
        fclose(f);
        return -2;
    }
    if (n > MAX_SAMPLES) n = MAX_SAMPLES;

    ana_sample_t *buf = heap_caps_malloc(n * sizeof(ana_sample_t), MALLOC_CAP_SPIRAM);
    if (!buf) {
        fclose(f);
        return -3;
    }

    rewind(f);
    size_t i = 0;
    while (i < n && fgets(line, sizeof(line), f)) {
        if (parse_line(line, &buf[i])) i++;
    }
    fclose(f);

    free_data();
    s_data = buf;
    s_n = i;

    ESP_LOGI(TAG, "loaded %s: %u samples", path, (unsigned)s_n);
    return (int)s_n;
}

static void compute_stats(void)
{
    memset(&s_st, 0, sizeof(s_st));
    if (!s_n) return;

    s_st.n = s_n;
    s_st.duration = s_data[s_n - 1].t - s_data[0].t;

    double thrust_sum = 0.0;
    double impulse    = 0.0;

    for (size_t i = 0; i < s_n; i++) {
        const ana_sample_t *s = &s_data[i];

        if (i == 0 || s->thrust > s_st.max_thrust) { s_st.max_thrust = s->thrust; s_st.max_thrust_t = s->t; }
        if (i == 0 || s->power  > s_st.max_power)  { s_st.max_power  = s->power;  s_st.max_power_t  = s->t; }
        if (i == 0 || s->current > s_st.max_current) { s_st.max_current = s->current; s_st.max_current_t = s->t; }

        thrust_sum += s->thrust;

        if (i > 0) {
            float dt = s->t - s_data[i - 1].t;
            if (dt > 0 && dt < 1.0f) {   /* 跳过断点造成的跳变 */
                impulse += 0.5f * (s_data[i - 1].thrust + s->thrust) * dt;
            }
        }
    }

    s_st.avg_thrust = (float)(thrust_sum / (double)s_n);
    s_st.impulse    = (float)impulse;
}

/* ---------------- 曲线 ---------------- */

static void refresh_range_label(void)
{
    if (!s_range_label || !s_n) return;

    size_t end = s_cursor + s_window;
    if (end > s_n) end = s_n;
    float t0 = s_data[s_cursor].t;
    float t1 = s_data[end - 1].t;

    lv_label_set_text_fmt(s_range_label, "%.1f - %.1f s", (double)t0, (double)t1);
}

static void refresh_chart(void)
{
    if (!s_chart || !s_n) return;

    if (s_cursor >= s_n) s_cursor = s_n > 1 ? s_n - 1 : 0;
    size_t avail = s_n - s_cursor;
    size_t cnt = s_window < avail ? s_window : avail;
    if (cnt < 2) cnt = 2;

    /* 抽稀：窗口内最多画 MAX_PLOT_POINTS 个点 */
    size_t step = (cnt + MAX_PLOT_POINTS - 1) / MAX_PLOT_POINTS;
    if (step < 1) step = 1;
    size_t plotted = (cnt + step - 1) / step;
    if (plotted < 2) plotted = 2;

    /* 纵轴按整份文件的最大值固定，拖动时不跳变。放大 10 倍用整数坐标，保住小数精度 */
    float ymax = s_st.max_thrust * 1.15f;
    if (ymax < 1.0f) ymax = 1.0f;

    lv_chart_set_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, 0, (lv_coord_t)(ymax * 10.0f));
    lv_chart_set_range(s_chart, LV_CHART_AXIS_SECONDARY_Y, 0, 1000);
    lv_chart_set_point_count(s_chart, plotted);

    for (size_t k = 0; k < plotted; k++) {
        size_t idx = s_cursor + k * step;
        if (idx >= s_n) idx = s_n - 1;

        lv_chart_set_next_value(s_chart, s_ser_thrust,
                                (lv_coord_t)(s_data[idx].thrust * 10.0f));
        lv_chart_set_next_value(s_chart, s_ser_thr,
                                (lv_coord_t)(s_data[idx].throttle * 10.0f));
    }

    refresh_range_label();

    ESP_LOGD(TAG, "window: cursor=%u window=%u cnt=%u step=%u plotted=%u",
             (unsigned)s_cursor, (unsigned)s_window, (unsigned)cnt,
             (unsigned)step, (unsigned)plotted);
}

static void update_stat_cell(int i, const char *value, const char *sub)
{
    if (i < 0 || i >= 6) return;
    if (s_stat_val[i]) lv_label_set_text(s_stat_val[i], value);
    if (s_stat_sub[i]) lv_label_set_text(s_stat_sub[i], sub);
}

static void update_stats_labels(void)
{
    char v[32], s[48];

    snprintf(v, sizeof(v), "%.3f N", (double)s_st.max_thrust);
    snprintf(s, sizeof(s), "at %.2f s", (double)s_st.max_thrust_t);
    update_stat_cell(0, v, s);

    snprintf(v, sizeof(v), "%.2f W", (double)s_st.max_power);
    snprintf(s, sizeof(s), "at %.2f s", (double)s_st.max_power_t);
    update_stat_cell(1, v, s);

    snprintf(v, sizeof(v), "%.2f A", (double)s_st.max_current);
    snprintf(s, sizeof(s), "at %.2f s", (double)s_st.max_current_t);
    update_stat_cell(2, v, s);

    if (s_st.duration < 60.0f) snprintf(v, sizeof(v), "%.1f s", (double)s_st.duration);
    else                       snprintf(v, sizeof(v), "%.1f min", (double)s_st.duration / 60.0f);
    snprintf(s, sizeof(s), "%u samples", (unsigned)s_st.n);
    update_stat_cell(3, v, s);

    snprintf(v, sizeof(v), "%.3f N", (double)s_st.avg_thrust);
    update_stat_cell(4, v, "mean over run");

    snprintf(v, sizeof(v), "%.1f N.s", (double)s_st.impulse);
    update_stat_cell(5, v, "integral of thrust");
}

/* ---------------- 缩放 / 平移 ---------------- */

static const size_t k_zoom[] = { 100, 200, 400, 800, 1600, 3200, 0 };  /* 0 = 全部 */
#define ZOOM_LEVELS (int)(sizeof(k_zoom) / sizeof(k_zoom[0]))
static int s_zoom_idx = 3;
static bool s_slider_guard;

static void apply_zoom(void)
{
    size_t w = k_zoom[s_zoom_idx];
    if (w == 0) {
        s_window = s_n > 2 ? s_n : 2;
        s_cursor = 0;
    } else {
        s_window = (w > s_n) ? (s_n > 2 ? s_n : 2) : w;
        if (s_cursor + s_window > s_n) {
            s_cursor = (s_n > s_window) ? (s_n - s_window) : 0;
        }
    }

    if (s_slider) {
        size_t max_start = (s_n > s_window) ? (s_n - s_window) : 0;
        s_slider_guard = true;
        lv_slider_set_range(s_slider, 0, (int32_t)(max_start ? max_start : 1));
        lv_slider_set_value(s_slider, (int32_t)s_cursor, LV_ANIM_OFF);
        s_slider_guard = false;
        lv_obj_set_style_opa(s_slider, max_start ? LV_OPA_COVER : LV_OPA_40, 0);
    }

    refresh_chart();
}

static void zoom_in_cb(lv_event_t *e)
{
    (void)e;
    if (s_zoom_idx > 0) {
        s_zoom_idx--;
        apply_zoom();
    }
}

static void zoom_out_cb(lv_event_t *e)
{
    (void)e;
    if (s_zoom_idx < ZOOM_LEVELS - 1) {
        s_zoom_idx++;
        apply_zoom();
    }
}

static void zoom_full_cb(lv_event_t *e)
{
    (void)e;
    s_zoom_idx = ZOOM_LEVELS - 1;   /* 0 = 全部 */
    apply_zoom();
}

static void slider_cb(lv_event_t *e)
{
    if (s_slider_guard) return;

    lv_obj_t *sl = lv_event_get_target(e);
    s_cursor = (size_t)lv_slider_get_value(sl);
    refresh_chart();
}

static void chart_gesture_cb(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());

    if (dir == LV_DIR_LEFT) {
        s_cursor += s_window / 3;
        if (s_cursor + s_window > s_n) s_cursor = s_n > s_window ? s_n - s_window : 0;
    } else if (dir == LV_DIR_RIGHT) {
        s_cursor = (s_cursor > s_window / 3) ? s_cursor - s_window / 3 : 0;
    } else {
        return;
    }

    if (s_slider) lv_slider_set_value(s_slider, (int32_t)s_cursor, LV_ANIM_OFF);
    refresh_chart();
}

/* ---------------- 视图切换 ---------------- */

static void show_list_view(void);

static void back_to_list_cb(lv_event_t *e)
{
    (void)e;
    show_list_view();
}

static void close_cb(lv_event_t *e)
{
    (void)e;
    if (!s_page) return;

    free_data();
    lv_obj_del(s_page);
    s_page = NULL;
    s_list_view = NULL;
    s_chart_view = NULL;
    s_chart = NULL;
    s_slider = NULL;
    s_range_label = NULL;
    s_title = NULL;
    for (int i = 0; i < 6; i++) { s_stat_val[i] = NULL; s_stat_sub[i] = NULL; }

    ESP_LOGI(TAG, "analysis closed");
}

typedef struct {
    char name[40];
    long size;
} file_entry_t;

static file_entry_t s_files[MAX_FILES];
static int s_file_n;

static void scan_files(void)
{
    s_file_n = 0;

    DIR *d = opendir(SD_STORAGE_MOUNT_POINT);
    if (!d) {
        ESP_LOGW(TAG, "opendir %s failed", SD_STORAGE_MOUNT_POINT);
        return;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL && s_file_n < MAX_FILES) {
        const char *nm = de->d_name;
        size_t len = strlen(nm);

        /*
         * 只按 .txt 后缀过滤，**不限 dyno_ 前缀**。
         * 早先要求 dyno_* 前缀，结果用户重命名成 test1.txt 后文件就从列表里"消失"了
         * ——文件还在卡上，只是被过滤掉了，看着像丢了。
         */
        if (len < 5) continue;
        const char *ext = nm + len - 4;
        if (strcmp(ext, ".txt") != 0 && strcmp(ext, ".TXT") != 0) continue;

        char path[96];
        snprintf(path, sizeof(path), "%s/%s", SD_STORAGE_MOUNT_POINT, nm);

        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        snprintf(s_files[s_file_n].name, sizeof(s_files[s_file_n].name), "%s", nm);
        s_files[s_file_n].size = (long)st.st_size;
        s_file_n++;
    }
    closedir(d);

    /* 名字大到小 = 新的在前（dyno_001 / dyno_002 …） */
    for (int i = 1; i < s_file_n; i++) {
        file_entry_t key = s_files[i];
        int j = i - 1;
        while (j >= 0 && strcmp(s_files[j].name, key.name) < 0) {
            s_files[j + 1] = s_files[j];
            j--;
        }
        s_files[j + 1] = key;
    }

    ESP_LOGI(TAG, "found %d file(s)", s_file_n);
}

/* ---------------- 载入任务 ---------------- */

static char s_pending_path[96];
static void show_chart_view(void);

static void load_task(void *arg)
{
    (void)arg;

    char path[96];
    strncpy(path, s_pending_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';

    int n = load_file(path);

    bsp_display_lock(0);
    if (n > 0) {
        compute_stats();
        show_chart_view();
        update_stats_labels();
        apply_zoom();
    } else if (s_title) {
        const char *msg = (n == -4) ? "PC is using the card"
                        : (n == -2) ? "no Time= lines"
                        : (n == -3) ? "out of memory"
                        :             "open failed";
        lv_label_set_text(s_title, msg);
        lv_obj_set_style_text_color(s_title, COL_WARN, 0);
    }
    bsp_display_unlock();

    vTaskDelete(NULL);
}

static void file_row_cb(lv_event_t *e)
{
    const char *name = (const char *)lv_event_get_user_data(e);

    snprintf(s_pending_path, sizeof(s_pending_path), "%s/%s", SD_STORAGE_MOUNT_POINT, name);
    if (s_title) {
        lv_label_set_text(s_title, name);
        lv_obj_set_style_text_color(s_title, COL_DIM, 0);
    }
    xTaskCreate(load_task, "ana_load", 8192, NULL, 2, NULL);
}

/* ---------------- 重命名 / 删除 ---------------- */

static lv_obj_t *s_modal;
static lv_obj_t *s_name_ta;
static char s_dlg_name[48];    /* 原文件名，含 .txt */
static char s_dlg_stem[48];    /* 去掉 .txt，预填进输入框 */

static void modal_close(void)
{
    if (s_modal) {
        lv_obj_del(s_modal);
        s_modal = NULL;
        s_name_ta = NULL;
    }
}

static lv_obj_t *modal_open(int x, int y, int w, int h)
{
    s_modal = lv_obj_create(s_page);
    lv_obj_set_size(s_modal, SCR_W, SCR_H);
    lv_obj_set_pos(s_modal, 0, 0);
    lv_obj_set_style_bg_color(s_modal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_modal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_modal, 0, 0);
    lv_obj_set_style_radius(s_modal, 0, 0);
    lv_obj_set_style_pad_all(s_modal, 0, 0);
    lv_obj_clear_flag(s_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_modal, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *panel = lv_obj_create(s_modal);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_style_bg_color(panel, COL_PANEL, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 12, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    return panel;
}

static void status_msg(const char *msg)
{
    if (s_title) {
        lv_label_set_text(s_title, msg);
        lv_obj_set_style_text_color(s_title, COL_WARN, 0);
    }
}

static void rk_char_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    lv_obj_t *l = lv_obj_get_child(btn, 0);
    if (!l || !s_name_ta) return;

    const char *txt = lv_label_get_text(l);
    if (txt && txt[0] && txt[1] == '\0') lv_textarea_add_text(s_name_ta, txt);
}

static void rk_del_cb(lv_event_t *e)
{
    (void)e;
    if (!s_name_ta) return;

    const char *t = lv_textarea_get_text(s_name_ta);
    size_t n = strlen(t);
    if (!n) return;

    char buf[40];
    strncpy(buf, t, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    buf[n - 1] = '\0';
    lv_textarea_set_text(s_name_ta, buf);
}

static void rk_cancel_cb(lv_event_t *e) { (void)e; modal_close(); }

static void rk_ok_cb(lv_event_t *e)
{
    (void)e;

    const char *stem = s_name_ta ? lv_textarea_get_text(s_name_ta) : NULL;
    if (!stem || !stem[0]) {
        status_msg("name cannot be empty");
        return;
    }

    char oldp[96], newp[96], newname[48];
    snprintf(oldp, sizeof(oldp), "%s/%s", SD_STORAGE_MOUNT_POINT, s_dlg_name);
    snprintf(newname, sizeof(newname), "%s.txt", stem);
    snprintf(newp, sizeof(newp), "%s/%s", SD_STORAGE_MOUNT_POINT, newname);

    if (strcmp(s_dlg_name, newname) == 0) {
        modal_close();
        return;
    }

    /* 目标已存在就不覆盖，免得把别的记录冲掉 */
    FILE *chk = fopen(newp, "rb");
    if (chk) {
        fclose(chk);
        status_msg("target name already exists");
        return;
    }

    if (rename(oldp, newp) != 0) {
        ESP_LOGE(TAG, "rename %s -> %s failed", s_dlg_name, newname);
        status_msg("rename failed");
        modal_close();
        return;
    }

    ESP_LOGI(TAG, "renamed %s -> %s", s_dlg_name, newname);
    modal_close();
    show_list_view();
}

static void open_rename_dialog(const char *name)
{
    if (s_modal) return;

    snprintf(s_dlg_name, sizeof(s_dlg_name), "%s", name);
    snprintf(s_dlg_stem, sizeof(s_dlg_stem), "%s", name);
    char *dot = strrchr(s_dlg_stem, '.');
    if (dot) *dot = '\0';

    lv_obj_t *panel = modal_open(50, 50, 700, 330);

    char title[72];
    snprintf(title, sizeof(title), "Rename   %s", name);
    mk_label(panel, title, &lv_font_montserrat_16, COL_TEXT, 4, 4);

    s_name_ta = lv_textarea_create(panel);
    lv_obj_set_pos(s_name_ta, 4, 30);
    lv_obj_set_size(s_name_ta, 500, 44);
    lv_textarea_set_one_line(s_name_ta, true);
    lv_textarea_set_max_length(s_name_ta, 31);
    lv_textarea_set_text(s_name_ta, s_dlg_stem);

    mk_label(panel, ".txt", &lv_font_montserrat_16, COL_DIM, 512, 42);

    /* 小键盘：4 行 x 10 键（小写字母 + 数字 + - _ .），FAT 只支持 ASCII */
    static const char *rows[4] = { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm_." };
    const int kw = 62, kh = 38, gap = 6;
    const int x0 = 3;

    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 10 && rows[r][c]; c++) {
            char s[2] = { rows[r][c], '\0' };
            lv_obj_t *k = lv_button_create(panel);
            lv_obj_set_pos(k, x0 + c * (kw + gap), 86 + r * 44);
            lv_obj_set_size(k, kw, kh);
            lv_obj_set_style_bg_color(k, lv_color_hex(0x2A3340), 0);
            lv_obj_set_style_radius(k, 6, 0);
            lv_obj_add_event_cb(k, rk_char_cb, LV_EVENT_CLICKED, NULL);

            lv_obj_t *kl = lv_label_create(k);
            lv_label_set_text(kl, s);
            lv_obj_set_style_text_font(kl, &lv_font_montserrat_16, 0);
            lv_obj_center(kl);
        }
    }

    lv_obj_t *del = mk_button(panel, 80, 266, 150, 38, "Del", rk_del_cb, NULL);
    lv_obj_set_style_bg_color(del, lv_color_hex(0x8C3A3A), 0);
    mk_button(panel, 240, 266, 150, 38, "Cancel", rk_cancel_cb, NULL);

    lv_obj_t *ok = mk_button(panel, 400, 266, 200, 38, "Rename", rk_ok_cb, NULL);
    lv_obj_set_style_bg_color(ok, COL_ACCENT, 0);
}

static void delete_do_cb(lv_event_t *e)
{
    (void)e;

    char p[96];
    snprintf(p, sizeof(p), "%s/%s", SD_STORAGE_MOUNT_POINT, s_dlg_name);

    if (remove(p) == 0) {
        ESP_LOGI(TAG, "deleted %s", s_dlg_name);
    } else {
        ESP_LOGE(TAG, "delete %s failed", s_dlg_name);
        status_msg("delete failed");
    }

    modal_close();
    show_list_view();
}

static void open_delete_dialog(const char *name)
{
    if (s_modal) return;

    snprintf(s_dlg_name, sizeof(s_dlg_name), "%s", name);

    lv_obj_t *panel = modal_open(200, 150, 400, 180);

    mk_label(panel, "Delete this file?", &lv_font_montserrat_16, COL_TEXT, 4, 6);

    char line[64];
    snprintf(line, sizeof(line), "%s", name);
    mk_label(panel, line, &lv_font_montserrat_20, COL_WARN, 4, 34);

    mk_label(panel, "cannot be undone", &lv_font_montserrat_14, COL_DIM, 4, 66);

    mk_button(panel, 4, 100, 150, 40, "Cancel", rk_cancel_cb, NULL);
    lv_obj_t *d = mk_button(panel, 180, 100, 170, 40, "Delete", delete_do_cb, NULL);
    lv_obj_set_style_bg_color(d, lv_color_hex(0x8C3A3A), 0);
}

static void row_rename_cb(lv_event_t *e)
{
    open_rename_dialog((const char *)lv_event_get_user_data(e));
}

static void row_delete_cb(lv_event_t *e)
{
    open_delete_dialog((const char *)lv_event_get_user_data(e));
}

/* ---------------- 构建：文件列表 ---------------- */

static void show_list_view(void)
{
    if (!s_chart_view || !s_list_view) return;

    lv_obj_add_flag(s_chart_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_list_view, LV_OBJ_FLAG_HIDDEN);

    if (s_title) {
        lv_label_set_text(s_title, "SELECT FILE");
        lv_obj_set_style_text_color(s_title, COL_TEXT, 0);
    }

    /* 重新扫一遍，处理刚 Save 出来的新文件 */
    lv_obj_t *list = lv_obj_get_child(s_list_view, 0);
    if (!list) return;

    lv_obj_clean(list);

    esp_err_t se = sd_storage_ensure_app();
    if (se != ESP_OK) {
        mk_label(list,
                 (se == ESP_ERR_INVALID_STATE) ? "card is in use by the PC"
                                               : "SD card not mounted",
                 &lv_font_montserrat_16, COL_WARN, 6, 6);
        return;
    }

    scan_files();

    if (s_file_n == 0) {
        mk_label(list, "no .txt files on card", &lv_font_montserrat_16, COL_DIM, 6, 6);
        return;
    }

    for (int i = 0; i < s_file_n; i++) {
        lv_obj_t *row = lv_button_create(list);
        lv_obj_set_size(row, 736, 46);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x232B36), 0);
        lv_obj_set_style_radius(row, 8, 0);
        /* 点行体 = 打开；右侧小按钮自己吃掉点击，不会误开 */
        lv_obj_add_event_cb(row, file_row_cb, LV_EVENT_CLICKED, s_files[i].name);

        lv_obj_t *l = lv_label_create(row);
        lv_label_set_text(l, s_files[i].name);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 12, 0);

        char sz[32];
        snprintf(sz, sizeof(sz), "%.1f KB", (double)s_files[i].size / 1024.0);
        lv_obj_t *r = lv_label_create(row);
        lv_label_set_text(r, sz);
        lv_obj_set_style_text_font(r, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(r, COL_DIM, 0);
        lv_obj_align(r, LV_ALIGN_RIGHT_MID, -196, 0);

        lv_obj_t *rn = lv_button_create(row);
        lv_obj_set_size(rn, 84, 34);
        lv_obj_set_style_bg_color(rn, lv_color_hex(0x2E4A6B), 0);
        lv_obj_set_style_radius(rn, 6, 0);
        lv_obj_align(rn, LV_ALIGN_RIGHT_MID, -100, 0);
        lv_obj_add_event_cb(rn, row_rename_cb, LV_EVENT_CLICKED, s_files[i].name);
        lv_obj_t *rnl = lv_label_create(rn);
        lv_label_set_text(rnl, "Rename");
        lv_obj_set_style_text_font(rnl, &lv_font_montserrat_14, 0);
        lv_obj_center(rnl);

        lv_obj_t *dl = lv_button_create(row);
        lv_obj_set_size(dl, 84, 34);
        lv_obj_set_style_bg_color(dl, lv_color_hex(0x6B2E2E), 0);
        lv_obj_set_style_radius(dl, 6, 0);
        lv_obj_align(dl, LV_ALIGN_RIGHT_MID, -8, 0);
        lv_obj_add_event_cb(dl, row_delete_cb, LV_EVENT_CLICKED, s_files[i].name);
        lv_obj_t *dll = lv_label_create(dl);
        lv_label_set_text(dll, "Delete");
        lv_obj_set_style_text_font(dll, &lv_font_montserrat_14, 0);
        lv_obj_center(dll);
    }
}

static void show_chart_view(void)
{
    if (!s_chart_view || !s_list_view) return;

    lv_obj_add_flag(s_list_view, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_chart_view, LV_OBJ_FLAG_HIDDEN);
}

/* ---------------- 构建页面 ---------------- */

static void build_list_view(lv_obj_t *parent)
{
    s_list_view = lv_obj_create(parent);
    lv_obj_set_pos(s_list_view, 0, 52);
    lv_obj_set_size(s_list_view, SCR_W, SCR_H - 52);
    lv_obj_set_style_bg_opa(s_list_view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list_view, 0, 0);
    lv_obj_set_style_pad_all(s_list_view, 0, 0);
    lv_obj_clear_flag(s_list_view, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *list = lv_obj_create(s_list_view);
    lv_obj_set_pos(list, 16, 8);
    lv_obj_set_size(list, 768, 400);
    lv_obj_set_style_bg_color(list, COL_PANEL, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 10, 0);
    lv_obj_set_style_pad_all(list, 10, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 6, 0);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
}

static void build_chart_view(lv_obj_t *parent)
{
    s_chart_view = lv_obj_create(parent);
    lv_obj_set_pos(s_chart_view, 0, 52);
    lv_obj_set_size(s_chart_view, SCR_W, SCR_H - 52);
    lv_obj_set_style_bg_opa(s_chart_view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_chart_view, 0, 0);
    lv_obj_set_style_pad_all(s_chart_view, 0, 0);
    lv_obj_clear_flag(s_chart_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_chart_view, LV_OBJ_FLAG_HIDDEN);

    /* 曲线：纵轴按文件最大值固定 */
    s_chart = lv_chart_create(s_chart_view);
    lv_obj_set_pos(s_chart, 16, 16);
    lv_obj_set_size(s_chart, 768, 170);
    lv_chart_set_type(s_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_chart, 200);
    lv_chart_set_update_mode(s_chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(s_chart, 4, 6);
    lv_obj_set_style_bg_color(s_chart, COL_PANEL, 0);
    lv_obj_set_style_border_width(s_chart, 0, 0);
    lv_obj_set_style_radius(s_chart, 10, 0);
    lv_obj_set_style_pad_all(s_chart, 8, 0);
    lv_obj_set_style_line_width(s_chart, 1, LV_PART_ITEMS);
    lv_obj_set_style_width(s_chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(s_chart, 0, LV_PART_INDICATOR);

    s_ser_thrust = lv_chart_add_series(s_chart, COL_THRUST, LV_CHART_AXIS_PRIMARY_Y);
    s_ser_thr    = lv_chart_add_series(s_chart, COL_THROT, LV_CHART_AXIS_SECONDARY_Y);

    lv_obj_add_flag(s_chart, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_chart, chart_gesture_cb, LV_EVENT_GESTURE, NULL);

    mk_label(s_chart_view, "Thrust (N)", &lv_font_montserrat_14, COL_THRUST, 20, 0);
    lv_obj_t *r = mk_label(s_chart_view, "Throttle (%)", &lv_font_montserrat_14, COL_THROT, 0, 0);
    lv_obj_align(r, LV_ALIGN_TOP_RIGHT, -20, 0);

    /* 位置滑杆 */
    s_slider = lv_slider_create(s_chart_view);
    lv_obj_set_pos(s_slider, 16, 194);
    lv_obj_set_size(s_slider, 520, 24);
    lv_slider_set_range(s_slider, 0, 100);
    lv_slider_set_value(s_slider, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_slider, COL_PANEL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider, slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* 缩放按钮 */
    mk_button(s_chart_view, 548, 190, 52, 32, "-", zoom_out_cb, NULL);
    mk_button(s_chart_view, 606, 190, 52, 32, "+", zoom_in_cb, NULL);
    mk_button(s_chart_view, 664, 190, 120, 32, "Full", zoom_full_cb, NULL);

    s_range_label = mk_label(s_chart_view, "--", &lv_font_montserrat_14, COL_DIM, 16, 222);

    /* 6 格统计：3 列 x 2 行。注意总高要留在 428 以内，否则第二行会被裁 */
    const char *names[6] = { "MAX THRUST", "MAX POWER", "MAX CURRENT",
                             "DURATION",   "AVG THRUST", "IMPULSE" };
    const lv_color_t cols[6] = { COL_THRUST, COL_THROT, COL_TEXT, COL_TEXT, COL_DIM, COL_OK };

    for (int i = 0; i < 6; i++) {
        int x = 16 + (i % 3) * 258;
        int y = 246 + (i / 3) * 86;

        lv_obj_t *cell = lv_obj_create(s_chart_view);
        lv_obj_set_pos(cell, x, y);
        lv_obj_set_size(cell, 250, 78);
        lv_obj_set_style_bg_color(cell, COL_PANEL, 0);
        lv_obj_set_style_border_width(cell, 0, 0);
        lv_obj_set_style_radius(cell, 10, 0);
        lv_obj_set_style_pad_all(cell, 10, 0);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);

        mk_label(cell, names[i], &lv_font_montserrat_14, COL_DIM, 0, 0);
        s_stat_val[i] = mk_label(cell, "--", &lv_font_montserrat_24, cols[i], 0, 18);
        s_stat_sub[i] = mk_label(cell, "", &lv_font_montserrat_14, COL_DIM, 0, 50);
    }
}

void ui_analysis_open(lv_obj_t *parent)
{
    if (s_page) return;

    s_page = lv_obj_create(parent);
    lv_obj_set_size(s_page, SCR_W, SCR_H);
    lv_obj_set_pos(s_page, 0, 0);
    lv_obj_set_style_bg_color(s_page, COL_BG, 0);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page, 0, 0);
    lv_obj_set_style_radius(s_page, 0, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);

    mk_label(s_page, "ANALYSIS", &lv_font_montserrat_24, COL_TEXT, 24, 12);
    s_title = mk_label(s_page, "SELECT FILE", &lv_font_montserrat_16, COL_DIM, 170, 18);

    mk_button(s_page, 560, 10, 100, 40, "Files", back_to_list_cb, NULL);
    mk_button(s_page, 672, 10, 108, 40, "Back", close_cb, NULL);

    build_list_view(s_page);
    build_chart_view(s_page);

    show_list_view();

    ESP_LOGI(TAG, "analysis opened");
}
