/*
 * 开机自检页
 *
 * 逐项跑真实检查（不是写死的勾）：
 *   CHIP        esp_chip_info()            — 型号 / 核数 / 版本
 *   FLASH       esp_flash_get_size()       — 容量
 *   PSRAM       heap_caps_get_total_size() — 大小
 *   HEAP        heap_caps_get_free_size()  — 内部 RAM 余量
 *   DISPLAY     lv_display_get_default()   — 分辨率
 *   TOUCH       i2c_master_probe(0x5D)     — GT911 是否应答
 *   METER UART  thrust_meter_ready()       — 串口是否就绪 + 已收字节
 *   BATTERY     hw_bat_voltage()           — ADC 电压
 *   SD CARD     statvfs("/sdcard")         — 挂载 + 剩余/总容量
 *   AUDIO       hw_audio_probe()           — 真的把 ES8311 codec 打开一次
 *   USB MSC     sd_storage_usb_ok()        — TinyUSB 协议栈是否装上（U 盘功能）
 *   WI-FI       wifi_mgr_ready()           — C6 协处理器是否握手完成
 *
 * 12 项，双列排（单列 40px 行高放不下 480 高的屏）。
 *
 * 用定时器一项一项跑，进度条跟着走；Wi-Fi 最多等 3 秒，等不到只标"启动中"而不是失败
 * （C6 握手本来就要几秒）。
 */

#include "ui_selftest.h"

#include <stdio.h>
#include <string.h>

#include "esp_vfs_fat.h"

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"

#include "thrust_data.h"
#include "hw_probe.h"
#include "sd_storage.h"
#include "wifi_mgr.h"

static const char *TAG = "selftest";

/* 临时诊断：强制让 SD 项失败，用来验证红字汇总显示（默认关） */
#define DIAG_FORCE_FAIL 0

#define SCR_W 800
#define SCR_H 480

#define COL_BG     lv_color_hex(0x0E1216)
#define COL_PANEL  lv_color_hex(0x1A2028)
#define COL_TEXT   lv_color_hex(0xE8EEF5)
#define COL_DIM    lv_color_hex(0x8FA0B5)
#define COL_OK     lv_color_hex(0x3DD68C)
#define COL_FAIL   lv_color_hex(0xE05353)
#define COL_WAIT   lv_color_hex(0xFFB020)
#define COL_DARK   lv_color_hex(0x1A2028)

enum { S_PENDING, S_OK, S_FAIL, S_WAIT };

enum {
    CK_CHIP, CK_FLASH, CK_PSRAM, CK_HEAP,
    CK_DISPLAY, CK_TOUCH, CK_UART, CK_BATTERY,
    CK_SD, CK_AUDIO, CK_USB, CK_WIFI,
    CK_NUM
};

static const char *k_names[CK_NUM] = {
    "CHIP", "FLASH", "PSRAM", "HEAP",
    "DISPLAY", "TOUCH", "METER UART", "BATTERY",
    "SD CARD", "AUDIO", "USB MSC", "WI-FI (C6)",
};

static lv_obj_t *s_page;
static lv_obj_t *s_row[CK_NUM];
static lv_obj_t *s_val[CK_NUM];
static lv_obj_t *s_badge[CK_NUM];
static lv_obj_t *s_bar;
static lv_obj_t *s_summary;
static lv_timer_t *s_timer;
static ui_selftest_done_cb_t s_done;

static int      s_idx;
static int      s_fails;
static int      s_state[CK_NUM];
static int64_t  s_wifi_wait_from;

/* ---------------- 动画工具 ---------------- */

static void anim_opa_cb(void *o, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, 0);
}

static void anim_x_cb(void *o, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)o, v);
}

static void anim_scale_cb(void *o, int32_t v)
{
    lv_obj_set_style_transform_scale((lv_obj_t *)o, v, 0);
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

/* 色块状态变化时弹一下（缩放带过冲，非线性） */
static void badge_pop(lv_obj_t *b)
{
    if (!b) return;
    lv_obj_set_style_transform_pivot_x(b, lv_obj_get_width(b) / 2, 0);
    lv_obj_set_style_transform_pivot_y(b, lv_obj_get_height(b) / 2, 0);
    anim_run(b, anim_scale_cb, 180, 256, 280, 0, lv_anim_path_overshoot);
}

/* ---------------- 控件 ---------------- */

static void row_set(int i, int state, const char *value)
{
    if (i < 0 || i >= CK_NUM) return;

    s_state[i] = state;

    if (s_val[i] && value) {
        if (strcmp(lv_label_get_text(s_val[i]), value) != 0) {
            lv_label_set_text(s_val[i], value);
        }
    }

    if (!s_badge[i]) return;

    const char *txt = "...";
    lv_color_t col = COL_DARK;
    switch (state) {
    case S_OK:   txt = "OK";   col = COL_OK;   break;
    case S_FAIL: txt = "FAIL"; col = COL_FAIL; break;
    case S_WAIT: txt = "WAIT"; col = COL_WAIT; break;
    default:     txt = "...";  col = COL_DARK; break;
    }

    lv_obj_set_style_bg_color(s_badge[i], col, 0);
    lv_obj_t *l = lv_obj_get_child(s_badge[i], 0);
    if (l) {
        lv_label_set_text(l, txt);
        lv_obj_set_style_text_color(l,
            (state == S_PENDING) ? COL_DIM : lv_color_hex(0x0E1216), 0);
    }

    /* 有结果了就弹一下 */
    if (state != S_PENDING) badge_pop(s_badge[i]);
}

static void update_progress(void)
{
    if (!s_bar) return;
    lv_bar_set_value(s_bar, s_idx * 100 / CK_NUM, LV_ANIM_ON);
}

/* ---------------- 检查项 ---------------- */

/* 返回 S_OK / S_FAIL；value 写进 buf */
static int run_check(int i, char *buf, size_t n)
{
    switch (i) {
    case CK_CHIP: {
        esp_chip_info_t ci;
        esp_chip_info(&ci);
        snprintf(buf, n, "ESP32-P4  %d core  rev v%d.%d",
                 ci.cores, ci.revision / 100, ci.revision % 100);
        return (ci.cores > 0) ? S_OK : S_FAIL;
    }
    case CK_FLASH: {
        uint32_t sz = 0;
        esp_err_t e = esp_flash_get_size(NULL, &sz);
        snprintf(buf, n, "%.0f MB %s", sz / 1048576.0f, e == ESP_OK ? "" : "(?)");
        return (e == ESP_OK && sz >= 4 * 1024 * 1024) ? S_OK : S_FAIL;
    }
    case CK_PSRAM: {
        size_t ps = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
        snprintf(buf, n, "%.1f MB", ps / 1048576.0f);
        return ps ? S_OK : S_FAIL;
    }
    case CK_HEAP: {
        size_t hf = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        snprintf(buf, n, "%u KB free", (unsigned)(hf / 1024));
        return (hf > 64 * 1024) ? S_OK : S_FAIL;
    }
    case CK_DISPLAY: {
        lv_display_t *d = lv_display_get_default();
        if (!d) { snprintf(buf, n, "no display"); return S_FAIL; }
        int w = lv_display_get_horizontal_resolution(d);
        int h = lv_display_get_vertical_resolution(d);
        snprintf(buf, n, "%d x %d", w, h);
        return (w > 0 && h > 0) ? S_OK : S_FAIL;
    }
    case CK_TOUCH: {
        /*
         * GT911 有两个可能的地址：复位时 INT 脚电平决定选 0x5D 还是 0x14。
         * 掉电重插后可能换一个，所以两个都要探（BSP 自己也是这么干的）。
         */
        i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
        esp_err_t e_5d = bus ? i2c_master_probe(bus, 0x5D, 100) : ESP_FAIL;
        esp_err_t e_14 = (bus && e_5d != ESP_OK) ? i2c_master_probe(bus, 0x14, 100) : ESP_FAIL;

        if (e_5d == ESP_OK)      snprintf(buf, n, "GT911 @0x5D acked");
        else if (e_14 == ESP_OK) snprintf(buf, n, "GT911 @0x14 acked");
        else                     snprintf(buf, n, "GT911 no ack");

        return (e_5d == ESP_OK || e_14 == ESP_OK) ? S_OK : S_FAIL;
    }
    case CK_UART: {
        bool ready = thrust_meter_ready();
        snprintf(buf, n, "UART1 %s  %u B rx",
                 ready ? "ready" : "no drv", (unsigned)thrust_data_rx_bytes());
        return ready ? S_OK : S_FAIL;
    }
    case CK_BATTERY: {
        float v = hw_bat_voltage();
        if (v < 0) { snprintf(buf, n, "adc error"); return S_FAIL; }

        int pct = (int)((v - 3.0f) / (4.2f - 3.0f) * 100.0f);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;

        snprintf(buf, n, "%.2f V  (%d%%)", (double)v, pct);
        return (v > 2.5f) ? S_OK : S_FAIL;
    }
    case CK_SD: {
#if DIAG_FORCE_FAIL
        snprintf(buf, n, "forced fail diag");
        return S_FAIL;
#endif
        if (!sd_storage_ready()) {
            snprintf(buf, n, "no card");
            return S_FAIL;
        }
        esp_err_t e = sd_storage_ensure_app();
        if (e == ESP_ERR_INVALID_STATE) {
            snprintf(buf, n, "in use by PC");
            return S_WAIT;
        }
        if (e != ESP_OK) {
            snprintf(buf, n, "mount failed");
            return S_FAIL;
        }

        /*
         * 用 esp_vfs_fat_info() 而不是 statvfs()：后者在 FAT VFS 上拿不到块信息
         * （实测 f_blocks 为 0，只能退化成一句 "mounted"）。
         */
        uint64_t total = 0, freeb = 0;
        if (esp_vfs_fat_info(SD_STORAGE_MOUNT_POINT, &total, &freeb) == ESP_OK && total) {
            snprintf(buf, n, "%.0f/%.0f GB free",
                     (double)freeb / 1e9, (double)total / 1e9);
        } else {
            snprintf(buf, n, "mounted");
        }
        return S_OK;
    }
    case CK_AUDIO: {
        /* 首次会真的打开 codec（约 200ms），之后常驻，提示音也复用这个句柄 */
        bool ok = hw_audio_probe();
        snprintf(buf, n, ok ? "ES8311 ready" : "codec open failed");
        return ok ? S_OK : S_FAIL;
    }
    case CK_USB: {
        bool ok = sd_storage_usb_ok();
        snprintf(buf, n, ok ? "MSC ready" : "not installed");
        return ok ? S_OK : S_FAIL;
    }
    case CK_WIFI: {
        bool ready = wifi_mgr_ready();
        snprintf(buf, n, ready ? "C6 linked" : "C6 handshaking...");
        return ready ? S_OK : S_WAIT;
    }
    default:
        snprintf(buf, n, "-");
        return S_FAIL;
    }
}

/* ---------------- 主循环 ---------------- */

static void finish_cb(lv_timer_t *t)
{
    lv_timer_del(t);

    if (s_done) s_done();

    if (s_page) {
        lv_obj_del(s_page);
        s_page = NULL;
    }
    for (int i = 0; i < CK_NUM; i++) { s_val[i] = NULL; s_badge[i] = NULL; }
    s_bar = NULL;
    s_summary = NULL;
}

/* 提示音要开关 codec，会花几百毫秒，别卡住 LVGL 任务 */
static void beep_task(void *arg)
{
    (void)arg;
    hw_beep_focus();
    vTaskDelete(NULL);
}

static void summary_and_finish(void)
{
    /* 先停掉扫描定时器，否则它每 90ms 又会调回这里，把界面反复重建 */
    if (s_timer) { lv_timer_del(s_timer); s_timer = NULL; }

    if (s_summary) {
        if (s_fails == 0) {
            lv_label_set_text(s_summary, "ALL PASS");
            lv_obj_set_style_text_color(s_summary, COL_OK, 0);

            /* 全过才响：相机合焦那种"嘀嘀" */
            xTaskCreate(beep_task, "beep", 4096, NULL, 2, NULL);
        } else {
            /*
             * 注意：LVGL 的 Montserrat 字体**没有中文字形**，
             * 这里曾经写成 "%d 项异常"，屏上就成了一片空白/方块。
             * 显示用的字符串一律用 ASCII。
             */
            char b[96];
            size_t used = (size_t)snprintf(b, sizeof(b), "%d FAILED:", s_fails);

            int shown = 0;
            for (int i = 0; i < CK_NUM; i++) {
                if (s_state[i] != S_FAIL) continue;

                int room = (int)sizeof(b) - (int)used - 1;
                if (room <= 2) break;               /* 放不下了，剩下的不列 */

                int w = snprintf(b + used, (size_t)room, " %s", k_names[i]);
                if (w < 0) break;
                used += (size_t)w;
                shown++;

                if (shown >= 3 && i < CK_NUM - 1) {  /* 最多列 3 个，后面省略 */
                    for (int j = i + 1; j < CK_NUM; j++) {
                        if (s_state[j] == S_FAIL) {
                            snprintf(b + used, sizeof(b) - used, " +");
                            break;
                        }
                    }
                    break;
                }
            }

            lv_label_set_text(s_summary, b);
            lv_obj_set_style_text_color(s_summary, COL_FAIL, 0);
            ESP_LOGI(TAG, "summary: \"%s\"", b);
        }
    }

    ESP_LOGI(TAG, "self test done, %d fail(s)", s_fails);

    /* 停留一下让人看清结果，再进主界面 */
    lv_timer_create(finish_cb, 900, NULL);
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;

    if (s_idx >= CK_NUM) { summary_and_finish(); return; }

    char buf[48] = {0};
    int st = run_check(s_idx, buf, sizeof(buf));

    /* Wi-Fi 没就绪：最多等 3 秒，超时就标"启动中"继续往下走 */
    if (s_idx == CK_WIFI && st == S_WAIT) {
        if (s_wifi_wait_from == 0) s_wifi_wait_from = esp_timer_get_time();
        int64_t waited = esp_timer_get_time() - s_wifi_wait_from;

        if (waited < 3000000) {
            row_set(s_idx, S_WAIT, buf);
            return;              /* 停在这一项等 */
        }
        snprintf(buf, sizeof(buf), "C6 still starting");
        row_set(s_idx, S_WAIT, buf);   /* 不算失败 */
        s_idx++;
        update_progress();
        return;
    }

    if (st == S_FAIL) s_fails++;
    row_set(s_idx, st, buf);

    ESP_LOGI(TAG, "%-12s %s", k_names[s_idx], buf);

    s_idx++;
    update_progress();

    if (s_idx >= CK_NUM) summary_and_finish();
}

/* ---------------- 构建 ---------------- */

void ui_selftest_start(lv_obj_t *parent, ui_selftest_done_cb_t on_done)
{
    if (s_page) return;

    s_done = on_done;
    s_idx = 0;
    s_fails = 0;
    s_wifi_wait_from = 0;

    s_page = lv_obj_create(parent);
    lv_obj_set_size(s_page, SCR_W, SCR_H);
    lv_obj_set_pos(s_page, 0, 0);
    lv_obj_set_style_bg_color(s_page, COL_BG, 0);
    lv_obj_set_style_border_width(s_page, 0, 0);
    lv_obj_set_style_radius(s_page, 0, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);

    /* 标题 */
    lv_obj_t *title = lv_label_create(s_page);
    lv_label_set_text(title, "SYSTEM SELF TEST");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, COL_TEXT, 0);
    lv_obj_set_pos(title, 24, 14);

    lv_obj_t *sub = lv_label_create(s_page);
    lv_label_set_text(sub, "p4-thrust  boot check");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(sub, COL_DIM, 0);
    lv_obj_align(sub, LV_ALIGN_TOP_RIGHT, -24, 20);

    /* 检查项：双列布局（12 项单列放不下），每行一个容器，方便整体做位移动画 */
    const int row_h = 58;
    const int y0 = 64;
    const int col_w = 392;
    const int rows_per_col = (CK_NUM + 1) / 2;

    for (int i = 0; i < CK_NUM; i++) {
        int col = i / rows_per_col;
        int r   = i % rows_per_col;
        int x   = 24 + col * col_w;
        int y   = y0 + r * row_h;

        lv_obj_t *row = lv_obj_create(s_page);
        lv_obj_set_size(row, col_w - 16, 50);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        s_row[i] = row;

        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, k_names[i]);
        lv_obj_set_style_text_font(name, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(name, COL_TEXT, 0);
        lv_obj_set_pos(name, 0, 4);

        s_val[i] = lv_label_create(row);
        lv_label_set_text(s_val[i], "");
        lv_obj_set_style_text_font(s_val[i], &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_val[i], COL_DIM, 0);
        lv_obj_set_pos(s_val[i], 0, 28);

        s_badge[i] = lv_obj_create(row);
        lv_obj_set_size(s_badge[i], 78, 28);
        lv_obj_set_pos(s_badge[i], col_w - 16 - 78, 8);
        lv_obj_set_style_bg_color(s_badge[i], COL_DARK, 0);
        lv_obj_set_style_border_width(s_badge[i], 0, 0);
        lv_obj_set_style_radius(s_badge[i], 6, 0);
        lv_obj_clear_flag(s_badge[i], LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *bl = lv_label_create(s_badge[i]);
        lv_label_set_text(bl, "...");
        lv_obj_set_style_text_font(bl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(bl, COL_DIM, 0);
        lv_obj_center(bl);

        /* 逐行滑入 + 淡入，ease_out，错开 35ms */
        uint32_t d = i * 35;
        lv_obj_set_pos(row, x - 48, y);
        lv_obj_set_style_opa(row, LV_OPA_TRANSP, 0);
        anim_run(row, anim_x_cb, x - 48, x, 280, d, lv_anim_path_ease_out);
        anim_run(row, anim_opa_cb, 0, 255, 240, d, lv_anim_path_ease_out);
    }

    /* 进度条 */
    s_bar = lv_bar_create(s_page);
    lv_obj_set_pos(s_bar, 24, y0 + rows_per_col * row_h + 6);
    lv_obj_set_size(s_bar, 752, 16);
    lv_bar_set_range(s_bar, 0, 100);
    lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_bar, COL_PANEL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x3D8BFD), LV_PART_INDICATOR);

    /* 总结 */
    s_summary = lv_label_create(s_page);
    lv_label_set_text(s_summary, "");
    lv_obj_set_style_text_font(s_summary, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_summary, COL_DIM, 0);
    lv_obj_align(s_summary, LV_ALIGN_BOTTOM_MID, 0, -18);

    s_timer = lv_timer_create(tick_cb, 90, NULL);

    /* 整页淡入（ease_out）—— 未旋转的页面，正好用来量动画开销 */
    lv_obj_set_style_opa(s_page, LV_OPA_TRANSP, 0);
    anim_run(s_page, anim_opa_cb, 0, 255, 260, 0, lv_anim_path_ease_out);

    ESP_LOGI(TAG, "self test started");
}
