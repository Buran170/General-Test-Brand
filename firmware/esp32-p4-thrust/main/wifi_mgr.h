#ifndef __WIFI_MGR_H__
#define __WIFI_MGR_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_MGR_MAX_APS 16

typedef struct {
    char   ssid[33];
    int8_t rssi;
    bool   secure;
} wifi_ap_t;

typedef enum {
    WIFI_MGR_IDLE = 0,
    WIFI_MGR_SCANNING,
    WIFI_MGR_CONNECTING,
    WIFI_MGR_CONNECTED,
    WIFI_MGR_FAILED,
} wifi_mgr_state_t;

/**
 * @brief 初始化 STA
 *
 * P4 没有内置 Wi-Fi，这里走的是 esp_hosted + esp_wifi_remote：
 * 调用方式和普通 ESP32 一样，实际收发由板载 ESP32-C6 通过 SDIO 完成。
 */
esp_err_t wifi_mgr_init(void);

/** 阻塞扫描，返回 AP 数（已按信号强度降序、去掉隐藏 SSID） */
int wifi_mgr_scan(wifi_ap_t *out, int max);

esp_err_t wifi_mgr_connect(const char *ssid, const char *password);

wifi_mgr_state_t wifi_mgr_get_state(void);
const char      *wifi_mgr_get_ip(void);
const char      *wifi_mgr_get_ssid(void);   /* 当前连接（或正在连）的网络名 */
bool             wifi_mgr_ready(void);

#ifdef __cplusplus
}
#endif

#endif
