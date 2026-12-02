/*
 * 硬件探测（诊断用）
 *
 * 这块板子上有意想不到的外设时，先别猜原理图，直接问硬件：
 *   1) I2C 总线全地址扫描 —— 触摸 GT911(0x5D) 和音频编解码 ES8311(0x18) 都挂在上面，
 *      如果还有充电管理 IC（BQ25896 之类）也会在这里出现
 *   2) 让喇叭响一声 —— 走 BSP 的 ES8311 codec + I2S，验证音频链路
 *
 * 结果只打到日志，不建界面。
 */

#include "hw_probe.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_codec_dev.h"
#include "esp_log.h"

#include "bsp/esp-bsp.h"

static const char *TAG = "hw_probe";

/* ---------------- I2C 扫描 ---------------- */

static void i2c_scan(void)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) {
        ESP_LOGE(TAG, "no i2c bus");
        return;
    }

    ESP_LOGI(TAG, "I2C scan:");
    int found = 0;
    for (int a = 0x08; a < 0x78; a++) {
        if (i2c_master_probe(bus, a, 30) == ESP_OK) {
            const char *guess = "";
            switch (a) {
            case 0x18: guess = "  <- ES8311 codec"; break;
            case 0x19: guess = "  <- ES8311 (alt)"; break;
            case 0x40: guess = "  <- ES7210 mic ADC"; break;
            case 0x5D: guess = "  <- GT911 touch"; break;
            case 0x5C: guess = "  <- GT911 (alt)"; break;
            case 0x14: guess = "  <- GT911 (backup)"; break;
            case 0x6B: guess = "  <- BQ2589x charger?"; break;
            case 0x6A: guess = "  <- BQ2589x charger?"; break;
            case 0x34: guess = "  <- AXP PMU?"; break;
            case 0x68: guess = "  <- RTC DS3231?"; break;
            case 0x51: guess = "  <- RTC PCF85063?"; break;
            default: break;
            }
            ESP_LOGI(TAG, "  0x%02X %s", a, guess);
            found++;
        }
    }
    ESP_LOGI(TAG, "I2C scan done, %d device(s)", found);
}

/* ---------------- 喇叭 ---------------- */

#define TONE_SR   22050          /* 跟 bsp_audio_init 的默认采样率一致 */
#define CHUNK     256

static esp_codec_dev_handle_t s_spk;
static int s_vol = 70;

static bool audio_open(void)
{
    if (s_spk) return true;

    esp_err_t err = bsp_audio_init(NULL);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "bsp_audio_init: %s", esp_err_to_name(err));
        return false;
    }

    s_spk = bsp_audio_codec_speaker_init();
    if (!s_spk) {
        ESP_LOGE(TAG, "speaker init failed");
        return false;
    }

    esp_codec_dev_sample_info_t fs = {
        .sample_rate     = TONE_SR,
        .channel         = 1,
        .bits_per_sample = 16,
    };
    if (esp_codec_dev_open(s_spk, &fs) != ESP_OK) {
        ESP_LOGE(TAG, "codec open failed");
        s_spk = NULL;
        return false;
    }

    esp_codec_dev_set_out_vol(s_spk, s_vol);
    return true;
}

void hw_audio_set_volume(int vol)
{
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;

    s_vol = vol;

    /* 第一次调音量会打开 codec（约 200ms），之后就是纯寄存器写入 */
    if (audio_open()) {
        esp_codec_dev_set_out_vol(s_spk, vol);
        ESP_LOGI(TAG, "volume = %d", vol);
    }
}

int hw_audio_volume(void) { return s_vol; }

bool hw_audio_probe(void) { return audio_open(); }

/* freq=0 表示静音 */
static void play_tone(int freq, int ms)
{
    if (!s_spk || ms <= 0) return;

    const int total = TONE_SR * ms / 1000;
    const int fade  = TONE_SR * 4 / 1000;    /* 4ms，短音也要防爆音 */
    int16_t buf[CHUNK];

    for (int written = 0; written < total; written += CHUNK) {
        int n = (total - written) < CHUNK ? (total - written) : CHUNK;

        for (int i = 0; i < n; i++) {
            int idx = written + i;
            if (freq <= 0) { buf[i] = 0; continue; }

            float t = (float)idx / TONE_SR;
            float amp = 9000.0f * sinf(2.0f * (float)M_PI * freq * t);

            int env = idx < fade ? idx : (total - 1 - idx);
            if (env < fade) amp *= (float)env / (float)fade;

            buf[i] = (int16_t)amp;
        }

        esp_codec_dev_write(s_spk, buf, n * sizeof(int16_t));
    }
}

void hw_beep_focus(void)
{
    if (!audio_open()) return;

    /*
     * 用静音把两头垫住，否则听起来是"被截断"的：
     *   开头 —— codec 刚开，DAC/功放还在建立，第一个音的头会被吃掉；
     *   结尾 —— 写完就 close，I2S DMA 里剩的还没放出来。
     */
    play_tone(0,    120);    /* 预热 */
    play_tone(2800, 70);     /* 第一声 */
    play_tone(0,    60);     /* 间隔 */
    play_tone(3100, 90);     /* 第二声，略高略长 */
    play_tone(0,    150);    /* 收尾，别让 close 截断 */

    /* 不再 close：codec 常驻，音量滑杆调整才不会有 200ms 的开销 */
    ESP_LOGI(TAG, "focus beep done");
}

/* ---------------- 电池电压（GPIO20 ADC，分压假设 1/3） ----------------
 *
 * 线索来自社区：这块板的电池检测走 BAT_ADC = GPIO20，外部分压比 3:1。
 * GPIO20 不在 40PIN 排座上，属于板内走线，所以先读一下验证假设是否成立。
 */

#define BAT_ADC_GPIO   20

/*
 * 分压比：3:1。
 * 2026-11-29 标定：万用表量电池端 3.859 V（插 USB 边充边测），
 * 同时 ADC **校准后**引脚电压 1.295 V → 比值 2.98 ≈ 3.0。
 *
 * 中间踩过一次：先按未校准公式 raw×3.3/4095 算，引脚只有 1.024 V（差 26%），
 * 于是反推出一个 3.77 的"分压比"去凑 —— 那是在拿分压比补 ADC 的误差。
 * 校准一开，3.0 就对了。**换板子要重新标，但先确认 ADC 校准开了没有。**
 */
#define BAT_DIVIDER    3.0f

static adc_oneshot_unit_handle_t s_adc;
static adc_channel_t             s_ch;
static adc_cali_handle_t         s_cali;
static bool                      s_adc_ok;

static bool bat_adc_init(void)
{
    if (s_adc_ok) return true;

    adc_unit_t unit;
    esp_err_t err = adc_oneshot_io_to_channel(BAT_ADC_GPIO, &unit, &s_ch);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GPIO%d 不是 ADC 引脚: %s", BAT_ADC_GPIO, esp_err_to_name(err));
        return false;
    }

    adc_oneshot_unit_init_cfg_t ic = { .unit_id = unit };
    if (adc_oneshot_new_unit(&ic, &s_adc) != ESP_OK) {
        ESP_LOGE(TAG, "adc unit init failed");
        return false;
    }

    adc_oneshot_chan_cfg_t cc = {
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_oneshot_config_channel(s_adc, s_ch, &cc) != ESP_OK) {
        ESP_LOGE(TAG, "adc chan cfg failed");
        return false;
    }

    /* 曲线拟合校准（P4 用的是 curve fitting，不是 line fitting） */
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id  = unit,
        .chan     = s_ch,
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) != ESP_OK) {
        ESP_LOGW(TAG, "adc cali init failed, 用未校准换算");
        s_cali = NULL;
    }

    s_adc_ok = true;
    return true;
}

/* 读一次引脚电压（V） */
static float bat_pin_voltage(void)
{
    int raw = 0;
    if (adc_oneshot_read(s_adc, s_ch, &raw) != ESP_OK) return -1;

    if (s_cali) {
        int mv = 0;
        if (adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
            return mv / 1000.0f;
        }
    }
    return (float)raw * 3.3f / 4095.0f;
}

float hw_bat_voltage(void)
{
    if (!bat_adc_init()) return -1;

    /* 取 8 次平均 */
    float sum = 0;
    int ok = 0;
    for (int i = 0; i < 8; i++) {
        float v = bat_pin_voltage();
        if (v >= 0) { sum += v; ok++; }
    }
    if (!ok) return -1;

    return (sum / ok) * BAT_DIVIDER;
}

static void battery_probe(void)
{
    if (!bat_adc_init()) return;

    float vpin = 0;
    int ok = 0;
    for (int i = 0; i < 8; i++) {
        float v = bat_pin_voltage();
        if (v >= 0) { vpin += v; ok++; }
    }
    if (!ok) return;

    vpin /= ok;
    ESP_LOGI(TAG, "BAT_ADC GPIO%d: pin=%.3fV  bat=%.2fV (cali=%s, divider=%.2f)",
             BAT_ADC_GPIO, (double)vpin, (double)(vpin * BAT_DIVIDER),
             s_cali ? "yes" : "no", (double)BAT_DIVIDER);
}

void hw_probe_run(void)
{
    ESP_LOGI(TAG, "--- hardware probe start ---");
    i2c_scan();
    battery_probe();
    hw_beep_focus();
    ESP_LOGI(TAG, "--- hardware probe end ---");
}
