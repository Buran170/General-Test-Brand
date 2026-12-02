#ifndef __NET_LINK_H__
#define __NET_LINK_H__

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动 UDP 接收（端口 3333），用 Wi-Fi 名称判定是否启用
 *
 * 规则：
 *   - 连上的 Wi-Fi 名称**以 YUTP 开头** -> 走无线
 *   - 没连 Wi-Fi、或连的是别的网络 -> 自动退回有线串口
 *   - 无线超过 3 秒没收到包 -> 也退回有线
 *
 * 用 UDP 不用 TCP：不需要建连接、没有重连状态机，发送端只管往端口发。
 * P4 从收到的包里学到对端地址，命令就回发到那里。
 */
void net_link_init(void);

/** 当前 SSID 是否满足判定（以 YUTP 开头且已连接） */
bool net_link_ssid_ok(void);

/** 无线通道是否可用于**发送命令**（SSID 合格 + socket 就绪，不要求收到过数据） */
bool net_link_available(void);

/** 无线通道是否正在收数据（SSID 合格 且 最近 3 秒有包） */
bool net_link_active(void);

/** 发送端地址（"ip:port"），没收到过包时是空串 */
const char *net_link_peer(void);

/** 往发送端发数据；返回字节数，失败 -1 */
int net_link_send(const char *text);

#ifdef __cplusplus
}
#endif

#endif
