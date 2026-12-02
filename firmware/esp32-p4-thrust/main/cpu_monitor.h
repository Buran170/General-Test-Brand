#ifndef __CPU_MONITOR_H__
#define __CPU_MONITOR_H__

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动右上角（画布右下角）的实时监视浮层
 *
 * 显示真实数据，替代 LVGL 自带的 perf monitor：
 *   FPS = 真实渲染完成次数（LV_EVENT_RENDER_READY，没重绘就不算）
 *   CPU = 100 - 空闲任务占比（uxTaskGetSystemState 取 IDLE0/IDLE1 的运行时间）
 *
 * 必须在 display 起来之后调用。
 */
void cpu_monitor_init(void);

#ifdef __cplusplus
}
#endif

#endif
