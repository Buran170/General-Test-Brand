#ifndef __SD_STORAGE_H__
#define __SD_STORAGE_H__

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 SD 卡 + TinyUSB MSC（U 盘）
 *
 * 关键点：FAT **不由我们挂载**，而是交给 TinyUSB MSC 托管。
 * 它内部维护"存储归属"：
 *   - PC 没插 → 归属应用，可以 fopen("/sdcard/...") 读写
 *   - PC 插上 OTG 口 → 自动卸载应用侧 FAT，把整块卡暴露成 U 盘
 *   - PC 拔掉 → 自动还给应用
 * 所以千万不要再自己调 esp_vfs_fat_sdmmc_mount()，会打架。
 */
esp_err_t sd_storage_init(void);

/** 存储是否初始化成功 */
bool sd_storage_ready(void);

/** TinyUSB 协议栈是否装上了（U 盘功能可用） */
bool sd_storage_usb_ok(void);

/** PC 是不是正把这张卡当 U 盘用（此时应用侧不能读写文件） */
bool sd_storage_pc_owns(void);

/**
 * @brief 确保应用侧 FAT 可用（申请 Analysis/Save 前调用）
 *
 * 从 PC 拔线后，MSC 的自动重挂有时会漏掉，这里做一次被动自愈：
 * 先查真实归属，不是 PC 占着就试探打开目录，打不开就显式请求挂回应用。
 *
 * @return ESP_OK 应用可用；ESP_ERR_INVALID_STATE 卡归 PC；其他错误见 errno 语义
 */
esp_err_t sd_storage_ensure_app(void);

/** 挂载点，固定 "/sdcard" */
#define SD_STORAGE_MOUNT_POINT "/sdcard"

#ifdef __cplusplus
}
#endif

#endif
