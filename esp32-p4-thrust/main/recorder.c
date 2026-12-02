/*
 * 原始数据录制
 *
 * 用途：把上一次 START~STOP 之间从推力计收到的**原始文本**存成 .txt，
 * 用户按一下 Save 就写进 SD 卡。
 *
 * 设计取舍：
 *   - 存的是**原始字节**，不是解析后的结构体。好处是 PC 上用记事本就能看，
 *     而且解析器以后改了也不影响历史数据。
 *   - 缓冲放 PSRAM（2 MB，约 8 分钟的 50Hz 数据），因为 SD 卡写一次要几十毫秒，
 *     边收边写会卡住采样路径。
 *   - 溢出时截断并置位，保存时能看出来数据不完整。
 */

#include "recorder.h"

#include <stdio.h>
#include <string.h>

#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "sd_storage.h"

static const char *TAG = "recorder";

#define REC_MAX_BYTES (2 * 1024 * 1024)

static uint8_t *s_buf;
static size_t   s_len;
static bool     s_active;
static bool     s_overflow;

void recorder_start(void)
{
    s_len = 0;
    s_overflow = false;
    s_active = true;
    ESP_LOGI(TAG, "recording started");
}

void recorder_stop(void)
{
    if (!s_active) return;
    s_active = false;
    ESP_LOGI(TAG, "recording stopped, %u bytes%s",
             (unsigned)s_len, s_overflow ? " (TRUNCATED)" : "");
}

bool recorder_active(void) { return s_active; }

size_t recorder_size(void) { return s_len; }

/* ---------------- 自动保存开关（NVS 持久化） ---------------- */

#define NVS_NS  "cfg"
#define NVS_KEY "autosave"

static bool s_autosave;
static bool s_autosave_loaded;

static void autosave_load(void)
{
    nvs_handle_t h;
    uint8_t v = 0;

    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        s_autosave = false;      /* NVS 还没初始化：先用默认值，下次再试 */
        return;
    }
    if (nvs_get_u8(h, NVS_KEY, &v) == ESP_OK) {
        s_autosave = (v != 0);
    }
    nvs_close(h);
    s_autosave_loaded = true;
    ESP_LOGI(TAG, "autosave = %d (from NVS)", (int)s_autosave);
}

void recorder_set_autosave(bool on)
{
    s_autosave = on;
    s_autosave_loaded = true;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY, on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
        ESP_LOGI(TAG, "autosave = %d (saved)", (int)on);
    } else {
        ESP_LOGW(TAG, "autosave = %d (not persisted, NVS unavailable)", (int)on);
    }
}

bool recorder_autosave(void)
{
    if (!s_autosave_loaded) autosave_load();
    return s_autosave;
}

void recorder_feed(const uint8_t *data, size_t len)
{
    if (!s_active || !data || !len) return;

    if (!s_buf) {
        /* 第一次录才申请，不占用平时内存 */
        s_buf = heap_caps_malloc(REC_MAX_BYTES, MALLOC_CAP_SPIRAM);
        if (!s_buf) {
            ESP_LOGE(TAG, "no PSRAM for recording buffer");
            s_active = false;
            return;
        }
        ESP_LOGI(TAG, "recording buffer: %d KB in PSRAM", REC_MAX_BYTES / 1024);
    }

    if (s_len + len > REC_MAX_BYTES) {
        s_overflow = true;
        len = REC_MAX_BYTES - s_len;
        if (!len) return;
    }

    memcpy(s_buf + s_len, data, len);
    s_len += len;
}

int recorder_save(char *out_name, size_t nlen)
{
    if (!s_len) return -1;

    /* FAT 由 TinyUSB MSC 托管，这里不能再自己 mount，只检查状态 */
    if (!sd_storage_ready()) return -2;

    esp_err_t se = sd_storage_ensure_app();
    if (se == ESP_ERR_INVALID_STATE) return -4;   /* PC 正把卡当 U 盘用 */
    if (se != ESP_OK) return -2;

    /* 找一个没被占用的序号 */
    char path[80];
    int idx = 1;
    for (; idx <= 999; idx++) {
        snprintf(path, sizeof(path), "%s/dyno_%03d.txt", BSP_SD_MOUNT_POINT, idx);
        FILE *f = fopen(path, "rb");
        if (!f) break;
        fclose(f);
    }

    snprintf(path, sizeof(path), "%s/dyno_%03d.txt", BSP_SD_MOUNT_POINT, idx);

    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGE(TAG, "cannot create %s", path);
        return -3;
    }

    size_t w = fwrite(s_buf, 1, s_len, f);
    fclose(f);

    if (out_name && nlen) {
        snprintf(out_name, nlen, "dyno_%03d.txt", idx);
    }

    ESP_LOGI(TAG, "saved %u/%u bytes -> %s%s",
             (unsigned)w, (unsigned)s_len, path, s_overflow ? " (truncated)" : "");
    return (int)w;
}
