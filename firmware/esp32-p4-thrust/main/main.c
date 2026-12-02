/*
 * ESP32-P4-WIFI6-Touch-LCD-4.3 —— 推力测试界面
 *
 * 显示：触摸交给 BSP 的 LVGL 适配层（MIPI-DSI + GT911 + LVGL 端口）
 *
 * 一个坑：适配层**只旋转画面，不旋转触摸坐标**
 * 面板原生 480x800，我们用 ROTATE_90 转成 800x480，触摸芯片仍报原生坐标
 * 所以必须用 esp_lv_adapter_set_touch_callbacks 的 custom_touch_read 自己做变换
 * 否则点哪都不对。
 */

#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_log.h"
#include "lvgl.h"
#include "esp_lcd_touch.h"
#include "esp_lv_adapter_input.h"

#include "bsp/esp-bsp.h"
#include "bsp/display.h"

#include "thrust_data.h"
#include "recorder.h"
#include "sd_storage.h"
#include "ui_thrust.h"
#include "ui_selftest.h"
#include "cpu_monitor.h"
#include "hw_probe.h"
#include "net_link.h"
#include "wifi_mgr.h"

static const char *TAG = "p4thrust";

/*
 * 诊断开关：串口回环自测 + 任务 CPU 统计
 * 自测在开机 3 秒后跑一次：走 UART 内部回环，自己发一行数据，看解析器能不能收到
 * 这样不接推力计也能验证「发 -> 收 -> 解析」整条链路。
 */
#define DIAG_SELFTEST 0
#define DIAG_CPU_STATS 0

/*
 * 推力计探测：开机 12 秒后发 's'（退出设置菜单），再发 '1'（START），看 6 秒内有没有数据
 * 探完发 '0' 让它回到停止状态，不留副作用。
 */
#define DIAG_METER_PROBE 0

/*
 * Set 写值测试：把读到的原值**原样写回**（936.23 -> 6936.23），
 * 验证「序号 + 值」这条写协议通不通，同时不动任何标定。
 */
#define DIAG_SET_TEST 0

/*
 * 硬件探测：I2C 全地址扫描（找充电 IC / 确认编解码器）、电池电压 + 提示
 * 已验证过，默认关掉；要看结果改成 1 重烧即可。
 */
#define DIAG_HW_TEST 0

/*
 * SD 卡写入测试：开机时把两行假数据塞进录制缓冲，走一遍「挂载 -> 建文件 -> 写 -> 保存 -> 关闭」的流程
 * 用来在不接推力计的情况下验证 Save 那条路。
 */
#define DIAG_SD_TEST 0

/* 面板原生尺寸（竖屏） */
#define PANEL_H 480
#define PANEL_V 800

/*
 * 触摸坐标：原生 (px,py) in 480x800  ->  横屏 (x,y) in 800x480
 * 实测校准结果（不是推的）：x = py，y = 479 - px
 * 之前用 x = 799 - py, y = px，结果整体转 180°。
 */
static esp_err_t touch_read_rotated(esp_lcd_touch_handle_t tp,
                                    esp_lcd_touch_point_data_t *points,
                                    uint8_t *count, uint8_t max_count,
                                    void *user_ctx)
{
    (void)user_ctx;

    esp_err_t err = esp_lcd_touch_read_data(tp);
    if (err != ESP_OK) return err;

    err = esp_lcd_touch_get_data(tp, points, count, max_count);
    if (err != ESP_OK) return err;

    static bool s_was = false;
    for (int i = 0; i < *count; i++) {
        uint16_t px = points[i].x;
        uint16_t py = points[i].y;
        points[i].x = py;
        points[i].y = (uint16_t)((PANEL_H - 1) - px);
        if (!s_was) {
            ESP_LOGI(TAG, "touch raw(%u,%u) -> (%u,%u)", px, py, points[i].x, points[i].y);
        }
    }
    s_was = (*count > 0);

    return ESP_OK;
}

/* CPU 统计：看各任务占了多少，把 "100% CPU" 变成可测的数字 */
static void diag_task(void *arg)
{
    (void)arg;
    static char buf[1024];

#if DIAG_SELFTEST
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_err_t e = thrust_data_selftest();
    ESP_LOGI(TAG, "selftest result: %s", esp_err_to_name(e));
#endif

#if DIAG_CPU_STATS
    vTaskDelay(pdMS_TO_TICKS(5000));
    buf[0] = '\0';
    vTaskGetRunTimeStats(buf);
    ESP_LOGI(TAG, "runtime stats:\n%s", buf);
#endif

    vTaskDelete(NULL);
}

/* 推力计探测：确认它能不能真的吐数据 */
static void meter_probe_task(void *arg)
{
    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(12000));

    ESP_LOGI(TAG, "probe: send 's' (leave settings menu if any)");
    thrust_meter_cmd('s');
    vTaskDelay(pdMS_TO_TICKS(800));

    ESP_LOGI(TAG, "probe: send '1' (START)");
    thrust_meter_cmd('1');

    uint32_t s0 = thrust_data_seq();
    vTaskDelay(pdMS_TO_TICKS(6000));

    uint32_t s1 = thrust_data_seq();
    const thrust_sample_t *s = thrust_data_latest();
    ESP_LOGI(TAG, "probe: samples %u -> %u", (unsigned)s0, (unsigned)s1);
    if (s && s1 != s0) {
        ESP_LOGI(TAG, "probe: latest t=%.2f T=%.2fN thr=%.0f%% P=%.1fW U=%.2fV I=%.2fA",
                 s->t, s->thrust, s->throttle, s->power, s->voltage, s->current);
    } else {
        ESP_LOGW(TAG, "probe: no samples in 6s");
    }

    ESP_LOGI(TAG, "probe: send '0' (STOP), leave idle");
    thrust_meter_cmd('0');

    vTaskDelete(NULL);
}

/* Set 写值测试：原值写回，检验写协议 */
static void set_write_test_task(void *arg)
{
    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(8000));

    thrust_data_set_verbose(true);

    ESP_LOGI(TAG, "test: enter settings ('4')");
    thrust_meter_cmd('4');
    vTaskDelay(pdMS_TO_TICKS(1000));

    ESP_LOGI(TAG, "test: select index '1'");
    thrust_meter_send("1");
    vTaskDelay(pdMS_TO_TICKS(800));

    ESP_LOGI(TAG, "test: write same value 6936.23");
    thrust_meter_send("6936.23");
    vTaskDelay(pdMS_TO_TICKS(1000));

    ESP_LOGI(TAG, "test: exit menu ('s')");
    thrust_meter_cmd('s');
    vTaskDelay(pdMS_TO_TICKS(800));

    thrust_data_set_verbose(false);

    float v = 0;
    bool seen = thrust_meter_var(0, &v);
    ESP_LOGI(TAG, "test: done, var1 %s = %.2f", seen ? "seen" : "not seen", v);

    vTaskDelete(NULL);
}

/* Wi-Fi 初始化可能要等 C6 的 SDIO 握手，别挡住界面启动，丢进后台任务 */
static void wifi_boot_task(void *arg)
{
    (void)arg;
    esp_err_t err = wifi_mgr_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi_mgr_init failed: %s", esp_err_to_name(err));
    } else {
        net_link_init();      /* Wi-Fi 栈起来之后才能开 TCP 服务 */
    }
    vTaskDelete(NULL);
}

/* 自检跑完后进主界面（在 LVGL 任务里被调用） */
static void selftest_done_cb(void)
{
    lv_display_t *disp = lv_display_get_default();
    int w = disp ? (int)lv_display_get_horizontal_resolution(disp) : 0;
    int h = disp ? (int)lv_display_get_vertical_resolution(disp) : 0;

    ui_thrust_create(lv_screen_active());
    ESP_LOGI(TAG, "thrust ui ready on %dx%d", w, h);
}

/* 开机后跑一次硬件探测 */
static void hw_probe_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(6000));
    hw_probe_run();
    vTaskDelete(NULL);
}

#if DIAG_SD_TEST
static void diag_sd_test(void)
{
    static const char fake[] =
        "Time= 0.001 Thrust= 1.234 Throttle= 50.0 Power= 12.30 Voltage= 11.80 Current= 0.05\r\n"
        "Time= 0.021 Thrust= 1.240 Throttle= 50.5 Power= 12.40 Voltage= 11.79 Current= 0.06\r\n";

    recorder_start();
    recorder_feed((const uint8_t *)fake, strlen(fake));
    recorder_stop();

    char name[32] = {0};
    int n = recorder_save(name, sizeof(name));
    ESP_LOGI(TAG, "DIAG sd: %d bytes -> %s", n, name);
}
#endif

void app_main(void)
{
    ESP_LOGI(TAG, "starting ...");
    bsp_display_cfg_t cfg = {
        .lv_adapter_cfg  = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
        .rotation        = ESP_LV_ADAPTER_ROTATE_90,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL,
        .touch_flags = {
            .swap_xy  = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    bsp_display_start_with_config(&cfg);
    bsp_display_backlight_on();

    /* 推力计串口 + 解析 */
    esp_err_t err = thrust_data_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "thrust_data_init failed: %s", esp_err_to_name(err));
    }

    /* SD 卡 + USB U 盘（Save 按钮要用；插 OTG 口 PC 就能看到盘符） */
    err = sd_storage_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sd_storage_init failed: %s (Save will not work)", esp_err_to_name(err));
    }

    /* 接管触摸坐标变换 */
    bsp_display_lock(-1);
    lv_indev_t *indev = NULL;
    for (lv_indev_t *i = lv_indev_get_next(NULL); i != NULL; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) {
            indev = i;
            break;
        }
    }
    bsp_display_unlock();

    if (indev) {
        static const esp_lv_adapter_touch_callbacks_t cbs = {
            .custom_touch_read = touch_read_rotated,
            .user_ctx = NULL,
        };
        err = esp_lv_adapter_set_touch_callbacks(indev, &cbs);
        ESP_LOGI(TAG, "touch transform installed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGW(TAG, "pointer indev not found, touch will not work");
    }

    /* 自带的 perf monitor 数据是假的（见 cpu_monitor.c 文件头），换成自己算的 */
    bsp_display_lock(-1);
    cpu_monitor_init();
    bsp_display_unlock();

    /* Wi-Fi 握手要几秒，先让它跑起来；自检页里只是看一眼它的状态 */
    xTaskCreate(wifi_boot_task, "wifi_boot", 8192, NULL, 2, NULL);

    /* 先上自检页，跑完再进主界面 */
    bsp_display_lock(-1);
    ui_selftest_start(lv_screen_active(), selftest_done_cb);
    bsp_display_unlock();

    ESP_LOGI(TAG, "self test page shown");

    xTaskCreate(diag_task, "diag", 4096, NULL, 1, NULL);

#if DIAG_METER_PROBE
    xTaskCreate(meter_probe_task, "probe", 4096, NULL, 1, NULL);
#endif

#if DIAG_SET_TEST
    xTaskCreate(set_write_test_task, "settest", 4096, NULL, 1, NULL);
#endif

#if DIAG_HW_TEST
    xTaskCreate(hw_probe_task, "hwprobe", 8192, NULL, 1, NULL);
#endif
}
