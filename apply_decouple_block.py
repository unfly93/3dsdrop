#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LocalSend 3DS Lite - v5 更新脚本：
1. soc 缓冲池恢复 1M/2M/3M/4M；本地单块去 4M/8M (128K~2M)；预读槽位去 3/4槽 (1~2槽)
2. 设置界面按 A 保存不退出，留在菜单内继续调，按 B/SELECT 返回
3. 目录选单解耦为 source/dir_picker.h + source/dir_picker.c
4. LocalSend 与 CIA Bridge 共用目录选单：[X] 选目录，[Y] 切 CIA 安装/仅保存模式
用法:
    cd /home/repos/localsend3ds-lite
    python3 apply_tune_v5.py
    make
"""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent
SRC = ROOT / "source"

DIR_PICKER_H = r'''#ifndef DIR_PICKER_H
#define DIR_PICKER_H

#include <stdbool.h>
#include <stddef.h>

/* 读取当前默认保存目录（无配置时回落到 sdmc:/LocalSend） */
void dir_picker_load_current(char* outDir, size_t outSz);

/* 打开统一的目录管理/选择界面，用户按 A 确认选择时更新 outDir 并返回 true */
bool dir_picker_run(char* curDir, size_t curDirSz);

#endif
'''

DIR_PICKER_C = r'''#include "dir_picker.h"
#include "font12.h"
#include <3ds.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define DP_CFG_PATH  "sdmc:/3ds/localsend3ds_dir.txt"
#define DP_DIRS_FILE "sdmc:/3ds/localsend3ds_dirs.txt"
#define DP_MAX_DIRS  16

static const char* const DP_DEFAULTS[] = {
    "sdmc:/LocalSend", "sdmc:/", "sdmc:/3ds", "sdmc:/roms", "sdmc:/luma/titles"
};
#define DP_DEFAULT_CNT ((int)(sizeof(DP_DEFAULTS) / sizeof(DP_DEFAULTS[0])))

static void dp_norm(char* d, size_t sz) {
    if(!d || sz < 8) return;
    if(!d[0]) { snprintf(d, sz, "sdmc:/LocalSend"); return; }
    if(strncmp(d, "sdmc:/", 6) != 0) {
        char t[256];
        snprintf(t, sizeof(t), d[0] == '/' ? "sdmc:%s" : "sdmc:/%s", d);
        snprintf(d, sz, "%s", t);
    }
    size_t l = strlen(d);
    while(l > 6 && d[l - 1] == '/') d[--l] = '\0';
}

static void dp_save_cur(const char* d) {
    mkdir("sdmc:/3ds", 0777);
    FILE* fp = fopen(DP_CFG_PATH, "w");
    if(fp) { fprintf(fp, "%s\n", d); fclose(fp); }
}

static void dp_save_all(char dirs[DP_MAX_DIRS][256], int cnt, const char* curDir) {
    mkdir("sdmc:/3ds", 0777);
    FILE* fp = fopen(DP_DIRS_FILE, "w");
    if(fp) {
        for(int i = 0; i < cnt; i++) fprintf(fp, "%s\n", dirs[i]);
        fclose(fp);
    }
    dp_save_cur(curDir);
}

static void dp_load_all(char dirs[DP_MAX_DIRS][256], int* outCnt, char* curDir, size_t curDirSz, int* outIdx) {
    int cnt = 0;
    FILE* fp = fopen(DP_DIRS_FILE, "r");
    if(fp) {
        char line[256];
        while(cnt < DP_MAX_DIRS && fgets(line, sizeof(line), fp)) {
            char* nl = strpbrk(line, "\r\n"); if(nl) *nl = '\0';
            if(!line[0]) continue;
            dp_norm(line, sizeof(line));
            snprintf(dirs[cnt++], 256, "%s", line);
        }
        fclose(fp);
    }
    if(cnt == 0) {
        for(int i = 0; i < DP_DEFAULT_CNT && cnt < DP_MAX_DIRS; i++) {
            snprintf(dirs[cnt++], 256, "%s", DP_DEFAULTS[i]);
        }
    }
    int idx = 0;
    snprintf(curDir, curDirSz, "%s", dirs[0]);
    FILE* cf = fopen(DP_CFG_PATH, "r");
    if(cf) {
        char cur[256] = {0};
        if(fgets(cur, sizeof(cur), cf)) {
            char* nl = strpbrk(cur, "\r\n"); if(nl) *nl = '\0';
            if(cur[0]) {
                dp_norm(cur, sizeof(cur));
                snprintf(curDir, curDirSz, "%s", cur);
                for(int i = 0; i < cnt; i++) {
                    if(strcmp(dirs[i], cur) == 0) { idx = i; break; }
                }
            }
        }
        fclose(cf);
    }
    *outCnt = cnt;
    *outIdx = idx;
}

void dir_picker_load_current(char* outDir, size_t outSz) {
    char dirs[DP_MAX_DIRS][256];
    int cnt = 0, idx = 0;
    dp_load_all(dirs, &cnt, outDir, outSz, &idx);
}

bool dir_picker_run(char* curDir, size_t curDirSz) {
    char dirs[DP_MAX_DIRS][256];
    int dirCount = 0, presetIdx = 0;
    dp_load_all(dirs, &dirCount, curDir, curDirSz, &presetIdx);

    int cur = (presetIdx >= 0 && presetIdx < dirCount) ? presetIdx : 0;
    bool dirty = true, changed = false;

    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);

    while(aptMainLoop()) {
        hidScanInput();
        u32 d = hidKeysDown();
        if(d & KEY_B) {
            dp_save_all(dirs, dirCount, curDir);
            break;
        }
        if(d & KEY_UP)   { cur = (cur - 1 + dirCount) % dirCount; dirty = true; }
        if(d & KEY_DOWN) { cur = (cur + 1) % dirCount; dirty = true; }
        if((d & KEY_L) && cur > 0) {
            char tmp[256];
            memcpy(tmp, dirs[cur], 256);
            memcpy(dirs[cur], dirs[cur - 1], 256);
            memcpy(dirs[cur - 1], tmp, 256);
            if(presetIdx == cur) presetIdx = cur - 1;
            else if(presetIdx == cur - 1) presetIdx = cur;
            cur--;
            dp_save_all(dirs, dirCount, curDir);
            dirty = true;
        }
        if((d & KEY_R) && cur + 1 < dirCount) {
            char tmp[256];
            memcpy(tmp, dirs[cur], 256);
            memcpy(dirs[cur], dirs[cur + 1], 256);
            memcpy(dirs[cur + 1], tmp, 256);
            if(presetIdx == cur) presetIdx = cur + 1;
            else if(presetIdx == cur + 1) presetIdx = cur;
            cur++;
            dp_save_all(dirs, dirCount, curDir);
            dirty = true;
        }
        if(d & KEY_A) {
            presetIdx = cur;
            snprintf(curDir, curDirSz, "%s", dirs[cur]);
            dp_save_all(dirs, dirCount, curDir);
            changed = true;
            break;
        }
        if((d & KEY_X) && dirCount < DP_MAX_DIRS) {
            SwkbdState swkbd;
            char buf[256] = {0};
            swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, sizeof(buf) - 1);
            swkbdSetHintText(&swkbd, "输入新目录 (如 sdmc:/roms)");
            swkbdSetInitialText(&swkbd, "sdmc:/");
            swkbdSetValidation(&swkbd, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
            if(swkbdInputText(&swkbd, buf, sizeof(buf)) == SWKBD_BUTTON_CONFIRM && buf[0]) {
                dp_norm(buf, sizeof(buf));
                snprintf(dirs[dirCount], 256, "%s", buf);
                cur = dirCount++;
                dp_save_all(dirs, dirCount, curDir);
            }
            dirty = true;
        }
        if((d & KEY_Y) && dirCount > 1) {
            for(int i = cur; i + 1 < dirCount; i++) memcpy(dirs[i], dirs[i + 1], 256);
            dirCount--;
            if(cur >= dirCount) cur = dirCount - 1;
            if(presetIdx >= dirCount) presetIdx = dirCount - 1;
            snprintf(curDir, curDirSz, "%s", dirs[presetIdx]);
            dp_save_all(dirs, dirCount, curDir);
            changed = true;
            dirty = true;
        }

        if(dirty) {
            dirty = false;
            fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
            fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(32, 82, 136));
            char hd[64];
            snprintf(hd, sizeof(hd), "自定义目录列表 (%d/%d)", dirCount, DP_MAX_DIRS);
            font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), hd);
            fb_draw_topbar_status();

            int topIdx = cur >= 10 ? cur - 9 : 0;
            for(int i = topIdx; i < dirCount && i < topIdx + 10; i++) {
                int y = 30 + (i - topIdx) * 20;
                if(i == cur) fb_fill_rect(GFX_TOP, 8, y - 2, 384, 18, RGB8(37, 99, 235));
                char line[280];
                snprintf(line, sizeof(line), "%s%d. %s", (i == presetIdx) ? "* " : "  ", i + 1, dirs[i]);
                font12_draw_text(GFX_TOP, 12, y, 376, i == cur ? RGB8(255,255,255) : RGB8(220,230,242), line);
            }

            fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
            font12_draw_text(GFX_BOTTOM, 14, 24, 292, RGB8(140, 190, 255), "目录列表操作:");
            font12_draw_text(GFX_BOTTOM, 14, 52, 292, RGB8(230, 236, 245),
                "[上/下] 选择目录\n"
                "[A] 设为当前保存目录\n"
                "[X] 添加新目录\n"
                "[Y] 删除选中目录\n"
                "[L / R] 上移 / 下移顺序\n"
                "[B] 保存并返回");
            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();
    }
    return changed;
}
'''

SETTINGS_H = r'''#ifndef SETTINGS_H
#define SETTINGS_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

#define CFG_FILE_PATH "sdmc:/3ds/localsend3ds_cfg.txt"

#ifndef SYSCLOCK_ARM11
#define SYSCLOCK_ARM11 268111856ULL
#endif

/* ================= 枚举与档位数量（与档位数组一一对应） ================= */

/* 本地单块缓冲 (5档): 0:128K / 1:256K / 2:512K / 3:1M / 4:2M */
enum {
    CFG_LBLK_128K = 0,
    CFG_LBLK_256K = 1,
    CFG_LBLK_512K = 2,
    CFG_LBLK_1M   = 3,
    CFG_LBLK_2M   = 4,
    CFG_LBLK_COUNT
};

/* 本地预读线程 (2项): 0:关(同步读) / 1:开(New3DS后台核2) */
enum {
    CFG_PF_OFF   = 0,
    CFG_PF_CORE2 = 1,
    CFG_PF_COUNT
};

/* 本地预读提前量槽位数 (2档): 0:1槽 / 1:2槽 */
enum {
    CFG_PF_SLOT_1 = 0,
    CFG_PF_SLOT_2 = 1,
    CFG_PF_SLOT_COUNT
};

/*
 * 归档 / 全局 FS / 单文件句柄共享优先级 (4档)
 * 0 = 默认/不干预（不修改系统默认优先级）
 * 1..3 = 逐步提高 FS 优先级（3DS FS 接口中负数偏移越小优先级越高：-8 / -16 / -24）
 */
enum {
    CFG_FS_PRIO_DEFAULT = 0,
    CFG_FS_PRIO_MOD     = 1,
    CFG_FS_PRIO_HIGH    = 2,
    CFG_FS_PRIO_MAX     = 3,
    CFG_FS_PRIO_COUNT
};

/* 本地安装刷新节流 (2档): 0:1s / 1:不刷新 */
enum {
    CFG_REF_1S  = 0,
    CFG_REF_OFF = 1,
    CFG_REF_COUNT
};

/* soc 缓冲池大小 (4档, 重启生效): 0:1M / 1:2M / 2:3M / 3:4M */
enum {
    CFG_SOC_1M = 0,
    CFG_SOC_2M = 1,
    CFG_SOC_3M = 2,
    CFG_SOC_4M = 3,
    CFG_SOC_COUNT
};

/* Socket 收发缓冲 (2档): 0:16K / 1:32K（移除 64K 避开 soc:u 异常） */
enum {
    CFG_SOCK_16K = 0,
    CFG_SOCK_32K = 1,
    CFG_SOCK_COUNT
};

/* LocalSend 内部接收缓冲 LS_RX_BUF_SIZE (3档): 0:32K / 1:64K / 2:128K */
enum {
    CFG_LSRX_32K  = 0,
    CFG_LSRX_64K  = 1,
    CFG_LSRX_128K = 2,
    CFG_LSRX_COUNT
};

/* 网络流转单块大小 (5档): 0:128K / 1:256K / 2:512K / 3:1M / 4:2M */
enum {
    CFG_NBLK_128K = 0,
    CFG_NBLK_256K = 1,
    CFG_NBLK_512K = 2,
    CFG_NBLK_1M   = 3,
    CFG_NBLK_2M   = 4,
    CFG_NBLK_COUNT
};

/* 传输引擎槽位数量 (7档): 0:0槽(直通) / 1:2槽 / 2:4槽 / 3:8槽 / 4:16槽 / 5:24槽 / 6:32槽 */
enum {
    CFG_NSLOT_0  = 0,
    CFG_NSLOT_2  = 1,
    CFG_NSLOT_4  = 2,
    CFG_NSLOT_8  = 3,
    CFG_NSLOT_16 = 4,
    CFG_NSLOT_24 = 5,
    CFG_NSLOT_32 = 6,
    CFG_NSLOT_COUNT
};

/* 传输引擎合批上限 (5档): 0:关闭 / 1:512K / 2:1M / 3:2M / 4:4M */
enum {
    CFG_NBATCH_OFF  = 0,
    CFG_NBATCH_512K = 1,
    CFG_NBATCH_1M   = 2,
    CFG_NBATCH_2M   = 3,
    CFG_NBATCH_4M   = 4,
    CFG_NBATCH_COUNT
};

/* zlib 输入缓冲 zIn (5档): 0:16K / 1:32K / 2:64K / 3:128K / 4:256K */
enum {
    CFG_ZIN_16K  = 0,
    CFG_ZIN_32K  = 1,
    CFG_ZIN_64K  = 2,
    CFG_ZIN_128K = 3,
    CFG_ZIN_256K = 4,
    CFG_ZIN_COUNT
};

/* ================= 档位数值表 ================= */
extern const u32 g_cfgLocalBlkBytes[CFG_LBLK_COUNT];
extern const u32 g_cfgPrefetchSlots[CFG_PF_SLOT_COUNT];
extern const s32 g_cfgFsPrioVals[CFG_FS_PRIO_COUNT];
extern const u32 g_cfgRefreshMs[CFG_REF_COUNT];

extern const u32 g_cfgSocBufBytes[CFG_SOC_COUNT];
extern const u32 g_cfgSockBufBytes[CFG_SOCK_COUNT];
extern const u32 g_cfgLsRxBufBytes[CFG_LSRX_COUNT];
extern const u32 g_cfgNetBlkBytes[CFG_NBLK_COUNT];
extern const u32 g_cfgNetSlotCounts[CFG_NSLOT_COUNT];
extern const u32 g_cfgNetBatchBytes[CFG_NBATCH_COUNT];
extern const u32 g_cfgZlibInBytes[CFG_ZIN_COUNT];

/* ================= 全局配置结构体 ================= */
typedef struct {
    /* 本地块（本地 CIA 安装） */
    u8 localPerfDebug;     /* 0:关 / 1:开（调试打点） */
    u8 localBlkIdx;        /* 0..4 -> 128K..2M */
    u8 localDblBuf;        /* 0:关 / 1:开 */
    u8 localPrefetch;      /* 0:关(同步读) / 1:开(New3DS核2) */
    u8 localPrefetchSlots; /* 0:1槽 / 1:2槽 */
    u8 localFsPrioIdx;     /* 0..3 -> 默认/-8/-16/-24 */
    u8 localRefreshIdx;    /* 0:1s / 1:不刷新 */

    /* 网络块 */
    u8 netPerfDebug;       /* 0:关 / 1:开（网络调试打点） */
    u8 netSocBufIdx;       /* 0..3 -> 1M/2M/3M/4M（重启生效） */
    u8 netSockBufIdx;      /* 0:16K / 1:32K */
    u8 netLsRxBufIdx;      /* 0..2 -> 32K/64K/128K */
    u8 netBlkIdx;          /* 0..4 -> 128K..2M */
    u8 netSlotsIdx;        /* 0..6 -> 0/2/4/8/16/24/32槽 */
    u8 netBatchIdx;        /* 0..4 -> 关闭/512K/1M/2M/4M */
    u8 netBridgeZlib;      /* 0:关(直通) / 1:开(zlib) */
    u8 netZlibInIdx;       /* 0..4 -> 16K..256K */
} app_settings_t;

extern app_settings_t g_settings;

void settings_fill_defaults(app_settings_t* cfg);
void settings_clamp(app_settings_t* cfg);
void settings_init(void);
bool settings_save(void);
u32  settings_get_ls_rx_buf_bytes(void);
void settings_get_heap_mem(u32* outUsed, u32* outFree, u32* outTotal);

/* 统一设置菜单（SELECT 调出），按 A 保存不退出，按 B/SELECT 返回 */
bool settings_menu_run(void);

/* ================= 通用无阻塞降级记录与浓缩结束报告 ================= */
typedef struct {
    bool degraded;
    char summary[160];
} fb_report_t;

void fb_report_reset(fb_report_t* r);
void fb_report_add(fb_report_t* r, const char* fmt, ...);
bool fb_report_has(const fb_report_t* r);
const char* fb_report_text(const fb_report_t* r);

#endif
'''

SETTINGS_C = r'''#include "settings.h"
#include "font12.h"
#include "sound.h"
#include <malloc.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ================= 档位数值表（与枚举索引严格一一对应） ================= */
const u32 g_cfgLocalBlkBytes[CFG_LBLK_COUNT] = {
    128 * 1024, 256 * 1024, 512 * 1024, 1024 * 1024, 2 * 1024 * 1024
};
const u32 g_cfgPrefetchSlots[CFG_PF_SLOT_COUNT] = { 1, 2 };
/* 0=默认/不干预, 1..3=逐步提高 FS 优先级 */
const s32 g_cfgFsPrioVals[CFG_FS_PRIO_COUNT] = { 0, -8, -16, -24 };
const u32 g_cfgRefreshMs[CFG_REF_COUNT] = { 1000, 0 };

const u32 g_cfgSocBufBytes[CFG_SOC_COUNT] = {
    1024 * 1024, 2 * 1024 * 1024, 3 * 1024 * 1024, 4 * 1024 * 1024
};
const u32 g_cfgSockBufBytes[CFG_SOCK_COUNT] = { 16 * 1024, 32 * 1024 };
const u32 g_cfgLsRxBufBytes[CFG_LSRX_COUNT] = { 32 * 1024, 64 * 1024, 128 * 1024 };
const u32 g_cfgNetBlkBytes[CFG_NBLK_COUNT] = {
    128 * 1024, 256 * 1024, 512 * 1024, 1024 * 1024, 2 * 1024 * 1024
};
const u32 g_cfgNetSlotCounts[CFG_NSLOT_COUNT] = { 0, 2, 4, 8, 16, 24, 32 };
const u32 g_cfgNetBatchBytes[CFG_NBATCH_COUNT] = {
    0, 512 * 1024, 1024 * 1024, 2 * 1024 * 1024, 4 * 1024 * 1024
};
const u32 g_cfgZlibInBytes[CFG_ZIN_COUNT] = {
    16 * 1024, 32 * 1024, 64 * 1024, 128 * 1024, 256 * 1024
};

/* ================= 显示标签表 ================= */
static const char* const s_lblBool[2]                  = { "关", "开" };
static const char* const s_lblLocalBlk[CFG_LBLK_COUNT] = { "128K", "256K", "512K", "1M", "2M" };
static const char* const s_lblPrefetch[CFG_PF_COUNT]   = { "关(同步读)", "开(后台核2)" };
static const char* const s_lblPfSlot[CFG_PF_SLOT_COUNT]= { "1槽", "2槽" };
static const char* const s_lblFsPrio[CFG_FS_PRIO_COUNT]= { "默认", "适度(-8)", "较高(-16)", "极限(-24)" };
static const char* const s_lblRefresh[CFG_REF_COUNT]   = { "1s", "不刷新" };

static const char* const s_lblSocBuf[CFG_SOC_COUNT]    = { "1M", "2M", "3M", "4M" };
static const char* const s_lblSockBuf[CFG_SOCK_COUNT]  = { "16K", "32K" };
static const char* const s_lblLsRx[CFG_LSRX_COUNT]     = { "32K", "64K", "128K" };
static const char* const s_lblNetBlk[CFG_NBLK_COUNT]   = { "128K", "256K", "512K", "1M", "2M" };
static const char* const s_lblNetSlots[CFG_NSLOT_COUNT]= { "0槽(直通)", "2槽", "4槽", "8槽", "16槽", "24槽", "32槽" };
static const char* const s_lblNetBatch[CFG_NBATCH_COUNT]= { "关闭", "512K", "1M", "2M", "4M" };
static const char* const s_lblZlibMode[2]              = { "关(直通)", "开(zlib)" };
static const char* const s_lblZlibIn[CFG_ZIN_COUNT]    = { "16K", "32K", "64K", "128K", "256K" };

app_settings_t g_settings;

extern char* fake_heap_start;
extern char* fake_heap_end;

u32 settings_get_ls_rx_buf_bytes(void) {
    u8 idx = (g_settings.netLsRxBufIdx < CFG_LSRX_COUNT) ? g_settings.netLsRxBufIdx : CFG_LSRX_32K;
    return g_cfgLsRxBufBytes[idx];
}

void settings_get_heap_mem(u32* outUsed, u32* outFree, u32* outTotal) {
    struct mallinfo mi = mallinfo();
    u32 total = 0;
    if(fake_heap_end > fake_heap_start) {
        total = (u32)((uintptr_t)fake_heap_end - (uintptr_t)fake_heap_start);
    }
    u32 used = (u32)mi.uordblks;
    if(total == 0) {
        used = osGetMemRegionUsed(MEMREGION_APPLICATION);
        total = used + osGetMemRegionFree(MEMREGION_APPLICATION);
    }
    u32 freeB = (total > used) ? (total - used) : 0;
    if(outUsed)  *outUsed  = used;
    if(outFree)  *outFree  = freeB;
    if(outTotal) *outTotal = total;
}

static bool is_new3ds(void) {
    bool n = false;
    APT_CheckNew3DS(&n);
    return n;
}

static u8 clamp_u8(int v, int maxExclusive) {
    if(v < 0) return 0;
    if(v >= maxExclusive) return (u8)(maxExclusive - 1);
    return (u8)v;
}

void settings_fill_defaults(app_settings_t* cfg) {
    if(!cfg) return;
    bool n3ds = is_new3ds();
    memset(cfg, 0, sizeof(*cfg));

    cfg->localPerfDebug     = 0;
    cfg->localBlkIdx        = CFG_LBLK_1M;
    cfg->localDblBuf        = n3ds ? 1 : 0;
    cfg->localPrefetch      = n3ds ? CFG_PF_CORE2 : CFG_PF_OFF;
    cfg->localPrefetchSlots = CFG_PF_SLOT_1;
    cfg->localFsPrioIdx     = CFG_FS_PRIO_HIGH;
    cfg->localRefreshIdx    = CFG_REF_1S;

    cfg->netPerfDebug       = 0;
    cfg->netSocBufIdx       = CFG_SOC_2M;
    cfg->netSockBufIdx      = CFG_SOCK_32K;
    cfg->netLsRxBufIdx      = CFG_LSRX_32K;
    cfg->netBlkIdx          = n3ds ? CFG_NBLK_512K : CFG_NBLK_256K;
    cfg->netSlotsIdx        = n3ds ? CFG_NSLOT_8 : CFG_NSLOT_4;
    cfg->netBatchIdx        = n3ds ? CFG_NBATCH_1M : CFG_NBATCH_512K;
    cfg->netBridgeZlib      = 0;
    cfg->netZlibInIdx       = CFG_ZIN_32K;
}

void settings_clamp(app_settings_t* cfg) {
    if(!cfg) return;
    cfg->localPerfDebug     = clamp_u8(cfg->localPerfDebug, 2);
    cfg->localBlkIdx        = clamp_u8(cfg->localBlkIdx, CFG_LBLK_COUNT);
    cfg->localDblBuf        = clamp_u8(cfg->localDblBuf, 2);
    cfg->localPrefetch      = clamp_u8(cfg->localPrefetch, CFG_PF_COUNT);
    cfg->localPrefetchSlots = clamp_u8(cfg->localPrefetchSlots, CFG_PF_SLOT_COUNT);
    cfg->localFsPrioIdx     = clamp_u8(cfg->localFsPrioIdx, CFG_FS_PRIO_COUNT);
    cfg->localRefreshIdx    = clamp_u8(cfg->localRefreshIdx, CFG_REF_COUNT);

    cfg->netPerfDebug       = clamp_u8(cfg->netPerfDebug, 2);
    cfg->netSocBufIdx       = clamp_u8(cfg->netSocBufIdx, CFG_SOC_COUNT);
    cfg->netSockBufIdx      = clamp_u8(cfg->netSockBufIdx, CFG_SOCK_COUNT);
    cfg->netLsRxBufIdx      = clamp_u8(cfg->netLsRxBufIdx, CFG_LSRX_COUNT);
    cfg->netBlkIdx          = clamp_u8(cfg->netBlkIdx, CFG_NBLK_COUNT);
    cfg->netSlotsIdx        = clamp_u8(cfg->netSlotsIdx, CFG_NSLOT_COUNT);
    cfg->netBatchIdx        = clamp_u8(cfg->netBatchIdx, CFG_NBATCH_COUNT);
    cfg->netBridgeZlib      = clamp_u8(cfg->netBridgeZlib, 2);
    cfg->netZlibInIdx       = clamp_u8(cfg->netZlibInIdx, CFG_ZIN_COUNT);
}

void settings_init(void) {
    settings_fill_defaults(&g_settings);
    FILE* fp = fopen(CFG_FILE_PATH, "r");
    if(!fp) return;
    char line[128];
    while(fgets(line, sizeof(line), fp)) {
        char key[64] = {0};
        int val = 0;
        if(sscanf(line, " %63[^= \t\r\n] = %d", key, &val) != 2) continue;
        if(strcmp(key, "localPerfDebug") == 0) g_settings.localPerfDebug = (u8)val;
        else if(strcmp(key, "localBlkIdx") == 0) g_settings.localBlkIdx = (u8)val;
        else if(strcmp(key, "localDblBuf") == 0) g_settings.localDblBuf = (u8)val;
        else if(strcmp(key, "localPrefetch") == 0) g_settings.localPrefetch = (u8)val;
        else if(strcmp(key, "localPrefetchSlots") == 0) g_settings.localPrefetchSlots = (u8)val;
        else if(strcmp(key, "localFsPrioIdx") == 0) g_settings.localFsPrioIdx = (u8)val;
        else if(strcmp(key, "localRefreshIdx") == 0) g_settings.localRefreshIdx = (u8)val;
        else if(strcmp(key, "netPerfDebug") == 0) g_settings.netPerfDebug = (u8)val;
        else if(strcmp(key, "netSocBufIdx") == 0) g_settings.netSocBufIdx = (u8)val;
        else if(strcmp(key, "netSockBufIdx") == 0) g_settings.netSockBufIdx = (u8)val;
        else if(strcmp(key, "netLsRxBufIdx") == 0) g_settings.netLsRxBufIdx = (u8)val;
        else if(strcmp(key, "netBlkIdx") == 0) g_settings.netBlkIdx = (u8)val;
        else if(strcmp(key, "netSlotsIdx") == 0) g_settings.netSlotsIdx = (u8)val;
        else if(strcmp(key, "netBatchIdx") == 0) g_settings.netBatchIdx = (u8)val;
        else if(strcmp(key, "netBridgeZlib") == 0) g_settings.netBridgeZlib = (u8)val;
        else if(strcmp(key, "netZlibInIdx") == 0) g_settings.netZlibInIdx = (u8)val;
    }
    fclose(fp);
    settings_clamp(&g_settings);
}

bool settings_save(void) {
    settings_clamp(&g_settings);
    mkdir("sdmc:/3ds", 0777);
    FILE* fp = fopen(CFG_FILE_PATH, "w");
    if(!fp) return false;
    fprintf(fp,
        "localPerfDebug=%u\n"
        "localBlkIdx=%u\n"
        "localDblBuf=%u\n"
        "localPrefetch=%u\n"
        "localPrefetchSlots=%u\n"
        "localFsPrioIdx=%u\n"
        "localRefreshIdx=%u\n"
        "netPerfDebug=%u\n"
        "netSocBufIdx=%u\n"
        "netSockBufIdx=%u\n"
        "netLsRxBufIdx=%u\n"
        "netBlkIdx=%u\n"
        "netSlotsIdx=%u\n"
        "netBatchIdx=%u\n"
        "netBridgeZlib=%u\n"
        "netZlibInIdx=%u\n",
        g_settings.localPerfDebug,
        g_settings.localBlkIdx,
        g_settings.localDblBuf,
        g_settings.localPrefetch,
        g_settings.localPrefetchSlots,
        g_settings.localFsPrioIdx,
        g_settings.localRefreshIdx,
        g_settings.netPerfDebug,
        g_settings.netSocBufIdx,
        g_settings.netSockBufIdx,
        g_settings.netLsRxBufIdx,
        g_settings.netBlkIdx,
        g_settings.netSlotsIdx,
        g_settings.netBatchIdx,
        g_settings.netBridgeZlib,
        g_settings.netZlibInIdx
    );
    fclose(fp);
    return true;
}

/* ================= 通用无阻塞降级记录与浓缩报告 ================= */
void fb_report_reset(fb_report_t* r) {
    if(!r) return;
    r->degraded = false;
    r->summary[0] = '\0';
}

void fb_report_add(fb_report_t* r, const char* fmt, ...) {
    if(!r || !fmt) return;
    char seg[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(seg, sizeof(seg), fmt, ap);
    va_end(ap);
    if(!seg[0]) return;
    r->degraded = true;
    size_t cur = strlen(r->summary);
    if(cur > 0 && cur + 2 < sizeof(r->summary)) {
        snprintf(r->summary + cur, sizeof(r->summary) - cur, "; %s", seg);
    } else if(cur == 0) {
        snprintf(r->summary, sizeof(r->summary), "%s", seg);
    }
}

bool fb_report_has(const fb_report_t* r) {
    return r && r->degraded && r->summary[0] != '\0';
}

const char* fb_report_text(const fb_report_t* r) {
    return (r && r->summary[0]) ? r->summary : "";
}

/* ================= 统一设置菜单（SELECT 调出，按 A 保存不退出） ================= */
typedef struct {
    const char* name;
    const char* desc;
    u8* fieldPtr;
    int count;
    const char* const* labels;
} cfg_item_t;

static void draw_slider_bar(int x, int y, int w, int idx, int count, bool active) {
    fb_fill_rect(GFX_TOP, x, y, w, 6, RGB8(34, 42, 58));
    fb_draw_rect_outline(GFX_TOP, x, y, w, 6, active ? RGB8(147, 197, 253) : RGB8(65, 78, 102));
    int fillW = (count <= 1) ? (w - 2) : (((idx + 1) * (w - 2)) / count);
    if(fillW < 4) fillW = 4;
    fb_fill_rect(GFX_TOP, x + 1, y + 1, fillW, 4, active ? RGB8(52, 199, 89) : RGB8(59, 130, 246));
}

bool settings_menu_run(void) {
    app_settings_t tmp = g_settings;
    bool n3ds = is_new3ds();
    bool savedAny = false;

    cfg_item_t localItems[] = {
        { "滴答打点(调试)", "开启后在读SD/写AM/等预读/刷屏打点显示阶段耗时", &tmp.localPerfDebug, 2, s_lblBool },
        { "单块缓冲大小", "本地安装单块(128K~2M)，内存不足自动逐级回落", &tmp.localBlkIdx, CFG_LBLK_COUNT, s_lblLocalBlk },
        { "双缓冲模式", "开启后分配双缓冲重叠读写，内存吃紧先退单缓冲", &tmp.localDblBuf, 2, s_lblBool },
        { "预读线程", "Old3DS建议关(同步读)；New3DS建议开(核2, 0x18)", &tmp.localPrefetch, CFG_PF_COUNT, s_lblPrefetch },
        { "预读提前量槽位", "预读队列深度(1槽/2槽)，内存不足时自动降槽", &tmp.localPrefetchSlots, CFG_PF_SLOT_COUNT, s_lblPfSlot },
        { "FS 共享优先级", "归档/全局FS/单文件句柄共享：0默认，1~3逐步提权", &tmp.localFsPrioIdx, CFG_FS_PRIO_COUNT, s_lblFsPrio },
        { "安装刷新节流", "1s定期刷新；不刷新仅结束/报错/取消时刷(保留B取消)", &tmp.localRefreshIdx, CFG_REF_COUNT, s_lblRefresh },
    };
    cfg_item_t netItems[] = {
        { "滴答打点(调试)", "开启后在收包/写盘/等队列/刷屏打点显示阶段耗时", &tmp.netPerfDebug, 2, s_lblBool },
        { "soc 缓冲池", "网络协议栈总池(1M~4M，默认2M)，保存后重启生效", &tmp.netSocBufIdx, CFG_SOC_COUNT, s_lblSocBuf },
        { "Socket 收发缓冲", "SO_RCVBUF/SO_SNDBUF(16K/32K，默认32K避开64K坑)", &tmp.netSockBufIdx, CFG_SOCK_COUNT, s_lblSockBuf },
        { "LocalSend 接收缓冲", "LocalSend 内部 HTTP 读缓冲 LS_RX_BUF_SIZE(32K~128K)", &tmp.netLsRxBufIdx, CFG_LSRX_COUNT, s_lblLsRx },
        { "网络流转单块", "传输引擎单个槽位的数据块大小(128K~2M)", &tmp.netBlkIdx, CFG_NBLK_COUNT, s_lblNetBlk },
        { "传输引擎槽位数", "0槽为直通；分配失败按32/24/16/8/4/2/0自动回落", &tmp.netSlotsIdx, CFG_NSLOT_COUNT, s_lblNetSlots },
        { "合批写入上限", "合并连续槽位批量写盘上限(关闭/512K~4M)", &tmp.netBatchIdx, CFG_NBATCH_COUNT, s_lblNetBatch },
        { "Bridge zlib压缩", "CIA Bridge HTTP压缩开关(需电脑端支持gzip响应)", &tmp.netBridgeZlib, 2, s_lblZlibMode },
        { "zlib 输入缓冲", "开启zlib时的zIn解压输入缓冲大小(16K~256K)", &tmp.netZlibInIdx, CFG_ZIN_COUNT, s_lblZlibIn },
    };

    const int localCnt = (int)(sizeof(localItems) / sizeof(localItems[0]));
    const int netCnt   = (int)(sizeof(netItems) / sizeof(netItems[0]));

    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);

    int tab = 0; /* 0: 本地块, 1: 网络块 */
    int cur = 0;
    bool needTop = true, needBot = true;
    char statusMsg[80] = "调整后按 [A] 保存，按 [B/SELECT] 返回";

    while(aptMainLoop()) {
        hidScanInput();
        u32 d = hidKeysDown();
        cfg_item_t* items = (tab == 0) ? localItems : netItems;
        int cnt = (tab == 0) ? localCnt : netCnt;

        if(d & (KEY_B | KEY_SELECT)) break;
        if(d & (KEY_L | KEY_R)) {
            tab = 1 - tab;
            cur = 0;
            needTop = true; needBot = true;
        }
        if(d & KEY_UP) {
            cur = (cur - 1 + cnt) % cnt;
            needTop = true; needBot = true;
        }
        if(d & KEY_DOWN) {
            cur = (cur + 1) % cnt;
            needTop = true; needBot = true;
        }
        if(d & KEY_LEFT) {
            u8* p = items[cur].fieldPtr;
            *p = (u8)((*p + items[cur].count - 1) % items[cur].count);
            snprintf(statusMsg, sizeof(statusMsg), "已修改（未保存），按 [A] 保存生效");
            needTop = true; needBot = true;
        }
        if(d & KEY_RIGHT) {
            u8* p = items[cur].fieldPtr;
            *p = (u8)((*p + 1) % items[cur].count);
            snprintf(statusMsg, sizeof(statusMsg), "已修改（未保存），按 [A] 保存生效");
            needTop = true; needBot = true;
        }
        if(d & KEY_Y) {
            settings_fill_defaults(&tmp);
            snprintf(statusMsg, sizeof(statusMsg), "已重置为当前机型推荐默认值（按A保存）");
            needTop = true; needBot = true;
        }
        if(d & KEY_A) {
            g_settings = tmp;
            if(settings_save()) {
                savedAny = true;
                sound_play_ok();
                snprintf(statusMsg, sizeof(statusMsg), "已保存并生效！可继续调整或按 [B/SEL] 返回");
                needTop = true; needBot = true;
            } else {
                sound_play_err();
                snprintf(statusMsg, sizeof(statusMsg), "保存配置文件失败，请检查 SD 卡");
                needBot = true;
            }
        }

        if(needTop || needBot) {
            needTop = false; needBot = false;
            items = (tab == 0) ? localItems : netItems;
            cnt = (tab == 0) ? localCnt : netCnt;

            {
                fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(16, 20, 28));
                fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(36, 78, 130));
                font12_draw_text(GFX_TOP, 10, 6, 220, RGB8(255, 255, 255), "性能与调优设置");
                fb_draw_topbar_status();

                fb_fill_rect(GFX_TOP, 10, 28, 186, 18, tab == 0 ? RGB8(59, 130, 246) : RGB8(28, 34, 48));
                fb_draw_rect_outline(GFX_TOP, 10, 28, 186, 18, tab == 0 ? RGB8(147, 197, 253) : RGB8(58, 68, 90));
                font12_draw_text(GFX_TOP, 44, 31, 140, RGB8(255, 255, 255), "本地 CIA 安装 (L)");

                fb_fill_rect(GFX_TOP, 204, 28, 186, 18, tab == 1 ? RGB8(16, 135, 100) : RGB8(28, 34, 48));
                fb_draw_rect_outline(GFX_TOP, 204, 28, 186, 18, tab == 1 ? RGB8(110, 231, 183) : RGB8(58, 68, 90));
                font12_draw_text(GFX_TOP, 248, 31, 140, RGB8(255, 255, 255), "网络传输 (R)");

                for(int i = 0; i < cnt; i++) {
                    int y = 50 + i * 20;
                    bool sel = (i == cur);
                    if(sel) fb_fill_rect(GFX_TOP, 8, y - 2, 384, 18, RGB8(37, 62, 105));
                    font12_draw_text(GFX_TOP, 14, y, 165, sel ? RGB8(255, 255, 255) : RGB8(215, 225, 238), items[i].name);

                    u8 val = *(items[i].fieldPtr);
                    char vbuf[48];
                    snprintf(vbuf, sizeof(vbuf), "< %s >", items[i].labels[val]);
                    font12_draw_text(GFX_TOP, 182, y, 130, sel ? RGB8(134, 239, 172) : RGB8(147, 197, 253), vbuf);
                    draw_slider_bar(318, y + 4, 68, (int)val, items[i].count, sel);
                }
            }

            {
                u32 memUsed = 0, memFree = 0;
                settings_get_heap_mem(&memUsed, &memFree, NULL);

                fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));
                fb_fill_rect(GFX_BOTTOM, 10, 10, 300, 44, RGB8(26, 32, 46));
                fb_draw_rect_outline(GFX_BOTTOM, 10, 10, 300, 44, RGB8(52, 64, 88));
                char sysLine[128];
                snprintf(sysLine, sizeof(sysLine),
                    "机型: %s   CPU限制: 30%%\n应用内存: 已用 %.1f / 剩余 %.1f MiB",
                    n3ds ? "New 3DS (804MHz)" : "Old 3DS",
                    memUsed / 1048576.0, memFree / 1048576.0);
                font12_draw_text(GFX_BOTTOM, 16, 16, 288, RGB8(147, 197, 253), sysLine);

                fb_fill_rect(GFX_BOTTOM, 10, 62, 300, 74, RGB8(26, 32, 46));
                fb_draw_rect_outline(GFX_BOTTOM, 10, 62, 300, 74, RGB8(52, 64, 88));
                font12_draw_text(GFX_BOTTOM, 16, 68, 288, RGB8(253, 186, 116), items[cur].name);
                font12_draw_text(GFX_BOTTOM, 16, 86, 288, RGB8(226, 232, 240), items[cur].desc);

                font12_draw_text(GFX_BOTTOM, 12, 146, 296, RGB8(134, 239, 172), statusMsg);

                font12_draw_text(GFX_BOTTOM, 12, 174, 296, RGB8(148, 163, 184),
                    "[上/下] 选项   [左/右] 调档   [L/R] 切分页\n"
                    "[Y] 恢复推荐默认   [A] 保存(不退出)\n"
                    "[B / SELECT] 返回上一界面");
            }

            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();
    }

    return savedAny;
}
'''


def patch_ops(filename: str, ops: list):
    p = SRC / filename
    if not p.exists():
        print(f"[错误] 找不到文件: {p}")
        sys.exit(1)
    text = p.read_text(encoding="utf-8")
    changed = False
    for desc, already, old, new in ops:
        if already and already in text:
            print(f"  [跳过] {filename}: {desc} (已存在)")
            continue
        if old not in text:
            print(f"[错误] {filename} 未找到锚点 ({desc}):\n---\n{old}\n---")
            sys.exit(1)
        text = text.replace(old, new, 1)
        changed = True
        print(f"  [更新] {filename}: {desc}")
    if changed:
        p.write_text(text, encoding="utf-8")


def main():
    # 1. 写入解耦目录选单模块 + 更新 settings.h/c
    (SRC / "dir_picker.h").write_text(DIR_PICKER_H.lstrip("\n"), encoding="utf-8")
    (SRC / "dir_picker.c").write_text(DIR_PICKER_C.lstrip("\n"), encoding="utf-8")
    (SRC / "settings.h").write_text(SETTINGS_H.lstrip("\n"), encoding="utf-8")
    (SRC / "settings.c").write_text(SETTINGS_C.lstrip("\n"), encoding="utf-8")
    print("[写入] source/dir_picker.h / dir_picker.c / settings.h / settings.c")

    # 2. 更新 cia_browser.c：单块名称表收口回 5 档 (128K~2M)
    patch_ops("cia_browser.c", [
        (
            "单块名称表收口回 128K~2M",
            '"128K", "256K", "512K", "1M", "2M"\n};',
            '    "128K", "256K", "512K", "1M", "2M", "4M", "8M"',
            '    "128K", "256K", "512K", "1M", "2M"',
        ),
    ])

    # 3. 更新 localsend_srv.c：接入公共 dir_picker
    patch_ops("localsend_srv.c", [
        (
            "引入 dir_picker.h",
            '#include "dir_picker.h"',
            '#include "settings.h"',
            '#include "settings.h"\n#include "dir_picker.h"',
        ),
        (
            "启动加载目录改用 dir_picker_load_current",
            "dir_picker_load_current(c->saveDir, sizeof(c->saveDir));",
            "load_dir(c);",
            "dir_picker_load_current(c->saveDir, sizeof(c->saveDir));",
        ),
        (
            "KEY_X 改用 dir_picker_run",
            "dir_picker_run(c->saveDir, sizeof(c->saveDir))",
            "dir_swkbd(c);",
            "dir_picker_run(c->saveDir, sizeof(c->saveDir));",
        ),
    ])

    # 4. 更新 bridge_srv.c：接入 dir_picker + [X] 选目录 + [Y] 切 CIA 安装/仅保存模式
    patch_ops("bridge_srv.c", [
        (
            "引入 dir_picker.h",
            '#include "dir_picker.h"',
            '#include "settings.h"',
            '#include "settings.h"\n#include "dir_picker.h"',
        ),
        (
            "br_ctx_t 增加 ciaInstallMode 字段",
            "ciaInstallMode;",
            "volatile bool running, cancelTransfer, useZlib, batchActive;",
            "volatile bool running, cancelTransfer, useZlib, batchActive, ciaInstallMode;",
        ),
        (
            "bridge_fetch_one 判定接入 c->ciaInstallMode",
            "bool isCia = c->ciaInstallMode && cia_ends_with_ext(name), ok = true, zDone = false;",
            "bool isCia = cia_ends_with_ext(name), ok = true, zDone = false;",
            "bool isCia = c->ciaInstallMode && cia_ends_with_ext(name), ok = true, zDone = false;",
        ),
        (
            "启动初始化 ciaInstallMode 并调用公共目录加载",
            "c->ciaInstallMode = true;",
            "c->running = true; c->tcpSock = c->udpSock = -1; c->useZlib = (g_settings.netBridgeZlib != 0);",
            "c->running = true; c->ciaInstallMode = true; c->tcpSock = c->udpSock = -1; c->useZlib = (g_settings.netBridgeZlib != 0);",
        ),
        (
            "启动目录加载改用 dir_picker_load_current",
            "dir_picker_load_current(c->saveDir, sizeof(c->saveDir));",
            "br_load_dir(c);",
            "dir_picker_load_current(c->saveDir, sizeof(c->saveDir));",
        ),
        (
            "顶屏显示保存目录与 CIA 安装/仅保存模式",
            '"地址: %s:%d   目录: %s\\n"',
            '"地址: %s:%d   zlib: %s (zIn:%luK)\\n"\n                "状态: %s\\n"',
            '"地址: %s:%d   目录: %s\\n"\n                "状态: %s   [CIA:%s]  zlib:%s(%luK)\\n"',
        ),
        (
            "顶屏 snprintf 参数对齐目录与 CIA 模式",
            'c->saveDir,\n                c->tele.active ? c->tele.statusText : c->idleStatus, c->ciaInstallMode ? "自动安装" : "仅保存",',
            'c->ipStr, BR_TCP_PORT, c->useZlib ? "开" : "关", (unsigned long)_zInK,\n                c->tele.active ? c->tele.statusText : c->idleStatus,',
            'c->ipStr, BR_TCP_PORT, c->saveDir,\n                c->tele.active ? c->tele.statusText : c->idleStatus, c->ciaInstallMode ? "自动安装" : "仅保存", c->useZlib ? "开" : "关", (unsigned long)_zInK,',
        ),
        (
            "下屏按键提示更新为 [X]选目录 [Y]切CIA模式 [SEL]设置 [B]取消/返回",
            '"[X]选目录 [Y]切CIA模式 [SEL]设置 [B]取消/返回"',
            '"[X]zlib [SEL]设置 [B]取消/返回 [START]退出"',
            '"[X]选目录 [Y]切CIA模式 [SEL]设置 [B]取消/返回"',
        ),
    ])

    # 用正则替换 bridge_srv.c 中 KEY_X 行（兼容 botSync / needBot）
    bp = SRC / "bridge_srv.c"
    bt = bp.read_text(encoding="utf-8")
    if "dir_picker_run(c->saveDir, sizeof(c->saveDir))" not in bt:
        bt2, n = re.subn(
            r'if\(!c->tele\.active && \(down & KEY_X\)\) \{[^}]+\}',
            'if(!c->tele.active && (down & KEY_X)) { dir_picker_run(c->saveDir, sizeof(c->saveDir)); needDraw = true; botSync = 2; }\n'
            '        if(!c->tele.active && (down & KEY_Y)) { c->ciaInstallMode = !c->ciaInstallMode; br_log(c, c->ciaInstallMode ? "[模式] CIA自动安装" : "[模式] 仅保存文件(不安装)"); needDraw = true; }',
            bt,
            count=1,
        )
        if n != 1:
            print("[错误] bridge_srv.c 未匹配到 KEY_X 锚点")
            sys.exit(1)
        bp.write_text(bt2, encoding="utf-8")
        print("  [更新] bridge_srv.c: [X] 选目录，[Y] 切 CIA 安装/仅保存模式")

    print("\n[完成] v5 更新完毕，请执行 make 编译验证。")


if __name__ == "__main__":
    main()

