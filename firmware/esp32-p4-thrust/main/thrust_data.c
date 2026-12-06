/*
 * 推力数据层（ESP32-P4 版）
 *
 * 数据来源：
 *   1) 排座 UART（7 号=GPIO37 RX，9 号=GPIO38 TX）—— 接推力计，双向：
 *        收：Time=1.234 Thrust=12.53 Throttle=45.0 Power=120.3 Voltage=11.8 Current=10.2
 *        发：'1'=Start '0'=Stop '2'=Reset '3'=Tare '4'=Settings
 *   2) USB-Serial/JTAG 的 stdin —— 同一套协议，方便从电脑灌测试数据
 *
 * 会顺带抓取推力计设置菜单回显的 5 个变量（"1. AD7190 Sensitivity: 6936.23"）。
 *
 * 行尾 '\r' 和 '\n' 都当结束：实测推力计只发 \r，只认 \n 会一行都解不出来。
 * 发给推力计时只发 '\r'：它用 readStringUntil('\r')，多发一个 \n 会留下空行
 * （表现为 "Value empty. Try again:"）。
 */

#include "thrust_data.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "net_link.h"
#include "recorder.h"

static const char *TAG = "thrust";

static thrust_sample_t   s_latest;
static volatile uint32_t s_seq = 0;
static volatile int64_t  s_last_us = 0;
static volatile bool     s_demo = false;
static volatile bool     s_paused = false;

static volatile uint32_t s_rx_bytes = 0;
static volatile uint32_t s_rx_lines = 0;

static char          s_bad_line[64];
static volatile bool s_bad_pending = false;

static float s_var[5];
static bool  s_var_ok[5];

/* ---------------- 解析 ---------------- */

static bool find_value(const char *line, const char *key, float *out)
{
    size_t klen = strlen(key);
    const char *p = line;

    while ((p = strchr(p, '=')) != NULL) {
        const char *start = p;
        while (start > line && (isalnum((unsigned char)start[-1]) || start[-1] == '_')) {
            start--;
        }
        size_t nlen = (size_t)(p - start);
        if (nlen == klen) {
            bool eq = true;
            for (size_t i = 0; i < klen; i++) {
                if (tolower((unsigned char)start[i]) != tolower((unsigned char)key[i])) {
                    eq = false;
                    break;
                }
            }
            if (eq) {
                char *end = NULL;
                float v = strtof(p + 1, &end);
                if (end == p + 1) return false;
                *out = v;
                return true;
            }
        }
        p++;
    }
    return false;
}

static bool parse_line(const char *line, thrust_sample_t *out)
{
    if (!line) return false;

    thrust_sample_t s = {0};
    bool any = false;

    if (!find_value(line, "Time", &s.t)) {
        find_value(line, "t", &s.t);
    }
    any |= find_value(line, "Thrust", &s.thrust);
    any |= find_value(line, "Throttle", &s.throttle);
    any |= find_value(line, "Power", &s.power);
    any |= find_value(line, "Voltage", &s.voltage);
    any |= find_value(line, "Current", &s.current);

    if (!any) return false;
    *out = s;
    return true;
}

/* 调试：打开后每条解析不了的行都立刻打印（默认关） */
static volatile bool s_verbose_bad = false;

void thrust_data_set_verbose(bool on)
{
    s_verbose_bad = on;
    ESP_LOGI(TAG, "verbose %s", on ? "ON" : "OFF");
}

static bool try_parse_var(const char *line)
{
    if (line[0] < '1' || line[0] > '5' || line[1] != '.') return false;
    const char *colon = strrchr(line, ':');
    if (!colon) return false;

    char *end = NULL;
    float v = strtof(colon + 1, &end);
    if (end == colon + 1) return false;

    int i = line[0] - '1';
    s_var[i] = v;
    s_var_ok[i] = true;
    ESP_LOGI(TAG, "meter var %d = %g", i + 1, v);
    return true;
}

/* 最近样本的环形缓冲：给 UI 按真实速率取点用。
 * 以前只保留"最新一条"，UI 每 100ms 只能取一次，50Hz 的数据被抽成 10Hz。
 */
#define HIST_SIZE 256

static thrust_sample_t s_hist[HIST_SIZE];
static volatile uint32_t s_hist_w = 0;      /* 单调递增的写计数 */
static portMUX_TYPE s_hist_mux = portMUX_INITIALIZER_UNLOCKED;

static void hist_push(const thrust_sample_t *s)
{
    portENTER_CRITICAL(&s_hist_mux);
    s_hist[s_hist_w % HIST_SIZE] = *s;
    s_hist_w++;
    portEXIT_CRITICAL(&s_hist_mux);
}

static void publish(const thrust_sample_t *s)
{
    if (s_demo) {
        s_demo = false;
        ESP_LOGI(TAG, "real data arrived, demo auto-off");
    }

    s_last_us = esp_timer_get_time();   /* 暂停也照样算在线 */
    if (s_paused) return;

    s_latest = *s;
    s_seq++;
    hist_push(s);
}

/* ---------------- 行缓冲 ---------------- */

typedef struct {
    char   buf[192];
    size_t n;
} line_acc_t;

static bool line_acc_feed(line_acc_t *a, uint8_t c, thrust_sample_t *out)
{
    if (c == '\r' || c == '\n') {
        if (a->n == 0) return false;
        a->buf[a->n] = '\0';
        a->n = 0;
        s_rx_lines++;

        if (parse_line(a->buf, out)) return true;

        if (try_parse_var(a->buf)) {
            s_bad_pending = false;
            return false;
        }

        /*
         * 保险：认出是本机日志（"I (123) ..." / "W (123) ..."）就丢掉。
         * P4 的 UART0 控制台默认就在 GPIO37/38 上，如果哪天又不小心把 RX
         * 接到控制台脚，会把日志读回来、再打日志、再读回来，越滚越长。
         */
        if ((a->buf[0] == 'I' || a->buf[0] == 'W' || a->buf[0] == 'E' || a->buf[0] == 'D')
            && a->buf[1] == ' ' && a->buf[2] == '(') {
            return false;
        }

        size_t k = 0;
        for (; k < sizeof(s_bad_line) - 1 && a->buf[k]; k++) {
            char ch = a->buf[k];
            s_bad_line[k] = (ch >= 0x20 && ch <= 0x7E) ? ch : '.';
        }
        s_bad_line[k] = '\0';
        s_bad_pending = true;

        if (s_verbose_bad) {
            ESP_LOGI(TAG, "rx: \"%s\"", s_bad_line);
        }
        return false;
    }

    if (a->n < sizeof(a->buf) - 1) {
        a->buf[a->n++] = (char)c;
    } else {
        a->n = 0;
    }
    return false;
}

/* ---------------- 来源 1：控制台 stdin ----------------
 *
 * P4 上**不能**开这一路：控制台是 UART0（CH343），RX 会把本机 TX 的日志
 * 听回来，于是自己的日志被当成数据行解析 → 再打印警告 → 再被读回来，
 * 形成自激循环（实测日志里 "unparsed line" 越来越长）。
 * S3 那块板用 USB-Serial/JTAG 做控制台，没有这个回环，才需要 stdin 那路。
 * 需要从电脑灌测试数据时，直接接排座的 UART 即可。
 */

/* ---------------- 来源 2：排座 UART（双向） ---------------- */

#define METER_UART      UART_NUM_1
#define METER_TX_GPIO   22      /* 排座 17 号 -> 推力计 RX */
#define METER_RX_GPIO   21      /* 排座 15 号 <- 推力计 TX */
#define METER_BAUD      115200

static volatile bool s_meter_ready = false;

static void meter_uart_task(void *arg)
{
    (void)arg;

    uart_config_t cfg = {
        .baud_rate  = METER_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    if (uart_driver_install(METER_UART, 4096, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGE(TAG, "uart driver install failed");
        vTaskDelete(NULL);
        return;
    }
    uart_param_config(METER_UART, &cfg);
    uart_set_pin(METER_UART, METER_TX_GPIO, METER_RX_GPIO,
                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);

    s_meter_ready = true;
    ESP_LOGI(TAG, "meter uart ready (UART%d TX=GPIO%d RX=GPIO%d, %d 8N1)",
             METER_UART, METER_TX_GPIO, METER_RX_GPIO, METER_BAUD);

    line_acc_t acc = {0};
    uint8_t buf[256];
    bool announced = false;

    while (1) {
        int n = uart_read_bytes(METER_UART, buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (n <= 0) continue;
        s_rx_bytes += (uint32_t)n;
        recorder_feed(buf, (size_t)n);   /* 原始字节录一份，Save 时写 SD 卡 */
        for (int i = 0; i < n; i++) {
            thrust_sample_t s;
            if (line_acc_feed(&acc, buf[i], &s)) {
                if (!announced) {
                    announced = true;
                    ESP_LOGI(TAG, "first parsed line on GPIO%d", METER_RX_GPIO);
                }
                publish(&s);
            }
        }
    }
}

bool thrust_meter_ready(void) { return s_meter_ready; }

esp_err_t thrust_meter_send(const char *text)
{
    if (!text) return ESP_ERR_INVALID_ARG;

    /*
     * 只要 SSID 合格就走 Wi-Fi 发命令（不要求已经收到过数据）。
     * 反过来做会死锁：发送端要收到 START 才开始发数据，
     * 而 P4 要收到数据才肯发 START。
     */
    if (net_link_available()) {
        char buf[72];
        int n = snprintf(buf, sizeof(buf), "%s\r", text);
        if (n > 0 && net_link_send(buf) == n) {
            ESP_LOGI(TAG, "sent via wifi: \"%s\"", text);
            return ESP_OK;
        }
        ESP_LOGW(TAG, "wifi send failed, falling back to uart");
    }

    if (!s_meter_ready) {
        ESP_LOGW(TAG, "meter uart not ready, dropped: \"%s\"", text);
        return ESP_ERR_INVALID_STATE;
    }

    uart_write_bytes(METER_UART, text, strlen(text));
    uart_write_bytes(METER_UART, "\r", 1);   /* 只发 \r，见文件头注释 */
    ESP_LOGI(TAG, "sent: \"%s\"", text);
    return ESP_OK;
}

esp_err_t thrust_meter_cmd(char cmd)
{
    char buf[2] = { cmd, '\0' };
    return thrust_meter_send(buf);
}

/*
 * 原样发送，**不追加任何终止符**。
 *
 * 上位机 HTML 的油门模块发的是 `T=45.0\n`（LF 结尾、20 Hz），
 * 和单字符命令的 `\r` 习惯不同，所以单独开一个口子。
 */
esp_err_t thrust_meter_send_raw(const char *text)
{
    if (!text) return ESP_ERR_INVALID_ARG;

    size_t len = strlen(text);

    if (net_link_available()) {
        if (net_link_send(text) == (int)len) {
            ESP_LOGD(TAG, "raw via wifi: %u B", (unsigned)len);
            return ESP_OK;
        }
        ESP_LOGW(TAG, "wifi raw send failed, falling back to uart");
    }

    if (!s_meter_ready) return ESP_ERR_INVALID_STATE;

    uart_write_bytes(METER_UART, text, len);
    ESP_LOGD(TAG, "raw sent: %u B", (unsigned)len);   /* 20 Hz 别用 LOGI，会刷屏 */
    return ESP_OK;
}

/*
 * 串口回环自测：不接推力计也能验证「发 → 收 → 解析」整条链路。
 * 开 UART 内部回环，自己发一行标准数据，看解析器有没有收到。
 * 自测完立刻关回环，不影响后续真实接线。
 */
esp_err_t thrust_data_selftest(void)
{
    if (!s_meter_ready) return ESP_ERR_INVALID_STATE;

    uint32_t seq_before = s_seq;

    uart_set_loop_back(METER_UART, true);
    vTaskDelay(pdMS_TO_TICKS(30));

    thrust_meter_send("Time=1.00 Thrust=3.50 Throttle=50.0 Power=28.0 Voltage=11.9 Current=2.35");

    vTaskDelay(pdMS_TO_TICKS(300));       /* 等 RX 任务解析 */
    uart_set_loop_back(METER_UART, false);

    bool ok = (s_seq != seq_before) && (fabsf(s_latest.thrust - 3.50f) < 0.05f);
    ESP_LOGI(TAG, "uart loopback self-test: %s (seq %u -> %u, thrust=%.2f)",
             ok ? "PASS" : "FAIL", (unsigned)seq_before, (unsigned)s_seq, s_latest.thrust);

    /* 自测产生的样本清掉，别污染真实曲线 */
    thrust_data_clear();
    return ok ? ESP_OK : ESP_FAIL;
}

/* ---------------- 演示数据 ---------------- */

static void demo_task(void *arg)
{
    (void)arg;
    float t = 0.0f;
    srand(12345);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (!s_demo) continue;

        t += 0.05f;
        float phase = fmodf(t, 12.0f);
        float throttle = (phase < 8.0f) ? (phase / 8.0f * 100.0f)
                                      : ((12.0f - phase) / 4.0f * 100.0f);

        float thrust = 0.0018f * throttle * throttle;
        thrust += ((float)(rand() % 100) / 100.0f - 0.5f) * (0.15f + thrust * 0.02f);
        if (thrust < 0) thrust = 0;

        float power = thrust * 8.0f + (throttle > 1.0f ? 5.0f : 0.0f);
        float voltage = 11.9f - power / 900.0f;
        float current = (voltage > 0.5f) ? power / voltage : 0.0f;

        thrust_sample_t s = {
            .t = t, .thrust = thrust, .power = power, .throttle = throttle,
            .voltage = voltage, .current = current,
        };
        s_latest = s;
        s_last_us = esp_timer_get_time();
        s_seq++;
    }
}

/* ---------------- 诊断 ---------------- */

static void log_task(void *arg)
{
    (void)arg;
    uint32_t last_seq = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(2000));

        uint32_t seq = s_seq;
        uint32_t bytes = s_rx_bytes;

        if (seq != last_seq && seq != 0) {
            last_seq = seq;
            ESP_LOGI(TAG, "t=%.2f T=%.2fN thr=%.0f%% P=%.1fW U=%.2fV I=%.2fA%s",
                     s_latest.t, s_latest.thrust, s_latest.throttle, s_latest.power,
                     s_latest.voltage, s_latest.current, s_demo ? " [demo]" : "");
            s_bad_pending = false;
        } else if (s_bad_pending) {
            s_bad_pending = false;
            ESP_LOGW(TAG, "unparsed line (%u B total): \"%s\"",
                     (unsigned)bytes, s_bad_line);
        }
    }
}

/* ---------------- 对外 ---------------- */

esp_err_t thrust_data_init(void)
{
    memset(&s_latest, 0, sizeof(s_latest));

    BaseType_t ok = xTaskCreate(meter_uart_task, "meter_uart", 4 * 1024, NULL, 3, NULL);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;

    ok = xTaskCreate(demo_task, "thrust_demo", 3 * 1024, NULL, 2, NULL);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;

    ok = xTaskCreate(log_task, "thrust_log", 3 * 1024, NULL, 2, NULL);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;

    return ESP_OK;
}

const thrust_sample_t *thrust_data_latest(void)
{
    return (s_seq == 0) ? NULL : &s_latest;
}

uint32_t thrust_data_seq(void) { return s_seq; }

bool thrust_data_is_live(void)
{
    if (s_last_us == 0) return false;
    return (esp_timer_get_time() - s_last_us) < 2000000;
}

void thrust_data_clear(void)
{
    memset(&s_latest, 0, sizeof(s_latest));
    s_seq = 0;
    s_last_us = 0;
}

void thrust_demo_set(bool on)
{
    s_demo = on;
    if (on) ESP_LOGI(TAG, "demo ON");
    else    ESP_LOGI(TAG, "demo OFF");
}

bool thrust_demo_get(void) { return s_demo; }

void thrust_data_pause(bool paused)
{
    s_paused = paused;
    if (paused) ESP_LOGI(TAG, "chart paused");
    else        ESP_LOGI(TAG, "chart resumed");
}

bool thrust_data_paused(void) { return s_paused; }

bool thrust_meter_var(int idx, float *out)
{
    if (idx < 0 || idx >= 5 || !s_var_ok[idx]) return false;
    if (out) *out = s_var[idx];
    return true;
}

uint32_t thrust_data_rx_bytes(void) { return s_rx_bytes; }
uint32_t thrust_data_rx_lines(void) { return s_rx_lines; }

/*
 * 取出自上次调用以来的新样本（最多 max 个），返回实际取到的个数。
 * 只有 UI 一个消费者，生产者可能有俩（UART 任务 / 网络任务），所以写入走临界区。
 */
int thrust_data_drain(thrust_sample_t *out, int max)
{
    if (!out || max <= 0) return 0;

    static bool     inited = false;
    static uint32_t rd = 0;
    int n = 0;

    portENTER_CRITICAL(&s_hist_mux);
    uint32_t w = s_hist_w;

    if (!inited) {          /* 首次调用不要吐出上电前的旧数据 */
        rd = w;
        inited = true;
    }
    if (w - rd > HIST_SIZE) {
        rd = w - HIST_SIZE;  /* 追不上就丢掉最旧的，别一次补几百个点 */
    }
    while (rd != w && n < max) {
        out[n++] = s_hist[rd % HIST_SIZE];
        rd++;
    }
    portEXIT_CRITICAL(&s_hist_mux);

    return n;
}

/*
 * 网络喂进来的字节，走和 UART 完全一样的解析路径。
 * 只有 net_link 的收数任务会调它，所以行缓冲用静态局部变量就够了。
 */
void thrust_data_feed_net(const uint8_t *data, size_t len)
{
    static line_acc_t acc;

    if (!data || !len) return;

    recorder_feed(data, len);   /* 无线来的字节同样录一份 */

    for (size_t i = 0; i < len; i++) {
        thrust_sample_t s;
        if (line_acc_feed(&acc, data[i], &s)) {
            publish(&s);
        }
    }
    s_rx_bytes += (uint32_t)len;
}
