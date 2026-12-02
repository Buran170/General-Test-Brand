/*
 * 串口 → Wi-Fi 桥（发出侧 ESP32，UDP 版）
 *
 *   [推力计] --UART--> [本板] --UDP--> [P4:3333]   数据
 *   [推力计] <--UART-- [本板] <--UDP-- [P4]         命令
 *
 * 只做字节转发，不解析协议。
 *
 * 用 UDP 的原因：不用建连接、不用维护重连状态机；50Hz 遥测丢一两个包无所谓。
 * P4 那边只有在连上 "YUTP*" 的 Wi-Fi 时才会收包，否则自动走有线串口。
 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "driver/uart.h"
#include "lwip/sockets.h"

/* ==================== 配置区 ==================== */

#define WIFI_SSID       "YUTP-BENCH"      /* 必须连 P4 同名（或同前缀）的网络 */
#define WIFI_PASS       "12345678"

/*
 * P4 的地址。留空字符串表示用**广播**，这样不用关心 P4 拿到什么 IP，
 * 只要两边在同一个 Wi-Fi 下就行。有些路由器会屏蔽广播，那就填死 IP。
 */
#define P4_IP           ""
#define P4_PORT         3333

#define METER_UART      UART_NUM_2        /* 接推力计的串口 */
#define METER_TX_GPIO   17                /* 本板 TX -> 推力计 RX */
#define METER_RX_GPIO   18                /* 本板 RX <- 推力计 TX */
#define METER_BAUD      115200

/* ================================================ */

static const char *TAG = "bridge";

static void wifi_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "wifi disconnected, retrying");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got ip: " IPSTR, IP2STR(&ev->ip_info.ip));
    }
}

static void wifi_start(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        wifi_event_cb, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        wifi_event_cb, NULL, NULL));

    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, WIFI_PASS, sizeof(wc.sta.password) - 1);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static void meter_uart_init(void)
{
    uart_config_t cfg = {
        .baud_rate  = METER_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(METER_UART, 4096, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(METER_UART, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(METER_UART, METER_TX_GPIO, METER_RX_GPIO,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_LOGI(TAG, "meter uart ready (TX=%d RX=%d %d 8N1)",
             METER_TX_GPIO, METER_RX_GPIO, METER_BAUD);
}

static int udp_open(struct sockaddr_in *dst)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;

    int bc = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &bc, sizeof(bc));

    memset(dst, 0, sizeof(*dst));
    dst->sin_family = AF_INET;
    dst->sin_port   = htons(P4_PORT);
    dst->sin_addr.s_addr = (P4_IP[0] == '\0')
                           ? htonl(INADDR_BROADCAST)
                           : inet_addr(P4_IP);

    ESP_LOGI(TAG, "udp ready, target %s:%d",
             (P4_IP[0] == '\0') ? "255.255.255.255" : P4_IP, P4_PORT);
    return s;
}

void app_main(void)
{
    meter_uart_init();
    wifi_start();

    int sock = -1;
    struct sockaddr_in dst;
    uint8_t buf[512];

    while (1) {
        if (sock < 0) {
            sock = udp_open(&dst);
            if (sock < 0) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
        }

        /* 等 P4 的命令，最多 50ms */
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(sock, &rf);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 50000 };

        int rv = select(sock + 1, &rf, NULL, NULL, &tv);
        if (rv > 0 && FD_ISSET(sock, &rf)) {
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            int n = recvfrom(sock, buf, sizeof(buf), 0,
                             (struct sockaddr *)&from, &fl);
            if (n > 0) {
                uart_write_bytes(METER_UART, buf, n);
                ESP_LOGI(TAG, "cmd -> meter: %d byte(s)", n);
            }
        }

        /* 串口 -> 网络 */
        int n = uart_read_bytes(METER_UART, buf, sizeof(buf), 0);
        if (n > 0) {
            if (sendto(sock, buf, n, 0, (struct sockaddr *)&dst, sizeof(dst)) < 0) {
                ESP_LOGW(TAG, "sendto failed, reopen socket");
                close(sock);
                sock = -1;
            }
        }
    }
}
