#ifndef DIR_PICKER_H
#define DIR_PICKER_H

#include <stdbool.h>
#include <stddef.h>

/* 读取当前默认保存目录（无配置时回落到 sdmc:/LocalSend） */
void dir_picker_load_current(char* outDir, size_t outSz);

/* 打开统一的目录管理/选择界面，用户按 A 确认选择时更新 outDir 并返回 true */
bool dir_picker_run(char* curDir, size_t curDirSz);

#endif
