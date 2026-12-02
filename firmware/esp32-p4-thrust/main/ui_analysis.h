#ifndef __UI_ANALYSIS_H__
#define __UI_ANALYSIS_H__

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 打开数据分析页（横屏 800x480，自带返回）
 *
 * 列出 /sdcard/dyno_*.txt，选中后显示全程曲线（可拖动、可缩放）与统计量。
 */
void ui_analysis_open(lv_obj_t *parent);

#ifdef __cplusplus
}
#endif

#endif
