/*
 * Wi-Fi 管理：STA 模式、扫描、连接、状态
 *
 * P4 上没有 Wi-Fi 射频，全部请求经 esp_wifi_remote 转发给板载 ESP32-C6（SDIO）。
 * 对上层来说 API 和普通 ESP32 完全一致。
 */

#include "wifi_mgr.h"

#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "wifi_mgr";

static bool s_inited = false;
static volatile wifi_mgr_state_t s_state = WIFI_MGR_IDLE;
static char s_ip[16];
static char s_ssid[33];

/* 待保存的凭据：收到 IP 才认为这组是好的 */
static char s_pend_ssid[33];
static char s_pend_pass[65];

#define NVS_NS      "wificfg"
#define NVS_KEY_SSID "ssid"
#define NVS_KEY_PASS "pass"

static void creds_save(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;

    nvs_set_str(h, NVS_KEY_SSID, ssid ? ssid : "");
    nvs_set_str(h, NVS_KEY_PASS, pass ? pass : "");
    nvs_commit(h);
    nvs_close(h);

    ESP_LOGI(TAG, "credentials saved");
}

static bool creds_load(char *ssid, size_t n, char *pass, size_t p)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;

    size_t sn = n, pn = p;
    bool ok = (nvs_get_str(h, NVS_KEY_SSID, ssid, &sn) == ESP_OK) && ssid[0];
    if (ok) {
        nvs_get_str(h, NVS_KEY_PASS, pass, &pn);
    }
    nvs_close(h);
    return ok;
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *ev = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "disconnected, reason=%d", ev ? ev->reason : -1);
        s_ip[0] = '\0';
        s_state = (s_state == WIFI_MGR_CONNECTING) ? WIFI_MGR_FAILED : WIFI_MGR_IDLE;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_state = WIFI_MGR_CONNECTED;
        ESP_LOGI(TAG, "got ip: %s", s_ip);

        /* 连上了才把凭据存下来，下次开机自动连 */
        if (s_pend_ssid[0]) creds_save(s_pend_ssid, s_pend_pass);
    }
}

bool wifi_mgr_ready(void) { return s_inited; }

/* 想要连的网络（自动连接/重试用） */
static char s_want_ssid[33];
static char s_want_pass[65];
static volatile bool s_want_valid;

#define RETRY_PERIOD_MS 10000

/* 连不上就每 10 秒重试一次：台架热点可能比 P4 后开机 */
static void retry_task(void *arg)
{
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(RETRY_PERIOD_MS));

        if (!s_want_valid) continue;
        if (s_state == WIFI_MGR_CONNECTED) continue;

        /*
         * 正在连接时绝对不能再来一次 —— connect 会打断进行中的握手，
         * 表现出来就是每 10 秒断一次（reason=6/8）的抖动。
         */
        if (s_state == WIFI_MGR_CONNECTING) continue;

        ESP_LOGI(TAG, "retry connecting to \"%s\"", s_want_ssid);
        wifi_mgr_connect(s_want_ssid, s_want_pass);
    }
}

esp_err_t wifi_mgr_init(void)
{
    if (s_inited) return ESP_OK;

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "nvs init failed");

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init failed");

    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop: %s", esp_err_to_name(e));
        return e;
    }
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init failed");

    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                            event_handler, NULL, NULL),
                        TAG, "register wifi event");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                            event_handler, NULL, NULL),
                        TAG, "register ip event");

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode failed");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start failed");

    s_inited = true;
    ESP_LOGI(TAG, "wifi sta started (remote via C6)");

    /* 有存过的凭据就自动连；没有就试台架热点（开放网络，无密码） */
    char ssid[33] = {0}, pass[65] = {0};
    if (creds_load(ssid, sizeof(ssid), pass, sizeof(pass))) {
        ESP_LOGI(TAG, "auto connecting to saved \"%s\"", ssid);
        wifi_mgr_connect(ssid, pass);
    } else {
        ESP_LOGI(TAG, "no saved credentials, trying open AP \"YUTP\"");
        wifi_mgr_connect("YUTP", "");
    }

    xTaskCreate(retry_task, "wifi_retry", 3 * 1024, NULL, 2, NULL);

    return ESP_OK;
}

int wifi_mgr_scan(wifi_ap_t *out, int max)
{
    if (!s_inited || !out || max <= 0) return -1;

    wifi_scan_config_t sc = { 0 };
    s_state = WIFI_MGR_SCANNING;

    esp_err_t err = esp_wifi_scan_start(&sc, true);   /* true = 阻塞 */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "scan start: %s", esp_err_to_name(err));
        s_state = WIFI_MGR_IDLE;
        return -1;
    }

    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num == 0) {
        s_state = WIFI_MGR_IDLE;
        return 0;
    }
    if (num > 32) num = 32;

    wifi_ap_record_t *recs = calloc(num, sizeof(wifi_ap_record_t));
    if (!recs) {
        s_state = WIFI_MGR_IDLE;
        return -1;
    }
    esp_wifi_scan_get_ap_records(&num, recs);

    int n = 0;
    for (int i = 0; i < num && n < max; i++) {
        if (recs[i].ssid[0] == '\0') continue;          /* 隐藏 SSID 跳过 */
        bool dup = false;
        for (int j = 0; j < n; j++) {
            if (strncmp(out[j].ssid, (const char *)recs[i].ssid, 32) == 0) { dup = true; break; }
        }
        if (dup) continue;

        strncpy(out[n].ssid, (const char *)recs[i].ssid, sizeof(out[n].ssid) - 1);
        out[n].ssid[sizeof(out[n].ssid) - 1] = '\0';
        out[n].rssi = recs[i].rssi;
        out[n].secure = (recs[i].authmode != WIFI_AUTH_OPEN);
        n++;
    }
    free(recs);

    /* 按信号强度降序冒泡 */
    for (int i = 0; i < n - 1; i++) {
        for (int j = 0; j < n - 1 - i; j++) {
            if (out[j].rssi < out[j + 1].rssi) {
                wifi_ap_t t = out[j];
                out[j] = out[j + 1];
                out[j + 1] = t;
            }
        }
    }

    s_state = WIFI_MGR_IDLE;
    ESP_LOGI(TAG, "scan done, %d AP(s)", n);
    return n;
}

esp_err_t wifi_mgr_connect(const char *ssid, const char *password)
{
    if (!s_inited || !ssid) return ESP_ERR_INVALID_STATE;

    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid) - 1);
    if (password) {
        strncpy((char *)wc.sta.password, password, sizeof(wc.sta.password) - 1);
    }
    wc.sta.threshold.authmode = (password && password[0]) ? WIFI_AUTH_WPA2_PSK
                                                          : WIFI_AUTH_OPEN;

    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wc), TAG, "set config failed");

    s_state = WIFI_MGR_CONNECTING;
    s_ip[0] = '\0';
    strncpy(s_ssid, ssid, sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';

    /* 记住这组，等 GOT_IP 再落盘；同时用于失败重试 */
    strncpy(s_pend_ssid, ssid, sizeof(s_pend_ssid) - 1);
    s_pend_ssid[sizeof(s_pend_ssid) - 1] = '\0';
    strncpy(s_want_ssid, ssid, sizeof(s_want_ssid) - 1);
    s_want_ssid[sizeof(s_want_ssid) - 1] = '\0';
    s_want_valid = true;

    if (password) {
        strncpy(s_pend_pass, password, sizeof(s_pend_pass) - 1);
        s_pend_pass[sizeof(s_pend_pass) - 1] = '\0';
        strncpy(s_want_pass, password, sizeof(s_want_pass) - 1);
        s_want_pass[sizeof(s_want_pass) - 1] = '\0';
    } else {
        s_pend_pass[0] = '\0';
        s_want_pass[0] = '\0';
    }

    ESP_LOGI(TAG, "connecting to \"%s\"", ssid);

    esp_wifi_disconnect();
    ESP_RETURN_ON_ERROR(esp_wifi_connect(), TAG, "connect call failed");
    return ESP_OK;
}

wifi_mgr_state_t wifi_mgr_get_state(void) { return s_state; }
const char *wifi_mgr_get_ip(void)         { return s_ip; }
const char *wifi_mgr_get_ssid(void)       { return s_ssid; }
