/*
 * 设置页（横屏 800x480）
 *
 * 两个标签页：
 *   Wi-Fi  —— 扫描 / 连接 / 状态
 *   System —— 屏幕亮度、音量、电池信息，另有进入 "Pins" 竖屏页的入口
 *
 * 这个页面**不旋转**，所以可以放心用 LVGL 的动画（旋转容器做动画帧率会崩，
 * 那个限制只针对 480x800 旋转容器）。
 */

#include "ui_settings.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "hw_probe.h"
#include "recorder.h"
#include "ui_analysis.h"
#include "ui_pins.h"
#include "wifi_mgr.h"

static const char *TAG = "ui_settings";

#define SCR_W 800
#define SCR_H 480

#define COL_BG     lv_color_hex(0x0E1216)
#define COL_PANEL  lv_color_hex(0x1A2028)
#define COL_TEXT   lv_color_hex(0xE8EEF5)
#define COL_DIM    lv_color_hex(0x8FA0B5)
#define COL_ACCENT lv_color_hex(0x3D8BFD)

/* ---------------- 状态 ---------------- */

static lv_obj_t *s_page;
static lv_obj_t *s_tab_page[2];
static lv_obj_t *s_tab_btn[2];
static int       s_tab_cur = -1;
static bool      s_opening;
static bool      s_closing;

/* Wi-Fi */
static lv_obj_t *s_wifi_status;
static lv_obj_t *s_wifi_list;
static lv_timer_t *s_wifi_timer;
static wifi_ap_t s_aps[WIFI_MGR_MAX_APS];
static int       s_ap_n;

/* 密码弹框 */
static lv_obj_t *s_pw_modal;
static lv_obj_t *s_pw_ta;
static char      s_pw_ssid[33];

/* 自绘键盘（lv_keyboard 的 buttonmatrix 在旋转容器里会错位，
   虽然这里不旋转了，但已经写好且稳定，继续用） */
#define KEY_W   68
#define KEY_H   46
#define KEY_GAP 5
#define ROW_H   56
#define KBD_Y0  140

static bool      s_shift;
static lv_obj_t *s_shift_btn;
static lv_obj_t *s_letter_btn[26];
static char      s_letter_ch[26];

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

/* ---------------- 动画 ---------------- */

static void anim_opa_cb(void *o, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, 0);
}

static void anim_x_cb(void *o, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)o, v);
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

/* ---------------- 标签页 ---------------- */

static void style_tabs(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_tab_btn[i]) {
            bool on = (i == s_tab_cur);
            lv_obj_set_style_bg_color(s_tab_btn[i], on ? COL_ACCENT : COL_PANEL, 0);
            lv_obj_t *l = lv_obj_get_child(s_tab_btn[i], 0);
            if (l) lv_obj_set_style_text_color(l, on ? lv_color_hex(0x0E1216) : COL_DIM, 0);
        }
        if (s_tab_page[i]) {
            if (i == s_tab_cur) lv_obj_clear_flag(s_tab_page[i], LV_OBJ_FLAG_HIDDEN);
            else                lv_obj_add_flag(s_tab_page[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* codec 首次打开要 200ms，别卡在 LVGL 任务里 */
static void prime_audio_task(void *arg)
{
    (void)arg;
    hw_audio_set_volume(hw_audio_volume());
    vTaskDelete(NULL);
}

static void tab_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx == s_tab_cur) return;

    s_tab_cur = idx;
    style_tabs();

    if (idx == 1) {
        /* 进 System 页时预热 codec，免得第一次拖音量卡一下 */
        xTaskCreate(prime_audio_task, "audio_prime", 4096, NULL, 1, NULL);
    }
    ESP_LOGI(TAG, "tab -> %d", idx);
}

/* ---------------- System 页 ---------------- */

static lv_obj_t *s_bright_val;
static lv_obj_t *s_vol_val;
static lv_obj_t *s_bat_label;

static void bright_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    int v = (int)lv_slider_get_value(sl);
    bsp_display_brightness_set(v);

    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", v);
    if (s_bright_val) lv_label_set_text(s_bright_val, buf);
}

static void vol_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    int v = (int)lv_slider_get_value(sl);
    hw_audio_set_volume(v);

    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", v);
    if (s_vol_val) lv_label_set_text(s_vol_val, buf);
}

static lv_obj_t *mk_slider(lv_obj_t *parent, int y, int val, lv_event_cb_t cb)
{
    lv_obj_t *sl = lv_slider_create(parent);
    lv_obj_set_pos(sl, 180, y);
    lv_obj_set_size(sl, 420, 30);
    lv_slider_set_range(sl, 0, 100);
    lv_slider_set_value(sl, val, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(sl, COL_PANEL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, COL_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, lv_color_white(), LV_PART_KNOB);
    lv_obj_add_event_cb(sl, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return sl;
}

static void autosave_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    recorder_set_autosave(on);
    ESP_LOGI(TAG, "autosave -> %d", (int)on);
}

static void build_system_tab(lv_obj_t *parent)
{
    int bright = bsp_display_brightness_get();
    if (bright < 0) bright = 100;

    mk_label(parent, "Brightness", &lv_font_montserrat_16, COL_TEXT, 24, 20);
    mk_slider(parent, 16, bright, bright_cb);
    s_bright_val = mk_label(parent, "--", &lv_font_montserrat_16, COL_DIM, 620, 20);
    {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", bright);
        lv_label_set_text(s_bright_val, buf);
    }

    mk_label(parent, "Volume", &lv_font_montserrat_16, COL_TEXT, 24, 84);
    mk_slider(parent, 80, hw_audio_volume(), vol_cb);
    s_vol_val = mk_label(parent, "--", &lv_font_montserrat_16, COL_DIM, 620, 84);
    {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", hw_audio_volume());
        lv_label_set_text(s_vol_val, buf);
    }

    /* 自动保存：STOP 时直接把这次录到的数据写进 SD 卡 */
    mk_label(parent, "Auto-save on STOP", &lv_font_montserrat_16, COL_TEXT, 24, 146);

    lv_obj_t *sw = lv_switch_create(parent);
    lv_obj_set_pos(sw, 180, 138);
    lv_obj_set_size(sw, 80, 36);
    lv_obj_set_style_bg_color(sw, COL_PANEL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, COL_ACCENT, LV_PART_INDICATOR);
    if (recorder_autosave()) lv_obj_add_state(sw, LV_STATE_CHECKED);
    lv_obj_add_event_cb(sw, autosave_cb, LV_EVENT_VALUE_CHANGED, NULL);

    mk_label(parent, recorder_autosave() ? "on: writes dyno_NNN.txt" : "off: press Save manually",
             &lv_font_montserrat_14, COL_DIM, 280, 146);

    float v = hw_bat_voltage();
    s_bat_label = lv_label_create(parent);
    if (v > 0) {
        int pct = (int)((v - 3.0f) / (4.2f - 3.0f) * 100.0f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        lv_label_set_text_fmt(s_bat_label, "Battery   %.2f V   (%d%%)", (double)v, pct);
    } else {
        lv_label_set_text(s_bat_label, "Battery   --");
    }
    lv_obj_set_style_text_font(s_bat_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_bat_label, COL_DIM, 0);
    lv_obj_set_pos(s_bat_label, 24, 200);

    mk_label(parent, "Brightness / volume reset on reboot; auto-save is saved",
             &lv_font_montserrat_14, COL_DIM, 24, 246);
}

/* ---------------- Wi-Fi 页 ---------------- */

static void wifi_status_refresh(void)
{
    if (!s_wifi_status) return;

    char buf[64];
    switch (wifi_mgr_get_state()) {
    case WIFI_MGR_SCANNING:   snprintf(buf, sizeof(buf), "Scanning..."); break;
    case WIFI_MGR_CONNECTING: snprintf(buf, sizeof(buf), "Connecting..."); break;
    case WIFI_MGR_CONNECTED:
        snprintf(buf, sizeof(buf), "Connected  %.15s  %.15s",
                 wifi_mgr_get_ssid(), wifi_mgr_get_ip());
        break;
    case WIFI_MGR_FAILED:     snprintf(buf, sizeof(buf), "Connect failed"); break;
    default:                  snprintf(buf, sizeof(buf), "Wi-Fi idle"); break;
    }
    if (strcmp(lv_label_get_text(s_wifi_status), buf) != 0) {
        lv_label_set_text(s_wifi_status, buf);
    }
}

static void wifi_timer_cb(lv_timer_t *t)
{
    (void)t;
    wifi_status_refresh();
}

static void open_pw_dialog(const char *ssid);
static void pw_close(void);

static void ap_row_cb(lv_event_t *e)
{
    open_pw_dialog((const char *)lv_event_get_user_data(e));
}

static void build_ap_list(void)
{
    if (!s_wifi_list) return;
    lv_obj_clean(s_wifi_list);

    if (s_ap_n <= 0) {
        mk_label(s_wifi_list, "No networks found", &lv_font_montserrat_16, COL_DIM, 6, 6);
        return;
    }

    for (int i = 0; i < s_ap_n; i++) {
        lv_obj_t *row = lv_button_create(s_wifi_list);
        lv_obj_set_size(row, 736, 44);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x232B36), 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_add_event_cb(row, ap_row_cb, LV_EVENT_CLICKED, s_aps[i].ssid);

        char buf[64];
        snprintf(buf, sizeof(buf), "%s%.32s", s_aps[i].secure ? "[*] " : "", s_aps[i].ssid);
        lv_obj_t *l = lv_label_create(row);
        lv_label_set_text(l, buf);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 12, 0);

        char r[20];
        snprintf(r, sizeof(r), "%d dBm", s_aps[i].rssi);
        lv_obj_t *rl = lv_label_create(row);
        lv_label_set_text(rl, r);
        lv_obj_set_style_text_font(rl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(rl, COL_DIM, 0);
        lv_obj_align(rl, LV_ALIGN_RIGHT_MID, -12, 0);
    }
}

static void wifi_scan_task(void *arg)
{
    (void)arg;

    wifi_ap_t tmp[WIFI_MGR_MAX_APS];
    int n = wifi_mgr_scan(tmp, WIFI_MGR_MAX_APS);

    bsp_display_lock(0);
    if (n > 0) {
        memcpy(s_aps, tmp, sizeof(wifi_ap_t) * n);
        s_ap_n = n;
    } else {
        s_ap_n = 0;
    }
    build_ap_list();
    wifi_status_refresh();
    bsp_display_unlock();

    vTaskDelete(NULL);
}

static void wifi_scan_cb(lv_event_t *e)
{
    (void)e;
    if (!wifi_mgr_ready()) {
        if (s_wifi_status) lv_label_set_text(s_wifi_status, "Wi-Fi not initialized");
        return;
    }
    ESP_LOGI(TAG, "scan requested");
    xTaskCreate(wifi_scan_task, "wifi_scan", 8192, NULL, 3, NULL);
}

/* ---------------- 自绘键盘 ---------------- */

static lv_obj_t *add_key(lv_obj_t *parent, int x, int y, int w, const char *label,
                         lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, KEY_H);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x2A3340), 0);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, label);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_center(l);
    return b;
}

static void key_char_cb(lv_event_t *e)
{
    lv_obj_t *btn = lv_event_get_target(e);
    lv_obj_t *l = lv_obj_get_child(btn, 0);
    if (!l || !s_pw_ta) return;

    const char *txt = lv_label_get_text(l);
    if (!txt) return;

    if (strcmp(txt, "space") == 0) {
        lv_textarea_add_text(s_pw_ta, " ");
    } else if (txt[0] && txt[1] == '\0') {
        lv_textarea_add_text(s_pw_ta, txt);
    }
}

static void key_del_cb(lv_event_t *e)
{
    (void)e;
    if (!s_pw_ta) return;

    const char *t = lv_textarea_get_text(s_pw_ta);
    size_t n = strlen(t);
    if (n == 0) return;

    char buf[72];
    strncpy(buf, t, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    buf[n - 1] = '\0';
    lv_textarea_set_text(s_pw_ta, buf);
}

static void key_shift_cb(lv_event_t *e)
{
    (void)e;
    s_shift = !s_shift;

    for (int i = 0; i < 26; i++) {
        if (!s_letter_btn[i]) continue;
        lv_obj_t *l = lv_obj_get_child(s_letter_btn[i], 0);
        if (!l) continue;

        char c[2] = { s_letter_ch[i], '\0' };
        if (s_shift && c[0] >= 'a' && c[0] <= 'z') c[0] -= 32;
        lv_label_set_text(l, c);
    }
    if (s_shift_btn) {
        lv_obj_set_style_bg_color(s_shift_btn, s_shift ? COL_ACCENT : lv_color_hex(0x2A3340), 0);
    }
}

static void build_keypad(lv_obj_t *parent)
{
    int x0 = (SCR_W - (10 * KEY_W + 9 * KEY_GAP)) / 2;

    const char *digits = "1234567890";
    for (int i = 0; i < 10; i++) {
        char s[2] = { digits[i], '\0' };
        add_key(parent, x0 + i * (KEY_W + KEY_GAP), KBD_Y0, KEY_W, s, key_char_cb);
    }

    const char *row1 = "qwertyuiop";
    for (int i = 0; i < 10; i++) {
        char s[2] = { row1[i], '\0' };
        s_letter_btn[row1[i] - 'a'] = add_key(parent, x0 + i * (KEY_W + KEY_GAP),
                                              KBD_Y0 + ROW_H, KEY_W, s, key_char_cb);
        s_letter_ch[row1[i] - 'a'] = row1[i];
    }

    const char *row2 = "asdfghjkl";
    x0 = (SCR_W - (9 * KEY_W + 8 * KEY_GAP)) / 2;
    for (int i = 0; i < 9; i++) {
        char s[2] = { row2[i], '\0' };
        s_letter_btn[row2[i] - 'a'] = add_key(parent, x0 + i * (KEY_W + KEY_GAP),
                                              KBD_Y0 + ROW_H * 2, KEY_W, s, key_char_cb);
        s_letter_ch[row2[i] - 'a'] = row2[i];
    }

    /* shift + zxcvbnm + DEL */
    const int w_sp = 90;
    const int row_w = w_sp + KEY_GAP + 7 * (KEY_W + KEY_GAP) + w_sp;
    int rx = (SCR_W - row_w) / 2;

    s_shift_btn = add_key(parent, rx, KBD_Y0 + ROW_H * 3, w_sp, "shift", key_shift_cb);

    const char *row3 = "zxcvbnm";
    for (int i = 0; i < 7; i++) {
        char s[2] = { row3[i], '\0' };
        s_letter_btn[row3[i] - 'a'] = add_key(parent, rx + w_sp + KEY_GAP + i * (KEY_W + KEY_GAP),
                                              KBD_Y0 + ROW_H * 3, KEY_W, s, key_char_cb);
        s_letter_ch[row3[i] - 'a'] = row3[i];
    }

    lv_obj_t *del = add_key(parent, rx + w_sp + KEY_GAP + 7 * (KEY_W + KEY_GAP),
                            KBD_Y0 + ROW_H * 3, w_sp, "DEL", key_del_cb);
    lv_obj_set_style_bg_color(del, lv_color_hex(0x8C3A3A), 0);

    /* 符号 + 空格 */
    const char *syms = ".-_@";
    int x = (SCR_W - (4 * 70 + 3 * KEY_GAP + KEY_GAP + 150)) / 2;
    for (int i = 0; i < 4; i++) {
        char s[2] = { syms[i], '\0' };
        add_key(parent, x + i * (70 + KEY_GAP), KBD_Y0 + ROW_H * 4, 70, s, key_char_cb);
    }
    add_key(parent, x + 4 * (70 + KEY_GAP), KBD_Y0 + ROW_H * 4, 150, "space", key_char_cb);
}

/* ---------------- 密码弹框 ---------------- */

static void pw_close(void)
{
    if (s_pw_modal) {
        lv_obj_del(s_pw_modal);
        s_pw_modal = NULL;
        s_pw_ta = NULL;
    }
    for (int i = 0; i < 26; i++) s_letter_btn[i] = NULL;
    s_shift_btn = NULL;
    s_shift = false;
}

static void pw_cancel_cb(lv_event_t *e) { (void)e; pw_close(); }

static void pw_connect_cb(lv_event_t *e)
{
    (void)e;
    if (s_pw_ta) {
        esp_err_t err = wifi_mgr_connect(s_pw_ssid, lv_textarea_get_text(s_pw_ta));
        ESP_LOGI(TAG, "connect \"%s\" -> %s", s_pw_ssid, esp_err_to_name(err));
        wifi_status_refresh();
    }
    pw_close();
}

static void open_pw_dialog(const char *ssid)
{
    if (s_pw_modal || !s_page) return;

    strncpy(s_pw_ssid, ssid, sizeof(s_pw_ssid) - 1);
    s_pw_ssid[sizeof(s_pw_ssid) - 1] = '\0';

    s_pw_modal = lv_obj_create(s_page);
    lv_obj_set_size(s_pw_modal, SCR_W, SCR_H);
    lv_obj_set_pos(s_pw_modal, 0, 0);
    lv_obj_set_style_bg_color(s_pw_modal, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_pw_modal, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_pw_modal, 0, 0);
    lv_obj_set_style_radius(s_pw_modal, 0, 0);
    lv_obj_set_style_pad_all(s_pw_modal, 0, 0);
    lv_obj_clear_flag(s_pw_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_pw_modal, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *panel = lv_obj_create(s_pw_modal);
    lv_obj_set_pos(panel, 16, 8);
    lv_obj_set_size(panel, 768, 120);
    lv_obj_set_style_bg_color(panel, COL_PANEL, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 10, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    mk_label(panel, s_pw_ssid, &lv_font_montserrat_20, COL_TEXT, 0, 0);

    s_pw_ta = lv_textarea_create(panel);
    lv_obj_set_size(s_pw_ta, 490, 50);
    lv_obj_set_pos(s_pw_ta, 0, 32);
    lv_textarea_set_one_line(s_pw_ta, true);
    lv_textarea_set_password_mode(s_pw_ta, true);
    lv_textarea_set_placeholder_text(s_pw_ta, "password");

    mk_button(panel, 502, 32, 110, 50, "Cancel", pw_cancel_cb, NULL);
    mk_button(panel, 622, 32, 110, 50, "Connect", pw_connect_cb, NULL);

    build_keypad(s_pw_modal);
}

static void build_wifi_tab(lv_obj_t *parent)
{
    s_wifi_status = mk_label(parent, "Wi-Fi idle", &lv_font_montserrat_20, COL_DIM, 16, 6);

    lv_obj_t *b = mk_button(parent, 16, 44, 140, 40, "Scan", wifi_scan_cb, NULL);
    lv_obj_set_style_bg_color(b, COL_ACCENT, 0);

    s_wifi_list = lv_obj_create(parent);
    lv_obj_set_pos(s_wifi_list, 16, 96);
    lv_obj_set_size(s_wifi_list, 768, 240);
    lv_obj_set_style_bg_color(s_wifi_list, COL_PANEL, 0);
    lv_obj_set_style_border_width(s_wifi_list, 0, 0);
    lv_obj_set_style_radius(s_wifi_list, 10, 0);
    lv_obj_set_style_pad_all(s_wifi_list, 10, 0);
    lv_obj_set_flex_flow(s_wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_wifi_list, 6, 0);

    mk_label(s_wifi_list, "Tap Scan", &lv_font_montserrat_16, COL_DIM, 6, 6);

    s_wifi_timer = lv_timer_create(wifi_timer_cb, 500, NULL);
}

/* ---------------- 打开 / 关闭 ---------------- */

static void close_now(void)
{
    if (s_wifi_timer) { lv_timer_del(s_wifi_timer); s_wifi_timer = NULL; }
    pw_close();

    if (s_page) {
        lv_obj_del(s_page);
        s_page = NULL;
    }
    for (int i = 0; i < 2; i++) { s_tab_page[i] = NULL; s_tab_btn[i] = NULL; }
    s_wifi_status = NULL;
    s_wifi_list = NULL;
    s_bright_val = NULL;
    s_vol_val = NULL;
    s_bat_label = NULL;
    s_tab_cur = -1;
}

static void close_anim_done_cb(lv_anim_t *a)
{
    (void)a;
    close_now();
    s_closing = false;
    ESP_LOGI(TAG, "settings closed");
}

static void close_cb(lv_event_t *e)
{
    (void)e;
    if (!s_page || s_closing) return;

    s_closing = true;
    pw_close();

    /* 向右滑出（ease_in） */
    anim_run(s_page, anim_x_cb, 0, SCR_W, 220, 0, lv_anim_path_ease_in);

    /* 淡出并删除：只用一个动画负责 opa，完成时删页面，避免两个动画抢同一属性 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_page);
    lv_anim_set_values(&a, 255, 0);
    lv_anim_set_duration(&a, 210);
    lv_anim_set_exec_cb(&a, anim_opa_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_completed_cb(&a, close_anim_done_cb);
    lv_anim_start(&a);
}

static void pins_cb(lv_event_t *e)
{
    (void)e;
    ui_pins_open(lv_screen_active());
}

static void analysis_cb(lv_event_t *e)
{
    (void)e;
    ui_analysis_open(lv_screen_active());
}

void ui_settings_open(lv_obj_t *parent)
{
    if (s_page || s_opening || s_closing) return;

    s_opening = true;

    s_page = lv_obj_create(parent);
    lv_obj_set_size(s_page, SCR_W, SCR_H);
    lv_obj_set_pos(s_page, 0, 0);
    lv_obj_set_style_bg_color(s_page, COL_BG, 0);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page, 0, 0);
    lv_obj_set_style_radius(s_page, 0, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);

    mk_label(s_page, "SETTINGS", &lv_font_montserrat_24, COL_TEXT, 24, 14);

    mk_button(s_page, 676, 10, 108, 40, "Back", close_cb, NULL);

    const char *tabs[2] = { "Wi-Fi", "System" };
    for (int i = 0; i < 2; i++) {
        s_tab_btn[i] = mk_button(s_page, 24 + i * 190, 70, 180, 44, tabs[i], tab_cb,
                                 (void *)(intptr_t)i);
    }

    /* 右上角：数据分析和引脚定义各自是独立页面 */
    lv_obj_t *ana = mk_button(s_page, 460, 10, 100, 40, "Analysis", analysis_cb, NULL);
    lv_obj_set_style_bg_color(ana, COL_ACCENT, 0);

    lv_obj_t *pins = mk_button(s_page, 568, 10, 100, 40, "Pins", pins_cb, NULL);
    lv_obj_set_style_bg_color(pins, lv_color_hex(0x2E7D32), 0);

    for (int i = 0; i < 2; i++) {
        s_tab_page[i] = lv_obj_create(s_page);
        lv_obj_set_pos(s_tab_page[i], 0, 124);
        lv_obj_set_size(s_tab_page[i], SCR_W, 340);
        lv_obj_set_style_bg_opa(s_tab_page[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_tab_page[i], 0, 0);
        lv_obj_set_style_pad_all(s_tab_page[i], 0, 0);
        lv_obj_clear_flag(s_tab_page[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    build_wifi_tab(s_tab_page[0]);
    build_system_tab(s_tab_page[1]);

    s_tab_cur = 0;
    style_tabs();

    /* 入场：从右侧滑入 + 淡入，ease_out */
    lv_obj_set_x(s_page, SCR_W);
    lv_obj_set_style_opa(s_page, LV_OPA_TRANSP, 0);
    anim_run(s_page, anim_x_cb, SCR_W, 0, 280, 0, lv_anim_path_ease_out);
    anim_run(s_page, anim_opa_cb, 0, 255, 240, 0, lv_anim_path_ease_out);

    s_opening = false;
    ESP_LOGI(TAG, "settings opened (landscape)");
}
