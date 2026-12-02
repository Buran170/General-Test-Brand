#ifndef __HW_PROBE_H__
#define __HW_PROBE_H__

#ifdef __cplusplus
extern "C" {
#endif

/** 硬件探测：I2C 总线扫描 + 电池电压 + 喇叭响一声（诊断用，结果打到日志） */
void hw_probe_run(void);

/** 电池电压（V）；读不到返回负数。分压比 3:1，ADC 已做曲线拟合校准 */
float hw_bat_voltage(void);

/**
 * @brief 播放"对焦确认"提示音
 *
 * 模仿相机合焦：两声短促的高音（2.8 kHz 55ms + 3.1 kHz 75ms，中间 55ms 静音），
 * 4ms 淡入淡出避免爆音。会自己开关 codec，调用时建议放独立任务里，别卡住 LVGL。
 */
void hw_beep_focus(void);

/** 音量 0~100（首次调用会打开 codec 并常驻，之后调音量不再有 200ms 开销） */
void hw_audio_set_volume(int vol);
int  hw_audio_volume(void);

/** 打开 codec 并返回是否成功（自检用；首次调用会阻塞约 200ms） */
bool hw_audio_probe(void);

#ifdef __cplusplus
}
#endif

#endif
