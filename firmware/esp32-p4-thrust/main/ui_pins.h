#ifndef __UI_PINS_H__
#define __UI_PINS_H__

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 打开 40PIN 排座定义页（竖屏 480x800，整体旋转 270°，自带返回） */
void ui_pins_open(lv_obj_t *parent);

#ifdef __cplusplus
}
#endif

#endif
