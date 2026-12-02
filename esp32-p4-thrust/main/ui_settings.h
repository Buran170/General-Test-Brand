#ifndef __UI_SETTINGS_H__
#define __UI_SETTINGS_H__

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 打开设置页（竖屏 480x800 内容，整体旋转 90° 铺满画布） */
void ui_settings_open(lv_obj_t *parent);

#ifdef __cplusplus
}
#endif

#endif
