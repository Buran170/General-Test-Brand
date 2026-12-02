/*
 * 40PIN 排座定义页（竖屏 480x800）
 *
 * 面板原生是 480x800，但适配层把 LVGL 画布转成了 800x480 横屏。
 * 这里建一个 480x800 的容器再整体旋转 270° 抵消掉，实物上就是竖着看的
 * —— 读的时候把设备转 90°。
 *
 * 过场用背光渐隐：旋转容器每帧都要整屏重渲染，用它做 opa/缩放动画帧率会崩。
 */

#include "ui_pins.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"

static const char *TAG = "ui_pins";

#define PG_W 480
#define PG_H 800

#define COL_BG     lv_color_hex(0x0E1216)
#define COL_PANEL  lv_color_hex(0x1A2028)
#define COL_TEXT   lv_color_hex(0xE8EEF5)
#define COL_DIM    lv_color_hex(0x8FA0B5)
#define COL_ACCENT lv_color_hex(0x3D8BFD)

/* ---------------- 引脚表 ---------------- */

enum { T_5V, T_3V3, T_GND, T_GPIO, T_I2C, T_USB, T_NUM };

static const uint32_t k_type_color[T_NUM] = {
    0xE05353, 0xE08A3C, 0x55606E, 0x3D8BFD, 0x3DD68C, 0xB48CFF,
};

static const char *k_type_name[T_NUM] = { "5V", "3V3", "GND", "GPIO", "I2C", "USB" };

typedef struct {
    const char *sig;
    uint8_t     type;
} pin_t;

static const pin_t k_pins[40] = {
    { "5V",          T_5V   }, { "3V3",         T_3V3  },
    { "5V",          T_5V   }, { "SDA(GPIO7)",  T_I2C  },
    { "GND",         T_GND  }, { "SCL(GPIO8)",  T_I2C  },
    { "GPIO37",      T_GPIO }, { "GPIO2",       T_GPIO },
    { "GPIO38",      T_GPIO }, { "GND",         T_GND  },
    { "GPIO5",       T_GPIO }, { "GPIO3",       T_GPIO },
    { "GND",         T_GND  }, { "GPIO4",       T_GPIO },
    { "GPIO21",      T_GPIO }, { "GPIO28",      T_GPIO },
    { "GPIO22",      T_GPIO }, { "3V3",         T_3V3  },
    { "GND",         T_GND  }, { "GPIO29",      T_GPIO },
    { "USB1_N(G24)", T_USB  }, { "GPIO30",      T_GPIO },
    { "USB1_P(G25)", T_USB  }, { "GPIO31",      T_GPIO },
    { "USBD_N",      T_USB  }, { "GND",         T_GND  },
    { "USBD_P",      T_USB  }, { "GPIO34",      T_GPIO },
    { "GND",         T_GND  }, { "GPIO35",      T_GPIO },
    { "GPIO32",      T_GPIO }, { "GPIO49",      T_GPIO },
    { "GND",         T_GND  }, { "GPIO50",      T_GPIO },
    { "GPIO46",      T_GPIO }, { "GPIO51",      T_GPIO },
    { "GPIO47",      T_GPIO }, { "GPIO52",      T_GPIO },
    { "GPIO48",      T_GPIO }, { "GND",         T_GND  },
};

#define PIN_BIT(n) (1ULL << ((n) - 1))

static const struct {
    const char *label;
    uint64_t    mask;
} k_presets[] = {
    { "All",    ~0ULL },
    { "Thrust", PIN_BIT(15) | PIN_BIT(17) | PIN_BIT(19) },
    { "I2C",    PIN_BIT(2) | PIN_BIT(4) | PIN_BIT(5) | PIN_BIT(6) },
    { "UART0",  PIN_BIT(7) | PIN_BIT(9) | PIN_BIT(10) },
};

static lv_obj_t *s_page;
static lv_obj_t *s_cells[40];
static lv_obj_t *s_preset_btn[4];
static bool      s_opening;
static bool      s_closing;

/* ---------------- 背光过场 ---------------- */

static void anim_bright_cb(void *var, int32_t v)
{
    (void)var;
    bsp_display_brightness_set((int)v);
}

static void bright_anim(int32_t from, int32_t to, uint32_t dur,
                        lv_anim_path_cb_t path, lv_anim_completed_cb_t done)
{
    static int32_t dummy;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &dummy);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, dur);
    lv_anim_set_exec_cb(&a, anim_bright_cb);
    lv_anim_set_path_cb(&a, path);
    if (done) lv_anim_set_completed_cb(&a, done);
    lv_anim_start(&a);
}

/* ---------------- 小工具 ---------------- */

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

static void apply_preset(int idx)
{
    uint64_t mask = k_presets[idx].mask;

    for (int i = 0; i < 40; i++) {
        lv_obj_t *c = s_cells[i];
        if (!c) continue;
        bool on = (mask >> i) & 1ULL;
        lv_obj_set_style_bg_opa(c, on ? LV_OPA_COVER : LV_OPA_20, 0);
        lv_obj_set_style_border_width(c, on ? 2 : 0, 0);
        lv_obj_set_style_border_color(c, lv_color_white(), 0);
    }
    for (int i = 0; i < 4; i++) {
        if (!s_preset_btn[i]) continue;
        lv_obj_set_style_bg_color(s_preset_btn[i], (i == idx) ? COL_ACCENT : COL_PANEL, 0);
    }
    ESP_LOGI(TAG, "preset '%s'", k_presets[idx].label);
}

static void preset_cb(lv_event_t *e)
{
    apply_preset((int)(intptr_t)lv_event_get_user_data(e));
}

/* ---------------- 关闭 ---------------- */

static void fadein_timer_cb(lv_timer_t *t)
{
    lv_timer_del(t);
    bright_anim(0, 100, 180, lv_anim_path_ease_out, NULL);
}

static void close_done_cb(lv_anim_t *a)
{
    (void)a;

    if (s_page) {
        /* DSI 三缓冲：先隐藏逼底下重绘，再删，隔一会儿才开背光 */
        lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
        lv_refr_now(NULL);
        lv_obj_del(s_page);
        s_page = NULL;
    }
    for (int i = 0; i < 40; i++) s_cells[i] = NULL;
    for (int i = 0; i < 4; i++) s_preset_btn[i] = NULL;

    lv_timer_create(fadein_timer_cb, 60, NULL);
    s_closing = false;
    ESP_LOGI(TAG, "pins page closed");
}

static void close_cb(lv_event_t *e)
{
    (void)e;
    if (!s_page || s_closing) return;

    s_closing = true;
    bright_anim(100, 0, 130, lv_anim_path_ease_in, close_done_cb);
}

/* ---------------- 构建 ---------------- */

static void build_page(lv_obj_t *parent)
{
    s_page = lv_obj_create(parent);
    lv_obj_set_size(s_page, PG_W, PG_H);
    lv_obj_center(s_page);
    lv_obj_set_style_bg_color(s_page, COL_BG, 0);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_page, 0, 0);
    lv_obj_set_style_radius(s_page, 0, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_clear_flag(s_page, LV_OBJ_FLAG_SCROLLABLE);

    /* 抵消适配层的 90° */
    lv_obj_set_style_transform_rotation(s_page, 2700, 0);
    lv_obj_set_style_transform_pivot_x(s_page, PG_W / 2, 0);
    lv_obj_set_style_transform_pivot_y(s_page, PG_H / 2, 0);

    lv_obj_t *title = mk_label(s_page, "40PIN HEADER", &lv_font_montserrat_24, COL_TEXT, 20, 16);
    (void)title;

    lv_obj_t *back = lv_button_create(s_page);
    lv_obj_set_pos(back, 352, 12);
    lv_obj_set_size(back, 108, 44);
    lv_obj_set_style_bg_color(back, COL_PANEL, 0);
    lv_obj_set_style_radius(back, 8, 0);
    lv_obj_add_event_cb(back, close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bl = lv_label_create(back);
    lv_label_set_text(bl, "Back");
    lv_obj_set_style_text_font(bl, &lv_font_montserrat_16, 0);
    lv_obj_center(bl);

    /* 功能预设 */
    for (int i = 0; i < 4; i++) {
        lv_obj_t *b = lv_button_create(s_page);
        lv_obj_set_pos(b, 11 + i * 116, 66);
        lv_obj_set_size(b, 110, 40);
        lv_obj_set_style_bg_color(b, COL_PANEL, 0);
        lv_obj_set_style_radius(b, 8, 0);
        lv_obj_add_event_cb(b, preset_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, k_presets[i].label);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_center(l);

        s_preset_btn[i] = b;
    }

    /* 引脚网格 2x20 */
    lv_obj_t *panel = lv_obj_create(s_page);
    lv_obj_set_pos(panel, 16, 120);
    lv_obj_set_size(panel, 448, 540);
    lv_obj_set_style_bg_color(panel, COL_PANEL, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 10, 0);
    lv_obj_set_style_pad_all(panel, 8, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    const int col_w = 216;
    const int row_h = 27;

    for (int r = 0; r < 20; r++) {
        for (int c = 0; c < 2; c++) {
            int pin_no = r * 2 + c + 1;
            const pin_t *p = &k_pins[pin_no - 1];

            lv_obj_t *cell = lv_obj_create(panel);
            lv_obj_set_pos(cell, c * col_w, r * row_h);
            lv_obj_set_size(cell, col_w - 4, row_h - 3);
            lv_obj_set_style_bg_color(cell, lv_color_hex(k_type_color[p->type]), 0);
            lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(cell, 0, 0);
            lv_obj_set_style_radius(cell, 5, 0);
            lv_obj_set_style_pad_all(cell, 0, 0);
            lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);

            char num[8];
            snprintf(num, sizeof(num), "%d", pin_no);
            mk_label(cell, num, &lv_font_montserrat_14, lv_color_hex(0x0E1216), 6, 4);
            mk_label(cell, p->sig, &lv_font_montserrat_14, COL_TEXT, 30, 4);

            s_cells[pin_no - 1] = cell;
        }
    }

    /* 图例 */
    for (int i = 0; i < T_NUM; i++) {
        int x = 16 + (i % 3) * 150;
        int y = 676 + (i / 3) * 30;

        lv_obj_t *dot = lv_obj_create(s_page);
        lv_obj_set_pos(dot, x, y + 4);
        lv_obj_set_size(dot, 12, 12);
        lv_obj_set_style_bg_color(dot, lv_color_hex(k_type_color[i]), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_set_style_radius(dot, 2, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);

        mk_label(s_page, k_type_name[i], &lv_font_montserrat_14, COL_DIM, x + 18, y);
    }

    apply_preset(0);
}

static void open_fade_done_cb(lv_anim_t *a)
{
    (void)a;
    build_page(lv_screen_active());
    s_opening = false;
    lv_refr_now(NULL);
    bright_anim(0, 100, 200, lv_anim_path_ease_out, NULL);
    ESP_LOGI(TAG, "pins page opened");
}

void ui_pins_open(lv_obj_t *parent)
{
    (void)parent;
    if (s_page || s_opening || s_closing) return;

    s_opening = true;
    bright_anim(100, 0, 130, lv_anim_path_ease_in, open_fade_done_cb);
}
