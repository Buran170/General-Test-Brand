#ifndef __RECORDER_H__
#define __RECORDER_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 开始录制（START 时调用）：清空缓冲，之后收到的原始字节都会存下来 */
void recorder_start(void);

/** 停止录制（STOP 时调用） */
void recorder_stop(void);

bool recorder_active(void);

/** 录制缓冲里现有的字节数 */
size_t recorder_size(void);

/**
 * @brief 自动保存开关（STOP 时自动写卡）
 *
 * 存在 NVS 里（命名空间 cfg / 键 autosave），重启后保持。
 * 读取是惰性的：第一次调用才读，读失败就先返回默认值 false。
 */
void recorder_set_autosave(bool on);
bool recorder_autosave(void);

/** 喂入原始字节（thrust_data 收到什么就存什么，不解析、不改写） */
void recorder_feed(const uint8_t *data, size_t len);

/**
 * @brief 把缓冲写进 SD 卡：/sdcard/dyno_NNN.txt（纯文本，PC 直接能看）
 *
 * @param out_name 输出文件名（不含路径），可为 NULL
 * @param nlen     out_name 的长度
 * @return 写入字节数；<0 表示失败
 *         （-1 没数据 / -2 卡未就绪 / -3 打不开文件 / -4 PC 正占用）
 */
int recorder_save(char *out_name, size_t nlen);

#ifdef __cplusplus
}
#endif

#endif
