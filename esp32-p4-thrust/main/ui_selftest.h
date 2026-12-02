#ifndef __UI_SELFTEST_H__
#define __UI_SELFTEST_H__

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 自检完成回调（在 LVGL 任务里执行，可以直接建界面） */
typedef void (*ui_selftest_done_cb_t)(void);

/**
 * @brief 显示开机自检页并逐项检查
 *
 * 检查项：芯片 / Flash / PSRAM / 堆 / 显示 / 触摸(I2C 探测) / 推力计串口 / Wi-Fi(C6)
 * 全部走真实 API，不做假勾。完成后调用 on_done，然后自动删除本页。
 */
void ui_selftest_start(lv_obj_t *parent, ui_selftest_done_cb_t on_done);

#ifdef __cplusplus
}
#endif

#endif
