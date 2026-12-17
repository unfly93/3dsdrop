#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LocalSend 3DS Lite - 调优微调补丁：
1. 移除线程优先级滑块，固定默认 0x18
2. 本地单块缓冲新增 4M 档 (128K ~ 4M)
3. Socket 收发缓冲移除 64K，保留 16K / 32K (默认 32K)
4. 网络块 (LocalSend / Bridge / Web) 新增滴答打点 (收包/写盘/等队列/刷屏)
用法:
    cd /home/repos/localsend3ds-lite
    python3 apply_tune_v2.py
    make
"""

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent
SRC = ROOT / "source"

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

/* 本地单块缓冲 (6档): 0:128K / 1:256K / 2:512K / 3:1M / 4:2M / 5:4M */
enum {
    CFG_LBLK_128K = 0,
    CFG_LBLK_256K = 1,
    CFG_LBLK_512K = 2,
    CFG_LBLK_1M   = 3,
    CFG_LBLK_2M   = 4,
    CFG_LBLK_4M   = 5,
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

/* soc 缓冲池大小 (2档, 重启生效): 0:1M / 1:2M */
enum {
    CFG_SOC_1M = 0,
    CFG_SOC_2M = 1,
    CFG_SOC_COUNT
};

/* Socket 收发缓冲 (2档): 0:16K / 1:32K（移除 64K 避开 soc:u 异常） */
enum {
    CFG_SOCK_16K = 0,
    CFG_SOCK_32K = 1,
    CFG_SOCK_COUNT
};

/* 网络流转单块大小 (3档): 0:128K / 1:256K / 2:512K */
enum {
    CFG_NBLK_128K = 0,
    CFG_NBLK_256K = 1,
    CFG_NBLK_512K = 2,
    CFG_NBLK_COUNT
};

/* 传输引擎槽位数量 (5档): 0:0槽(单次/直通) / 1:2槽 / 2:4槽 / 3:8槽 / 4:16槽 */
enum {
    CFG_NSLOT_0  = 0,
    CFG_NSLOT_2  = 1,
    CFG_NSLOT_4  = 2,
    CFG_NSLOT_8  = 3,
    CFG_NSLOT_16 = 4,
    CFG_NSLOT_COUNT
};

/* 传输引擎合批上限 (4档): 0:关闭 / 1:512K / 2:1M / 3:2M */
enum {
    CFG_NBATCH_OFF  = 0,
    CFG_NBATCH_512K = 1,
    CFG_NBATCH_1M   = 2,
    CFG_NBATCH_2M   = 3,
    CFG_NBATCH_COUNT
};

/* zlib 输入缓冲 zIn (3档): 0:16K / 1:32K / 2:64K */
enum {
    CFG_ZIN_16K = 0,
    CFG_ZIN_32K = 1,
    CFG_ZIN_64K = 2,
    CFG_ZIN_COUNT
};

/* ================= 档位数值表 ================= */
extern const u32 g_cfgLocalBlkBytes[CFG_LBLK_COUNT];
extern const u32 g_cfgPrefetchSlots[CFG_PF_SLOT_COUNT];
extern const s32 g_cfgFsPrioVals[CFG_FS_PRIO_COUNT];
extern const u32 g_cfgRefreshMs[CFG_REF_COUNT];

extern const u32 g_cfgSocBufBytes[CFG_SOC_COUNT];
extern const u32 g_cfgSockBufBytes[CFG_SOCK_COUNT];
extern const u32 g_cfgNetBlkBytes[CFG_NBLK_COUNT];
extern const u32 g_cfgNetSlotCounts[CFG_NSLOT_COUNT];
extern const u32 g_cfgNetBatchBytes[CFG_NBATCH_COUNT];
extern const u32 g_cfgZlibInBytes[CFG_ZIN_COUNT];

/* ================= 全局配置结构体（与落盘字段一一对应） ================= */
typedef struct {
    /* 本地块（本地 CIA 安装） */
    u8 localPerfDebug;     /* 0:关 / 1:开（调试打点） */
    u8 localBlkIdx;        /* 0..5 -> 128K..4M */
    u8 localDblBuf;        /* 0:关 / 1:开 */
    u8 localPrefetch;      /* 0:关(同步读) / 1:开(New3DS核2) */
    u8 localPrefetchSlots; /* 0:1槽 / 1:2槽 */
    u8 localFsPrioIdx;     /* 0..3 -> 默认/-8/-16/-24 */
    u8 localRefreshIdx;    /* 0:1s / 1:不刷新 */

    /* 网络块 */
    u8 netPerfDebug;       /* 0:关 / 1:开（网络调试打点） */
    u8 netSocBufIdx;       /* 0:1M / 1:2M（重启生效） */
    u8 netSockBufIdx;      /* 0:16K / 1:32K */
    u8 netBlkIdx;          /* 0:128K / 1:256K / 2:512K */
    u8 netSlotsIdx;        /* 0:0槽直通 / 1:2 / 2:4 / 3:8 / 4:16 */
    u8 netBatchIdx;        /* 0:关 / 1:512K / 2:1M / 3:2M */
    u8 netBridgeZlib;      /* 0:关(直通) / 1:开(zlib) */
    u8 netZlibInIdx;       /* 0:16K / 1:32K / 2:64K */
} app_settings_t;

extern app_settings_t g_settings;

void settings_fill_defaults(app_settings_t* cfg);
void settings_clamp(app_settings_t* cfg);
void settings_init(void);
bool settings_save(void);
void settings_get_heap_mem(u32* outUsed, u32* outFree, u32* outTotal);

/* 统一设置菜单（SELECT 调出），返回 true 表示用户保存了新配置 */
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
    128 * 1024, 256 * 1024, 512 * 1024, 1024 * 1024, 2 * 1024 * 1024, 4 * 1024 * 1024
};
const u32 g_cfgPrefetchSlots[CFG_PF_SLOT_COUNT] = { 1, 2 };
/* 0=默认/不干预, 1..3=逐步提高 FS 优先级 */
const s32 g_cfgFsPrioVals[CFG_FS_PRIO_COUNT] = { 0, -8, -16, -24 };
const u32 g_cfgRefreshMs[CFG_REF_COUNT] = { 1000, 0 };

const u32 g_cfgSocBufBytes[CFG_SOC_COUNT] = { 1024 * 1024, 2 * 1024 * 1024 };
const u32 g_cfgSockBufBytes[CFG_SOCK_COUNT] = { 16 * 1024, 32 * 1024 };
const u32 g_cfgNetBlkBytes[CFG_NBLK_COUNT] = { 128 * 1024, 256 * 1024, 512 * 1024 };
const u32 g_cfgNetSlotCounts[CFG_NSLOT_COUNT] = { 0, 2, 4, 8, 16 };
const u32 g_cfgNetBatchBytes[CFG_NBATCH_COUNT] = { 0, 512 * 1024, 1024 * 1024, 2 * 1024 * 1024 };
const u32 g_cfgZlibInBytes[CFG_ZIN_COUNT] = { 16 * 1024, 32 * 1024, 64 * 1024 };

/* ================= 显示标签表 ================= */
static const char* const s_lblBool[2]                  = { "关", "开" };
static const char* const s_lblLocalBlk[CFG_LBLK_COUNT] = { "128K", "256K", "512K", "1M", "2M", "4M" };
static const char* const s_lblPrefetch[CFG_PF_COUNT]   = { "关(同步读)", "开(后台核2)" };
static const char* const s_lblPfSlot[CFG_PF_SLOT_COUNT]= { "1槽", "2槽" };
static const char* const s_lblFsPrio[CFG_FS_PRIO_COUNT]= { "默认", "适度(-8)", "较高(-16)", "极限(-24)" };
static const char* const s_lblRefresh[CFG_REF_COUNT]   = { "1s", "不刷新" };

static const char* const s_lblSocBuf[CFG_SOC_COUNT]    = { "1M", "2M" };
static const char* const s_lblSockBuf[CFG_SOCK_COUNT]  = { "16K", "32K" };
static const char* const s_lblNetBlk[CFG_NBLK_COUNT]   = { "128K", "256K", "512K" };
static const char* const s_lblNetSlots[CFG_NSLOT_COUNT]= { "0槽(直通)", "2槽", "4槽", "8槽", "16槽" };
static const char* const s_lblNetBatch[CFG_NBATCH_COUNT]= { "关闭", "512K", "1M", "2M" };
static const char* const s_lblZlibMode[2]              = { "关(直通)", "开(zlib)" };
static const char* const s_lblZlibIn[CFG_ZIN_COUNT]    = { "16K", "32K", "64K" };

app_settings_t g_settings;

extern char* fake_heap_start;
extern char* fake_heap_end;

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
    cfg->localBlkIdx        = n3ds ? CFG_LBLK_2M : CFG_LBLK_1M;
    cfg->localDblBuf        = 1;
    cfg->localPrefetch      = n3ds ? CFG_PF_CORE2 : CFG_PF_OFF;
    cfg->localPrefetchSlots = CFG_PF_SLOT_1;
    cfg->localFsPrioIdx     = n3ds ? CFG_FS_PRIO_HIGH : CFG_FS_PRIO_MOD;
    cfg->localRefreshIdx    = CFG_REF_1S;

    cfg->netPerfDebug       = 0;
    cfg->netSocBufIdx       = n3ds ? CFG_SOC_2M : CFG_SOC_1M;
    cfg->netSockBufIdx      = CFG_SOCK_32K;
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

/* ================= 统一设置菜单（SELECT 调出） ================= */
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
        { "单块缓冲大小", "本地安装单块(128K~4M)，内存不足自动逐级回落", &tmp.localBlkIdx, CFG_LBLK_COUNT, s_lblLocalBlk },
        { "双缓冲模式", "开启后分配双缓冲重叠读写，内存吃紧先退单缓冲", &tmp.localDblBuf, 2, s_lblBool },
        { "预读线程", "Old3DS建议关(同步读)；New3DS建议开(核2, 0x18)", &tmp.localPrefetch, CFG_PF_COUNT, s_lblPrefetch },
        { "预读提前量槽位", "预读缓冲深度：1槽省内存，2槽平滑SD偶发抖动", &tmp.localPrefetchSlots, CFG_PF_SLOT_COUNT, s_lblPfSlot },
        { "FS 共享优先级", "归档/全局FS/单文件句柄共享：0默认，1~3逐步提权", &tmp.localFsPrioIdx, CFG_FS_PRIO_COUNT, s_lblFsPrio },
        { "安装刷新节流", "1s定期刷新；不刷新仅结束/报错/取消时刷(保留B取消)", &tmp.localRefreshIdx, CFG_REF_COUNT, s_lblRefresh },
    };
    cfg_item_t netItems[] = {
        { "滴答打点(调试)", "开启后在收包/写盘/等队列/刷屏打点显示阶段耗时", &tmp.netPerfDebug, 2, s_lblBool },
        { "soc 缓冲池", "网络协议栈总池大小(1M/2M)，保存后重启程序生效", &tmp.netSocBufIdx, CFG_SOC_COUNT, s_lblSocBuf },
        { "Socket 收发缓冲", "SO_RCVBUF/SO_SNDBUF(16K/32K，默认32K避开64K坑)", &tmp.netSockBufIdx, CFG_SOCK_COUNT, s_lblSockBuf },
        { "网络流转单块", "传输引擎单个槽位的数据块大小(128K/256K/512K)", &tmp.netBlkIdx, CFG_NBLK_COUNT, s_lblNetBlk },
        { "传输引擎槽位数", "0槽为单次直通；分配失败按16/8/4/2/0自动回落", &tmp.netSlotsIdx, CFG_NSLOT_COUNT, s_lblNetSlots },
        { "合批写入上限", "合并连续槽位批量写盘上限，0为关闭合批写入", &tmp.netBatchIdx, CFG_NBATCH_COUNT, s_lblNetBatch },
        { "Bridge zlib压缩", "CIA Bridge传输是否启用zlib压缩，带宽足建议直通", &tmp.netBridgeZlib, 2, s_lblZlibMode },
        { "zlib 输入缓冲", "开启zlib时的zIn解压输入缓冲大小(16K/32K/64K)", &tmp.netZlibInIdx, CFG_ZIN_COUNT, s_lblZlibIn },
    };

    const int localCnt = (int)(sizeof(localItems) / sizeof(localItems[0]));
    const int netCnt   = (int)(sizeof(netItems) / sizeof(netItems[0]));

    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);

    int tab = 0; /* 0: 本地块, 1: 网络块 */
    int cur = 0;
    bool needTop = true, needBot = true;
    char statusMsg[64] = "调整后按 [A] 保存并立即生效";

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
                break;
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
                    int y = 52 + i * 22;
                    bool sel = (i == cur);
                    if(sel) fb_fill_rect(GFX_TOP, 8, y - 2, 384, 20, RGB8(37, 62, 105));
                    font12_draw_text(GFX_TOP, 14, y + 1, 165, sel ? RGB8(255, 255, 255) : RGB8(215, 225, 238), items[i].name);

                    u8 val = *(items[i].fieldPtr);
                    char vbuf[48];
                    snprintf(vbuf, sizeof(vbuf), "< %s >", items[i].labels[val]);
                    font12_draw_text(GFX_TOP, 182, y + 1, 130, sel ? RGB8(134, 239, 172) : RGB8(147, 197, 253), vbuf);
                    draw_slider_bar(318, y + 5, 68, (int)val, items[i].count, sel);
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
                    "[Y] 恢复推荐默认   [A] 保存并立即生效\n"
                    "[B / SELECT] 取消并返回");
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
    # 1. 重写 settings.h / settings.c
    (SRC / "settings.h").write_text(SETTINGS_H.lstrip("\n"), encoding="utf-8")
    (SRC / "settings.c").write_text(SETTINGS_C.lstrip("\n"), encoding="utf-8")
    print("[写入] source/settings.h / settings.c (4M档、去0x14/线程滑块、Socket 16K/32K、网络打点开关)")

    # 2. 更新 transfer_engine.h / transfer_engine.c（加入网络滴答打点字段与写盘/等队列打点）
    patch_ops("transfer_engine.h", [
        (
            "te_telemetry_t 增加网络滴答打点字段",
            "u64 recvTicks;",
            "    u32 installedCount;\n    u32 savedCount;\n} te_telemetry_t;",
            "    u32 installedCount;\n    u32 savedCount;\n    u64 recvTicks;\n    u64 writeTicks;\n    u64 waitTicks;\n    u64 drawTicks;\n} te_telemetry_t;",
        ),
    ])

    patch_ops("transfer_engine.c", [
        (
            "write_block_sync 统计写盘/写AM耗时",
            "s->tele->writeTicks +=",
            '''        u32 w = 0;
        Result res = FSFILE_Write(s->dstHandle, &w, s->writeOffset + done, data + done, len - done, 0);''',
            '''        u32 w = 0;
        u64 _wk0 = svcGetSystemTick();
        Result res = FSFILE_Write(s->dstHandle, &w, s->writeOffset + done, data + done, len - done, 0);
        if(s->tele) s->tele->writeTicks += (svcGetSystemTick() - _wk0);''',
        ),
        (
            "te_session_begin_ex 重置网络滴答计数",
            "tele->recvTicks = 0;",
            "        tele->queueUsed = 0; tele->queueSlots = 0; tele->waitFullCount = 0; tele->active = true;",
            "        tele->queueUsed = 0; tele->queueSlots = 0; tele->waitFullCount = 0;\n"
            "        tele->recvTicks = 0; tele->writeTicks = 0; tele->waitTicks = 0; tele->drawTicks = 0;\n"
            "        tele->active = true;",
        ),
        (
            "te_session_acquire_slot 统计等队列耗时",
            "s->tele->waitTicks +=",
            '''        if(s->tele) s->tele->waitFullCount++;
        CondVar_WaitTimeout(&s->notFull, &s->lock, 25 * 1000 * 1000LL);''',
            '''        if(s->tele) s->tele->waitFullCount++;
        u64 _wt0 = svcGetSystemTick();
        CondVar_WaitTimeout(&s->notFull, &s->lock, 25 * 1000 * 1000LL);
        if(s->tele) s->tele->waitTicks += (svcGetSystemTick() - _wt0);''',
        ),
    ])

    # 3. 更新 cia_browser.c（4M 名称 + 移除线程优先级滑块固定默认 0x18）
    patch_ops("cia_browser.c", [
        (
            "单块名称表补齐 4M",
            '"128K", "256K", "512K", "1M", "2M", "4M"',
            '    "128K", "256K", "512K", "1M", "2M"',
            '    "128K", "256K", "512K", "1M", "2M", "4M"',
        ),
        (
            "移除 localThPrioIdx 读取",
            "/* 线程优先级固定默认 0x18 */",
            "    int thPrioIdx = (g_settings.localThPrioIdx < CFG_TH_PRIO_COUNT) ? g_settings.localThPrioIdx : 0;",
            "    /* 线程优先级固定默认 0x18 */",
        ),
        (
            "主线程优先级默认 0x18",
            "s32 targetThPrio = 0x18;",
            "    s32 targetThPrio = g_cfgThPrioVals[thPrioIdx];\n"
            "    if(thPrioIdx != CFG_TH_PRIO_DEFAULT && R_SUCCEEDED(svcGetThreadPriority(&origThPrio, CUR_THREAD_HANDLE))) {\n"
            "        if(R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, targetThPrio))) restThPrio = true;\n"
            "    }",
            "    s32 targetThPrio = 0x18;\n"
            "    if(R_SUCCEEDED(svcGetThreadPriority(&origThPrio, CUR_THREAD_HANDLE)) && origThPrio != targetThPrio) {\n"
            "        if(R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, targetThPrio))) restThPrio = true;\n"
            "    }",
        ),
        (
            "预读线程固定 0x18（失败回落 0x30）",
            "pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, 0x18, 2, false);",
            '''                s32 spawnPrio = targetThPrio;
                pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, spawnPrio, 2, false);
                if(!pfTh && spawnPrio < 0x18) {
                    spawnPrio = 0x18;
                    pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, spawnPrio, 2, false);
                    if(pfTh) fb_report_add(&rep, "预读优先级->0x18");
                }
                if(!pfTh && spawnPrio < 0x30) {
                    spawnPrio = 0x30;
                    pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, spawnPrio, 2, false);
                    if(pfTh) fb_report_add(&rep, "预读优先级->0x30");
                }''',
            '''                pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, 0x18, 2, false);
                if(!pfTh) {
                    pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, 0x30, 2, false);
                    if(pfTh) fb_report_add(&rep, "预读优先级->0x30");
                }''',
        ),
    ])

    # 4. 更新 localsend_srv.c（收包/刷屏打点 + 顶屏与结束日志显示）
    patch_ops("localsend_srv.c", [
        (
            "CIA 头预读计入 recvTicks",
            "u64 initRecvTicks = 0;",
            '''        u32 reqBlk = te_get_block_size();
        if(isCia) {
            while(reqBlk >= 128 * 1024 && !initBuf) {
                initBuf = (u8*)memalign(0x1000, reqBlk);
                if(!initBuf) reqBlk /= 2;
            }
            if(!initBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
            while(initLen < reqBlk && c->running) {
                int r = br_read(&br, initBuf + initLen, reqBlk - initLen);
                if(r > 0) initLen += (u32)r; else if(r == 0) break;
                else { ok = false; snprintf(errDetail, sizeof(errDetail), "Recv CIA hdr failed"); break; }
            }''',
            '''        u32 reqBlk = te_get_block_size();
        u64 initRecvTicks = 0;
        if(isCia) {
            while(reqBlk >= 128 * 1024 && !initBuf) {
                initBuf = (u8*)memalign(0x1000, reqBlk);
                if(!initBuf) reqBlk /= 2;
            }
            if(!initBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
            while(initLen < reqBlk && c->running) {
                u64 _rk0 = svcGetSystemTick();
                int r = br_read(&br, initBuf + initLen, reqBlk - initLen);
                initRecvTicks += (svcGetSystemTick() - _rk0);
                if(r > 0) initLen += (u32)r; else if(r == 0) break;
                else { ok = false; snprintf(errDetail, sizeof(errDetail), "Recv CIA hdr failed"); break; }
            }''',
        ),
        (
            "te_session_begin 后累加 initRecvTicks",
            "if(ok) c->tele.recvTicks += initRecvTicks;",
            "        if(ok) ok = te_session_begin(&sess, &c->tele, target->name, c->saveDir, totalSize, initBuf, initLen, errDetail, sizeof(errDetail));",
            "        if(ok) ok = te_session_begin(&sess, &c->tele, target->name, c->saveDir, totalSize, initBuf, initLen, errDetail, sizeof(errDetail));\n"
            "        if(ok) c->tele.recvTicks += initRecvTicks;",
        ),
        (
            "主循环收包计入 recvTicks",
            "c->tele.recvTicks += (svcGetSystemTick() - _rk0);",
            '''            while(chunkLen < sessBlk && c->running && !c->cancelTransfer) {
                int r = br_read(&br, slotBuf + chunkLen, sessBlk - chunkLen);''',
            '''            while(chunkLen < sessBlk && c->running && !c->cancelTransfer) {
                u64 _rk0 = svcGetSystemTick();
                int r = br_read(&br, slotBuf + chunkLen, sessBlk - chunkLen);
                c->tele.recvTicks += (svcGetSystemTick() - _rk0);''',
        ),
        (
            "结束日志附带网络打点汇总",
            "if(g_settings.netPerfDebug) {\n            snprintf(lmsg, sizeof(lmsg), \"[打点]",
            '        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); ls_log(c, lmsg); }',
            '        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); ls_log(c, lmsg); }\n'
            '        if(g_settings.netPerfDebug) {\n'
            '            snprintf(lmsg, sizeof(lmsg), "[打点] %.1fs 收:%.2f 写:%.2f 等:%.2f 刷:%.2f",\n'
            '                c->elapsedMs / 1000.0,\n'
            '                (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,\n'
            '                (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,\n'
            '                (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,\n'
            '                (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);\n'
            '            ls_log(c, lmsg);\n'
            '        }',
        ),
        (
            "刷屏打点开始计时",
            "u64 _dk0 = svcGetSystemTick();",
            "        if(needDraw) {\n            needDraw = false; lastDraw = nowMs;",
            "        if(needDraw) {\n            u64 _dk0 = svcGetSystemTick();\n            needDraw = false; lastDraw = nowMs;",
        ),
        (
            "顶屏显示网络打点行",
            "打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs",
            "            font12_draw_text(GFX_TOP, 12, 32, 376, RGB8(230, 236, 245), t);",
            "            int _ty = font12_draw_text(GFX_TOP, 12, 32, 376, RGB8(230, 236, 245), t);\n"
            "            if(g_settings.netPerfDebug) {\n"
            "                char _pl[128];\n"
            "                snprintf(_pl, sizeof(_pl), \"打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs\",\n"
            "                    (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);\n"
            "                font12_draw_text(GFX_TOP, 12, _ty + 2, 376, RGB8(147, 197, 253), _pl);\n"
            "            }",
        ),
        (
            "刷屏打点结束累加",
            "if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);",
            "            gfxFlushBuffers();\n            gfxSwapBuffers();\n        }\n        gspWaitForVBlank();",
            "            gfxFlushBuffers();\n            gfxSwapBuffers();\n            if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);\n        }\n        gspWaitForVBlank();",
        ),
    ])

    # 5. 更新 bridge_srv.c（收包/解压/刷屏打点 + 顶屏与结束日志显示）
    patch_ops("bridge_srv.c", [
        (
            "CIA 头预读计入 recvTicks",
            "u64 initRecvTicks = 0;",
            "    u32 initLen = 0;\n    if(isCia && !initBuf) ok = false;\n    while(ok && isCia && initLen < reqBlk && c->running && !c->cancelTransfer) {",
            "    u32 initLen = 0;\n    u64 initRecvTicks = 0;\n    if(isCia && !initBuf) ok = false;\n    u64 _irk0 = svcGetSystemTick();\n    while(ok && isCia && initLen < reqBlk && c->running && !c->cancelTransfer) {",
        ),
        (
            "累加 initRecvTicks",
            "if(ok) c->tele.recvTicks += initRecvTicks;",
            "    if(ok) ok = te_session_begin_ex(&sess, &c->tele, name, c->saveDir, expectTot, initBuf, initLen, isCia, errD, sizeof(errD));",
            "    if(isCia) initRecvTicks = svcGetSystemTick() - _irk0;\n"
            "    if(ok) ok = te_session_begin_ex(&sess, &c->tele, name, c->saveDir, expectTot, initBuf, initLen, isCia, errD, sizeof(errD));\n"
            "    if(ok) c->tele.recvTicks += initRecvTicks;",
        ),
        (
            "主循环收包/解压计入 recvTicks",
            "c->tele.recvTicks += (svcGetSystemTick() - _rk0);",
            "        u32 clen = 0; bool eof = false;\n        while(clen < sessBlk && c->running && !c->cancelTransfer) {",
            "        u32 clen = 0; bool eof = false;\n        u64 _rk0 = svcGetSystemTick();\n        while(clen < sessBlk && c->running && !c->cancelTransfer) {",
        ),
        (
            "主循环收包计时收口",
            "c->tele.recvTicks += (svcGetSystemTick() - _rk0);\n        if(c->cancelTransfer)",
            "        if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), \"已取消\"); }",
            "        c->tele.recvTicks += (svcGetSystemTick() - _rk0);\n        if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), \"已取消\"); }",
        ),
        (
            "结束日志附带网络打点汇总",
            "if(g_settings.netPerfDebug) {\n        snprintf(lmsg, sizeof(lmsg), \"[打点]",
            '    if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); br_log(c, lmsg); }',
            '    if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); br_log(c, lmsg); }\n'
            '    if(g_settings.netPerfDebug) {\n'
            '        snprintf(lmsg, sizeof(lmsg), "[打点] %.1fs 收:%.2f 写:%.2f 等:%.2f 刷:%.2f",\n'
            '            c->elapsedMs / 1000.0,\n'
            '            (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,\n'
            '            (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,\n'
            '            (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,\n'
            '            (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);\n'
            '        br_log(c, lmsg);\n'
            '    }',
        ),
        (
            "刷屏打点开始计时",
            "u64 _dk0 = svcGetSystemTick();",
            "        if(needDraw) {\n            needDraw = false; lastDraw = nowMs;",
            "        if(needDraw) {\n            u64 _dk0 = svcGetSystemTick();\n            needDraw = false; lastDraw = nowMs;",
        ),
        (
            "顶屏显示网络打点行",
            "打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs",
            "            font12_draw_text(GFX_TOP, 12, 32, 376, RGB8(230, 236, 245), t);",
            "            int _ty = font12_draw_text(GFX_TOP, 12, 32, 376, RGB8(230, 236, 245), t);\n"
            "            if(g_settings.netPerfDebug) {\n"
            "                char _pl[128];\n"
            "                snprintf(_pl, sizeof(_pl), \"打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs\",\n"
            "                    (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);\n"
            "                font12_draw_text(GFX_TOP, 12, _ty + 2, 376, RGB8(147, 197, 253), _pl);\n"
            "            }",
        ),
        (
            "刷屏打点结束累加",
            "if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);",
            "            gfxFlushBuffers(); gfxSwapBuffers();\n        }\n        gspWaitForVBlank();",
            "            gfxFlushBuffers(); gfxSwapBuffers();\n            if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);\n        }\n        gspWaitForVBlank();",
        ),
    ])

    # 6. 更新 web_srv.c（收包/刷屏打点 + 顶屏与结束日志显示）
    patch_ops("web_srv.c", [
        (
            "CIA 头预读计入 recvTicks",
            "u64 initRecvTicks = 0;",
            "        u32 reqBlk = te_get_block_size();\n        u8* initBuf = NULL; u32 initLen = 0;\n        if(isCia) {",
            "        u32 reqBlk = te_get_block_size();\n        u8* initBuf = NULL; u32 initLen = 0;\n        u64 initRecvTicks = 0, _irk0 = svcGetSystemTick();\n        if(isCia) {",
        ),
        (
            "累加 initRecvTicks",
            "if(ok) c->tele.recvTicks += initRecvTicks;",
            "        if(ok) ok = te_session_begin_ex(&sess, &c->tele, baseName, saveBase, contentLen, initBuf, initLen, isCia, errD, sizeof(errD));",
            "        if(isCia) initRecvTicks = svcGetSystemTick() - _irk0;\n"
            "        if(ok) ok = te_session_begin_ex(&sess, &c->tele, baseName, saveBase, contentLen, initBuf, initLen, isCia, errD, sizeof(errD));\n"
            "        if(ok) c->tele.recvTicks += initRecvTicks;",
        ),
        (
            "主循环收包计入 recvTicks",
            "u64 _rk0 = svcGetSystemTick();",
            "            u32 tc = (rem < sessBlk) ? (u32)rem : sessBlk, clen = 0;\n            while(clen < tc && c->running && !c->cancelTransfer) {",
            "            u32 tc = (rem < sessBlk) ? (u32)rem : sessBlk, clen = 0;\n            u64 _rk0 = svcGetSystemTick();\n            while(clen < tc && c->running && !c->cancelTransfer) {",
        ),
        (
            "主循环收包计时收口",
            "c->tele.recvTicks += (svcGetSystemTick() - _rk0);\n            if(c->cancelTransfer)",
            "            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), \"已取消\"); }",
            "            c->tele.recvTicks += (svcGetSystemTick() - _rk0);\n            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), \"已取消\"); }",
        ),
        (
            "结束日志附带网络打点汇总",
            "if(g_settings.netPerfDebug) {\n            snprintf(lmsg, sizeof(lmsg), \"[打点]",
            '        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); web_log(c, lmsg); }',
            '        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); web_log(c, lmsg); }\n'
            '        if(g_settings.netPerfDebug) {\n'
            '            snprintf(lmsg, sizeof(lmsg), "[打点] %.1fs 收:%.2f 写:%.2f 等:%.2f 刷:%.2f",\n'
            '                c->elapsedMs / 1000.0,\n'
            '                (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,\n'
            '                (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,\n'
            '                (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,\n'
            '                (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);\n'
            '            web_log(c, lmsg);\n'
            '        }',
        ),
        (
            "刷屏打点开始计时",
            "u64 _dk0 = svcGetSystemTick();",
            "        if(needDraw) {\n            needDraw = false; lastDraw = nowMs;",
            "        if(needDraw) {\n            u64 _dk0 = svcGetSystemTick();\n            needDraw = false; lastDraw = nowMs;",
        ),
        (
            "顶屏显示网络打点行",
            "打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs",
            "            font12_draw_text(GFX_TOP, 12, 30, 376, RGB8(230, 236, 245), t);",
            "            int _ty = font12_draw_text(GFX_TOP, 12, 30, 376, RGB8(230, 236, 245), t);\n"
            "            if(g_settings.netPerfDebug) {\n"
            "                char _pl[128];\n"
            "                snprintf(_pl, sizeof(_pl), \"打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs\",\n"
            "                    (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,\n"
            "                    (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);\n"
            "                font12_draw_text(GFX_TOP, 12, _ty + 2, 376, RGB8(147, 197, 253), _pl);\n"
            "            }",
        ),
        (
            "刷屏打点结束累加",
            "if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);",
            "            gfxFlushBuffers();\n            gfxSwapBuffers();\n        }\n        gspWaitForVBlank();",
            "            gfxFlushBuffers();\n            gfxSwapBuffers();\n            if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);\n        }\n        gspWaitForVBlank();",
        ),
    ])

    print("\n[完成] 4 项微调全部写入完毕，请执行 make 编译并上机测试。")


if __name__ == "__main__":
    main()

