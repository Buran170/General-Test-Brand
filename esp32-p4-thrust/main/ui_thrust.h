#ifndef __UI_THRUST_H__
#define __UI_THRUST_H__

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 在已经建好的父对象上构建推力测试界面（800x480 横屏） */
void ui_thrust_create(lv_obj_t *parent);

#ifdef __cplusplus
}
#endif

#endif
