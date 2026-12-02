/*
 * SD 卡 + USB 大容量存储（U 盘）
 *
 * 目标：数据存进 TF 卡，同时插上 OTG 口就能在 PC 上看到一个盘符。
 *
 * 矛盾点：FAT 文件系统和 USB MSC 都要独占这张卡。
 * 解法：用 esp_tinyusb 的 MSC 托管——它自己维护"归属"，插拔时自动切换，
 * 我们只需要把**已初始化的 sdmmc_card_t** 交给它，然后照常在 /sdcard 读写。
 *
 * 顺序（缺一不可）：
 *   1. SDMMC host + slot + card 初始化（注意这块板要开片内 LDO 供电）
 *   2. tinyusb_msc_install_driver()  —— MSC 类驱动
 *   3. tinyusb_driver_install()      —— TinyUSB 协议栈本身
 *   4. tinyusb_msc_new_storage_sdmmc() —— 绑定介质 + 挂 FAT
 */

#include "sd_storage.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"

static const char *TAG = "sd_storage";

static tinyusb_msc_storage_handle_t s_msc;
static volatile bool s_pc_owns;
static bool s_ready;
static bool s_usb_ok;

static void msc_event_cb(tinyusb_msc_storage_handle_t handle, tinyusb_msc_event_t *event, void *arg)
{
    (void)handle;
    (void)arg;

    switch (event->id) {
    case TINYUSB_MSC_EVENT_MOUNT_START:
        ESP_LOGI(TAG, "mount start -> %s",
                 event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB ? "USB" : "APP");
        break;

    case TINYUSB_MSC_EVENT_MOUNT_COMPLETE:
        s_pc_owns = (event->mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB);
        ESP_LOGI(TAG, "storage owner = %s", s_pc_owns ? "PC (U disk)" : "APP");
        break;

    case TINYUSB_MSC_EVENT_MOUNT_FAILED:
        ESP_LOGE(TAG, "mount failed -> %d", (int)event->mount_point);
        break;

    case TINYUSB_MSC_EVENT_FORMAT_REQUIRED:
        ESP_LOGW(TAG, "card has no filesystem (format required)");
        break;

    default:
        break;
    }
}

bool sd_storage_ready(void) { return s_ready; }

bool sd_storage_usb_ok(void) { return s_usb_ok; }

bool sd_storage_pc_owns(void) { return s_pc_owns; }

esp_err_t sd_storage_ensure_app(void)
{
    if (!s_msc) return ESP_ERR_INVALID_STATE;

    /* 以库里的真实状态为准，别只信事件回调（漏事件就会一直错） */
    tinyusb_msc_mount_point_t mp;
    if (tinyusb_msc_get_storage_mount_point(s_msc, &mp) == ESP_OK) {
        s_pc_owns = (mp == TINYUSB_MSC_STORAGE_MOUNT_USB);
    }
    if (s_pc_owns) {
        ESP_LOGW(TAG, "card is mounted on the USB host");
        return ESP_ERR_INVALID_STATE;
    }

    DIR *d = opendir(SD_STORAGE_MOUNT_POINT);
    if (d) {
        closedir(d);
        return ESP_OK;
    }

    /* 应用侧没挂上：显式请求挂回来 */
    ESP_LOGW(TAG, "app FAT not mounted, requesting remount");
    esp_err_t err = tinyusb_msc_set_storage_mount_point(s_msc, TINYUSB_MSC_STORAGE_MOUNT_APP);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_storage_mount_point(APP): %s", esp_err_to_name(err));
        return err;
    }

    d = opendir(SD_STORAGE_MOUNT_POINT);
    if (!d) {
        ESP_LOGE(TAG, "still cannot open %s after remount", SD_STORAGE_MOUNT_POINT);
        return ESP_FAIL;
    }
    closedir(d);
    ESP_LOGI(TAG, "remounted for app");
    return ESP_OK;
}

esp_err_t sd_storage_init(void)
{
    if (s_ready) return ESP_OK;

    /* ---------- 1) SD 卡：只到 card 为止，不挂 FAT ---------- */
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;

    /* 这块板 SD 卡供电走片内 LDO（跟 BSP 里 bsp_sdcard_mount 的做法一致） */
    sd_pwr_ctrl_ldo_config_t ldo_cfg = { .ldo_chan_id = 4 };
    sd_pwr_ctrl_handle_t pwr = NULL;
    if (sd_pwr_ctrl_new_on_chip_ldo(&ldo_cfg, &pwr) == ESP_OK) {
        host.pwr_ctrl_handle = pwr;
    } else {
        ESP_LOGW(TAG, "on-chip LDO for SD not available");
    }

    sdmmc_slot_config_t slot = {
        .cd    = SDMMC_SLOT_NO_CD,
        .wp    = SDMMC_SLOT_NO_WP,
        .width = 4,
        .flags = 0,
    };

    sdmmc_card_t *card = calloc(1, sizeof(sdmmc_card_t));
    if (!card) return ESP_ERR_NO_MEM;

    esp_err_t err = sdmmc_host_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sdmmc_host_init: %s", esp_err_to_name(err));
        free(card);
        return err;
    }

    err = sdmmc_host_init_slot(SDMMC_HOST_SLOT_0, &slot);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init_slot: %s", esp_err_to_name(err));
        free(card);
        return err;
    }

    err = sdmmc_card_init(&host, card);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no SD card (%s)", esp_err_to_name(err));
        free(card);
        return err;
    }
    ESP_LOGI(TAG, "SD card: %s", card->cid.name);

    /* ---------- 2) MSC 类驱动 ---------- */
    tinyusb_msc_driver_config_t drv_cfg = {
        .callback = msc_event_cb,
        .callback_arg = NULL,
    };
    err = tinyusb_msc_install_driver(&drv_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "msc_install_driver: %s", esp_err_to_name(err));
        return err;
    }

    /* ---------- 3) TinyUSB 协议栈 ---------- */
    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    err = tinyusb_driver_install(&tusb_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb_driver_install: %s", esp_err_to_name(err));
        return err;
    }
    s_usb_ok = true;

    /* ---------- 4) 绑定介质：FAT 挂到 /sdcard，初始归属应用 ---------- */
    tinyusb_msc_storage_config_t cfg = {
        .medium.card = card,
        .fat_fs = {
            .base_path = SD_STORAGE_MOUNT_POINT,
            .config = {
                .format_if_mount_failed = false,
                .max_files = 5,
                .allocation_unit_size = 16 * 1024,
            },
            .do_not_format = true,
        },
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP,
    };

    err = tinyusb_msc_new_storage_sdmmc(&cfg, &s_msc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "new_storage_sdmmc: %s", esp_err_to_name(err));
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "ready: /sdcard mounted for app, USB disk on plug-in");
    return ESP_OK;
}
