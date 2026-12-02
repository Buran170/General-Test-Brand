/*
 * Wi-Fi 串口链路（UDP）
 *
 * 用途：推力计接在另一块 ESP32 上，那块板把串口字节通过 Wi-Fi 转发过来。
 *
 * 判定规则（用户要求）：
 *   连上的 Wi-Fi 名称以 "YUTP" 开头  -> 用无线
 *   没连 Wi-Fi / 连的是别的网络        -> 用有线串口
 *   无线超过 3 秒没收到包              -> 也退回有线
 *
 * 为什么用 UDP 而不是 TCP：
 *   - 不用建连接、不用维护重连状态机，发送端逻辑极简；
 *   - 数据是 50Hz 的遥测流，丢一两个包无所谓，下一包就补上了；
 *   - 地址从收到的包里自动学，发送端不用知道 P4 的 IP（可以广播）。
 *
 * 收到的字节走 thrust_data_feed_net()，和 UART 那条路共用同一套解析。
 */

#include "net_link.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "thrust_data.h"
#include "wifi_mgr.h"

static const char *TAG = "net_link";

#define NET_LINK_PORT           3333    /* P4 监听：接收数据 */
#define NET_LINK_SENDER_PORT    3334    /* 发送端监听：接收命令 */
#define NET_LINK_SSID_PREFIX    "YUTP"
#define NET_LINK_TIMEOUT_US     (3 * 1000 * 1000LL)

static int  s_sock = -1;
static struct sockaddr_in s_peer;
static bool s_have_peer;
static char s_peer_str[24];
static volatile int64_t s_last_rx_us;
static bool s_warned_ssid;

bool net_link_ssid_ok(void)
{
    if (wifi_mgr_get_state() != WIFI_MGR_CONNECTED) return false;

    const char *ssid = wifi_mgr_get_ssid();
    if (!ssid || !ssid[0]) return false;

    return strncmp(ssid, NET_LINK_SSID_PREFIX, strlen(NET_LINK_SSID_PREFIX)) == 0;
}

bool net_link_available(void)
{
    return s_sock >= 0 && net_link_ssid_ok();
}

bool net_link_active(void)
{
    if (!net_link_ssid_ok()) return false;

    int64_t last = s_last_rx_us;
    if (last == 0) return false;

    return (esp_timer_get_time() - last) < NET_LINK_TIMEOUT_US;
}

const char *net_link_peer(void) { return s_peer_str; }

int net_link_send(const char *text)
{
    if (!text || s_sock < 0) return -1;

    size_t len = strlen(text);
    int n = -1;

    /*
     * 知道对端地址就直接发；不知道就广播。
     * 广播是必须的：刚连上时还没收到过任何包，也就不知道发送端在哪，
     * 但这时恰恰是用户按 START 的时候 —— 不广播就会永远等下去。
     */
    if (s_have_peer) {
        n = sendto(s_sock, text, len, 0,
                   (struct sockaddr *)&s_peer, sizeof(s_peer));
    }

    if (n < 0) {
        /* 广播要发到“发送端在听的端口”，不是自己的 3333，发错了对端收不到 */
        struct sockaddr_in bc = {
            .sin_family      = AF_INET,
            .sin_port        = htons(NET_LINK_SENDER_PORT),
            .sin_addr.s_addr = htonl(INADDR_BROADCAST),
        };
        n = sendto(s_sock, text, len, 0,
                   (struct sockaddr *)&bc, sizeof(bc));
        if (n >= 0) {
            ESP_LOGI(TAG, "sent via broadcast :%d", NET_LINK_SENDER_PORT);
        }
    }

    if (n < 0) {
        ESP_LOGW(TAG, "sendto failed: %d", errno);
        return -1;
    }
    return n;
}

static void udp_task(void *arg)
{
    (void)arg;

    s_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (s_sock < 0) {
        ESP_LOGE(TAG, "socket() failed: %d", errno);
        vTaskDelete(NULL);
        return;
    }

    /* 命令可能需要广播发出去 */
    int bc = 1;
    setsockopt(s_sock, SOL_SOCKET, SO_BROADCAST, &bc, sizeof(bc));

    struct sockaddr_in addr = {
        .sin_family      = AF_INET,
        .sin_port        = htons(NET_LINK_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    if (bind(s_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind() failed: %d", errno);
        close(s_sock);
        s_sock = -1;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "udp listening on port %d (SSID 前缀 \"%s\")",
             NET_LINK_PORT, NET_LINK_SSID_PREFIX);

    static uint8_t buf[512];

    while (1) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);

        int n = recvfrom(s_sock, buf, sizeof(buf), 0,
                         (struct sockaddr *)&from, &flen);
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        /* 名称不合格就当没收到 —— 这样插着线、连着别的网也不会串数据 */
        if (!net_link_ssid_ok()) {
            if (!s_warned_ssid) {
                s_warned_ssid = true;
                ESP_LOGW(TAG, "SSID 不是 \"%s*\"，丢弃 Wi-Fi 数据，走有线",
                         NET_LINK_SSID_PREFIX);
            }
            continue;
        }

        if (s_warned_ssid) {
            s_warned_ssid = false;
            ESP_LOGI(TAG, "SSID 合格，启用 Wi-Fi 通道");
        }

        /* 学会对端地址（命令要回发到这里） */
        if (!s_have_peer || s_peer.sin_addr.s_addr != from.sin_addr.s_addr ||
            s_peer.sin_port != from.sin_port) {
            s_peer = from;
            s_have_peer = true;
            inet_ntoa_r(s_peer.sin_addr, s_peer_str, sizeof(s_peer_str));
            ESP_LOGI(TAG, "sender: %s:%d", s_peer_str, ntohs(s_peer.sin_port));
        }

        s_last_rx_us = esp_timer_get_time();
        thrust_data_feed_net(buf, (size_t)n);
    }
}

void net_link_init(void)
{
    BaseType_t ok = xTaskCreate(udp_task, "net_rx", 5 * 1024, NULL, 4, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
    }
}
