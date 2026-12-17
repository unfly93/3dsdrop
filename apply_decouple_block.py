#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LocalSend 3DS Lite - 阶段一：解耦块更新脚本
用法:
    cd /home/repos/localsend3ds-lite
    python3 apply_decouple_block.py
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

/*
 * 线程优先级 (4档)
 * 注意：libctru 中线程优先级数值越小、调度优先级越高（0x18 高于 0x30）
 * 0 = 默认/常规 (0x30)
 * 1 = 标准      (0x24)
 * 2 = 较快      (0x18)
 * 3 = 更高      (0x14)
 */
enum {
    CFG_TH_PRIO_DEFAULT = 0,
    CFG_TH_PRIO_STD     = 1,
    CFG_TH_PRIO_FAST    = 2,
    CFG_TH_PRIO_HIGHER  = 3,
    CFG_TH_PRIO_COUNT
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

/* Socket 收发缓冲 (3档): 0:16K / 1:32K / 2:64K */
enum {
    CFG_SOCK_16K = 0,
    CFG_SOCK_32K = 1,
    CFG_SOCK_64K = 2,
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

/* ================= 档位数值表 & 显示标签 ================= */
extern const u32   g_cfgLocalBlkBytes[CFG_LBLK_COUNT];
extern const u32   g_cfgPrefetchSlots[CFG_PF_SLOT_COUNT];
extern const s32   g_cfgFsPrioVals[CFG_FS_PRIO_COUNT];
extern const s32   g_cfgThPrioVals[CFG_TH_PRIO_COUNT];
extern const u32   g_cfgRefreshMs[CFG_REF_COUNT];

extern const u32   g_cfgSocBufBytes[CFG_SOC_COUNT];
extern const u32   g_cfgSockBufBytes[CFG_SOCK_COUNT];
extern const u32   g_cfgNetBlkBytes[CFG_NBLK_COUNT];
extern const u32   g_cfgNetSlotCounts[CFG_NSLOT_COUNT];
extern const u32   g_cfgNetBatchBytes[CFG_NBATCH_COUNT];
extern const u32   g_cfgZlibInBytes[CFG_ZIN_COUNT];

/* ================= 全局配置结构体（与落盘字段一一对应） ================= */
typedef struct {
    /* 本地块（本地 CIA 安装） */
    u8 localPerfDebug;     /* 0:关 / 1:开（调试打点） */
    u8 localBlkIdx;        /* 0..4 -> 128K..2M */
    u8 localDblBuf;        /* 0:关 / 1:开 */
    u8 localPrefetch;      /* 0:关(同步读) / 1:开(New3DS核2) */
    u8 localPrefetchSlots; /* 0:1槽 / 1:2槽 */
    u8 localFsPrioIdx;     /* 0..3 -> 默认/-8/-16/-24 */
    u8 localThPrioIdx;     /* 0..3 -> 0x30/0x24/0x18/0x14 */
    u8 localRefreshIdx;    /* 0:1s / 1:不刷新 */

    /* 网络块 */
    u8 netSocBufIdx;       /* 0:1M / 1:2M（重启生效） */
    u8 netSockBufIdx;      /* 0:16K / 1:32K / 2:64K */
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
/* libctru 线程优先级数值越小越高: 0=默认(0x30), 1=标准(0x24), 2=较快(0x18), 3=更高(0x14) */
const s32 g_cfgThPrioVals[CFG_TH_PRIO_COUNT] = { 0x30, 0x24, 0x18, 0x14 };
const u32 g_cfgRefreshMs[CFG_REF_COUNT] = { 1000, 0 };

const u32 g_cfgSocBufBytes[CFG_SOC_COUNT] = { 1024 * 1024, 2 * 1024 * 1024 };
const u32 g_cfgSockBufBytes[CFG_SOCK_COUNT] = { 16 * 1024, 32 * 1024, 64 * 1024 };
const u32 g_cfgNetBlkBytes[CFG_NBLK_COUNT] = { 128 * 1024, 256 * 1024, 512 * 1024 };
const u32 g_cfgNetSlotCounts[CFG_NSLOT_COUNT] = { 0, 2, 4, 8, 16 };
const u32 g_cfgNetBatchBytes[CFG_NBATCH_COUNT] = { 0, 512 * 1024, 1024 * 1024, 2 * 1024 * 1024 };
const u32 g_cfgZlibInBytes[CFG_ZIN_COUNT] = { 16 * 1024, 32 * 1024, 64 * 1024 };

/* ================= 显示标签表 ================= */
static const char* const s_lblBool[2]      = { "关", "开" };
static const char* const s_lblLocalBlk[CFG_LBLK_COUNT] = { "128K", "256K", "512K", "1M", "2M" };
static const char* const s_lblPrefetch[CFG_PF_COUNT]   = { "关(同步读)", "开(后台核2)" };
static const char* const s_lblPfSlot[CFG_PF_SLOT_COUNT]= { "1槽", "2槽" };
static const char* const s_lblFsPrio[CFG_FS_PRIO_COUNT]= { "默认", "适度(-8)", "较高(-16)", "极限(-24)" };
static const char* const s_lblThPrio[CFG_TH_PRIO_COUNT]= { "默认(0x30)", "标准(0x24)", "较快(0x18)", "更高(0x14)" };
static const char* const s_lblRefresh[CFG_REF_COUNT]   = { "1s", "不刷新" };

static const char* const s_lblSocBuf[CFG_SOC_COUNT]    = { "1M", "2M" };
static const char* const s_lblSockBuf[CFG_SOCK_COUNT]  = { "16K", "32K", "64K" };
static const char* const s_lblNetBlk[CFG_NBLK_COUNT]   = { "128K", "256K", "512K" };
static const char* const s_lblNetSlots[CFG_NSLOT_COUNT]= { "0槽(直通)", "2槽", "4槽", "8槽", "16槽" };
static const char* const s_lblNetBatch[CFG_NBATCH_COUNT]= { "关闭", "512K", "1M", "2M" };
static const char* const s_lblZlibMode[2]              = { "关(直通)", "开(zlib)" };
static const char* const s_lblZlibIn[CFG_ZIN_COUNT]    = { "16K", "32K", "64K" };

app_settings_t g_settings;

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
    cfg->localThPrioIdx     = n3ds ? CFG_TH_PRIO_FAST : CFG_TH_PRIO_STD;
    cfg->localRefreshIdx    = CFG_REF_1S;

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
    cfg->localThPrioIdx     = clamp_u8(cfg->localThPrioIdx, CFG_TH_PRIO_COUNT);
    cfg->localRefreshIdx    = clamp_u8(cfg->localRefreshIdx, CFG_REF_COUNT);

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
        else if(strcmp(key, "localThPrioIdx") == 0) g_settings.localThPrioIdx = (u8)val;
        else if(strcmp(key, "localRefreshIdx") == 0) g_settings.localRefreshIdx = (u8)val;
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
        "localThPrioIdx=%u\n"
        "localRefreshIdx=%u\n"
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
        g_settings.localThPrioIdx,
        g_settings.localRefreshIdx,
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
        { "单块缓冲大小", "本地安装单块尺寸，内存不足自动逐级回落至128K", &tmp.localBlkIdx, CFG_LBLK_COUNT, s_lblLocalBlk },
        { "双缓冲模式", "开启后分配双缓冲重叠读写，内存吃紧先退单缓冲", &tmp.localDblBuf, 2, s_lblBool },
        { "预读线程", "Old3DS建议关(同步读)；New3DS建议开(绑定核2)", &tmp.localPrefetch, CFG_PF_COUNT, s_lblPrefetch },
        { "预读提前量槽位", "预读缓冲深度：1槽省内存，2槽平滑SD偶发抖动", &tmp.localPrefetchSlots, CFG_PF_SLOT_COUNT, s_lblPfSlot },
        { "FS 共享优先级", "归档/全局FS/单文件句柄共享：0默认，1~3逐步提权", &tmp.localFsPrioIdx, CFG_FS_PRIO_COUNT, s_lblFsPrio },
        { "线程优先级", "libctru数值越小越高：0默认(0x30)至3更高(0x14)", &tmp.localThPrioIdx, CFG_TH_PRIO_COUNT, s_lblThPrio },
        { "安装刷新节流", "1s定期刷新；不刷新仅结束/报错/取消时刷(保留B取消)", &tmp.localRefreshIdx, CFG_REF_COUNT, s_lblRefresh },
    };
    cfg_item_t netItems[] = {
        { "soc 缓冲池", "网络协议栈总池大小(1M/2M)，保存后重启程序生效", &tmp.netSocBufIdx, CFG_SOC_COUNT, s_lblSocBuf },
        { "Socket 收发缓冲", "SO_RCVBUF/SO_SNDBUF，推荐32K避开64K异常掉速", &tmp.netSockBufIdx, CFG_SOCK_COUNT, s_lblSockBuf },
        { "网络流转单块", "传输引擎单个槽位的数据块大小(128K/256K/512K)", &tmp.netBlkIdx, CFG_NBLK_COUNT, s_lblNetBlk },
        { "传输引擎槽位数", "0槽为单次直通；分配失败按16/8/4/2/0自动回落", &tmp.netSlotsIdx, CFG_NSLOT_COUNT, s_lblNetSlots },
        { "合批写入上限", "合并连续槽位批量写盘上限，0为关闭合批写入", &tmp.netBatchIdx, CFG_NBATCH_COUNT, s_lblNetBatch },
        { "Bridge zlib压缩", "CIA Bridge传输是否启用zlib压缩，带宽足建议直通", &tmp.netBridgeZlib, 2, s_lblZlibMode },
        { "zlib 输入缓冲", "开启zlib时的zIn解压输入缓冲大小(16K/32K/64K)", &tmp.netZlibInIdx, CFG_ZIN_COUNT, s_lblZlibIn },
    };

    const int localCnt = (int)(sizeof(localItems) / sizeof(localItems[0]));
    const int netCnt   = (int)(sizeof(netItems) / sizeof(netItems[0]));

    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);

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
            items = (tab == 0) ? localItems : netItems;
            cnt = (tab == 0) ? localCnt : netCnt;

            if(needTop) {
                needTop = false;
                fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(16, 20, 28));
                fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(36, 78, 130));
                font12_draw_text(GFX_TOP, 10, 6, 220, RGB8(255, 255, 255), "性能与调优设置");
                fb_draw_topbar_status();

                /* 分页标签栏 */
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

            if(needBot) {
                needBot = false;
                u32 memUsed = osGetMemRegionUsed(MEMREGION_APPLICATION);
                u32 memFree = osGetMemRegionFree(MEMREGION_APPLICATION);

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


def patch_file(rel_path: str, ops: list):
    p = SRC / rel_path
    if not p.exists():
        print(f"[错误] 找不到文件: {p}")
        sys.exit(1)
    text = p.read_text(encoding="utf-8")
    changed = False
    for desc, check_already, old, new in ops:
        if check_already and check_already in text:
            print(f"  [跳过] {rel_path}: {desc} (已存在)")
            continue
        if old not in text:
            print(f"[错误] {rel_path} 未找到锚点 ({desc}):\n---\n{old}\n---")
            sys.exit(1)
        text = text.replace(old, new, 1)
        changed = True
        print(f"  [更新] {rel_path}: {desc}")
    if changed:
        p.write_text(text, encoding="utf-8")


def main():
    if not SRC.is_dir():
        print(f"[错误] 未找到 source 目录: {SRC}")
        sys.exit(1)

    # 1. 写入 settings.h / settings.c
    (SRC / "settings.h").write_text(SETTINGS_H.lstrip("\n"), encoding="utf-8")
    (SRC / "settings.c").write_text(SETTINGS_C.lstrip("\n"), encoding="utf-8")
    print("[写入] source/settings.h")
    print("[写入] source/settings.c")

    # 2. 更新 main.c（配置加载、SELECT入口、主界面下屏按需重绘）
    patch_file("main.c", [
        (
            "引入 settings.h",
            '#include "settings.h"',
            '#include "web_srv.h"',
            '#include "web_srv.h"\n#include "settings.h"',
        ),
        (
            "启动初始化加载配置",
            "settings_init();",
            '    font12_init("romfs:/font12.bin");\n    sound_init();\n\n    Result srvRes = init_services();',
            '    font12_init("romfs:/font12.bin");\n    sound_init();\n    settings_init();\n\n    Result srvRes = init_services();',
        ),
        (
            "主界面下屏改为单缓冲以支持按需重绘",
            "gfxSetDoubleBuffering(GFX_BOTTOM, false);",
            "    gfxSetDoubleBuffering(GFX_TOP, true);\n    gfxSetDoubleBuffering(GFX_BOTTOM, true);",
            "    gfxSetDoubleBuffering(GFX_TOP, true);\n    gfxSetDoubleBuffering(GFX_BOTTOM, false);",
        ),
        (
            "主界面接入 SELECT 设置入口",
            "if(down & KEY_SELECT)",
            "        if(down & KEY_START) break;\n        if(down & KEY_UP) { sel = (sel + 3) % 4; redraw = true; redrawTop = true; }",
            "        if(down & KEY_START) break;\n        if(down & KEY_SELECT) { settings_menu_run(); redraw = true; redrawTop = true; }\n        if(down & KEY_UP) { sel = (sel + 3) % 4; redraw = true; redrawTop = true; }",
        ),
        (
            "分界面返回后保持下屏单缓冲",
            "gfxSetDoubleBuffering(GFX_TOP, true); gfxSetDoubleBuffering(GFX_BOTTOM, false);",
            "gfxSetDoubleBuffering(GFX_TOP, true); gfxSetDoubleBuffering(GFX_BOTTOM, true);",
            "gfxSetDoubleBuffering(GFX_TOP, true); gfxSetDoubleBuffering(GFX_BOTTOM, false);",
        ),
        (
            "主界面下屏按需重绘（5s IP刷新不重绘下屏）",
            "bool drawBot = redraw;",
            "        if(redraw || redrawTop) {\n            redraw = false; redrawTop = false;\n            draw_top_dashboard(ipStr, srvRes, sel);\n\n            fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));",
            "        if(redraw || redrawTop) {\n            bool drawBot = redraw;\n            redraw = false; redrawTop = false;\n            draw_top_dashboard(ipStr, srvRes, sel);\n\n            if(drawBot) {\n            fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));",
        ),
        (
            "主界面底部提示加入 SELECT 并闭合 drawBot",
            "[SELECT] 设置   [START] 退出程序",
            '            font12_draw_text(GFX_BOTTOM, 18, 206, 284, RGB8(148,163,184), "[START] 退出程序");\n            gfxFlushBuffers();',
            '            font12_draw_text(GFX_BOTTOM, 18, 206, 284, RGB8(148,163,184), "[SELECT] 设置   [START] 退出程序");\n            }\n            gfxFlushBuffers();',
        ),
    ])

    # 3. 更新 localsend_srv.c（SELECT 入口 + 活跃传输/批次暂停 UDP 广播）
    patch_file("localsend_srv.c", [
        (
            "引入 settings.h",
            '#include "settings.h"',
            '#include "transfer_engine.h"',
            '#include "transfer_engine.h"\n#include "settings.h"',
        ),
        (
            "添加批次状态字段用于 UDP 广播暂停联动",
            "batchPending;",
            "    u32 peakBps, avgBps, elapsedMs; u64 startMs;\n    te_telemetry_t tele;\n} ls_ctx_t;",
            "    u32 peakBps, avgBps, elapsedMs; u64 startMs;\n    volatile int batchPending; volatile u64 batchLastMs;\n    te_telemetry_t tele;\n} ls_ctx_t;",
        ),
        (
            "对方取消时恢复 UDP 广播",
            "c->batchPending = 0;\n        snprintf(c->idleStatus",
            '    if(strncmp(path, "/api/localsend/v2/cancel", 24)==0) {\n        snprintf(c->idleStatus, sizeof(c->idleStatus), "对方已取消传输");',
            '    if(strncmp(path, "/api/localsend/v2/cancel", 24)==0) {\n        c->batchPending = 0;\n        snprintf(c->idleStatus, sizeof(c->idleStatus), "对方已取消传输");',
        ),
        (
            "prepare-upload 标记批次活跃以暂停 UDP 广播",
            "c->batchPending = c->fileCount;",
            '        char* rs = json_dumps(resp, JSON_COMPACT);\n        send_resp(sock, 200, "OK", "application/json", rs);',
            '        c->batchPending = c->fileCount; c->batchLastMs = osGetTime();\n        char* rs = json_dumps(resp, JSON_COMPACT);\n        send_resp(sock, 200, "OK", "application/json", rs);',
        ),
        (
            "单文件上传结束更新批次计数，批次结束自动恢复 UDP",
            "if(ok && c->batchPending > 0) c->batchPending--;",
            "        if(sess.tele) ok = te_session_end(&sess, ok, totalSize, errDetail, sizeof(errDetail));\n        c->elapsedMs = (u32)(osGetTime() - c->startMs);",
            "        if(sess.tele) ok = te_session_end(&sess, ok, totalSize, errDetail, sizeof(errDetail));\n        if(ok && c->batchPending > 0) c->batchPending--; else if(!ok) c->batchPending = 0;\n        c->batchLastMs = osGetTime();\n        c->elapsedMs = (u32)(osGetTime() - c->startMs);",
        ),
        (
            "worker_fn 活跃传输/批次暂停 UDP 广播，空闲自动恢复",
            "bool udpPaused =",
            '''    while(c->running) {
        u64 now = osGetTime();
        if(c->udpSock >= 0) {
            char rx[512]; struct sockaddr_in from; socklen_t fl = sizeof(from);
            while(recvfrom(c->udpSock, rx, sizeof(rx)-1, 0, (struct sockaddr*)&from, &fl) > 0) {
                const char* fip = inet_ntoa(from.sin_addr);
                if(strcmp(fip, c->ipStr)!=0 && strcmp(fip, "0.0.0.0")!=0) send_ann_ip(c->udpSock, from.sin_addr.s_addr, false);
                fl = sizeof(from);
            }
        }
        if(now - lastAnn >= 1500) { broadcast_announce(c, true); lastAnn = now; }''',
            '''    while(c->running) {
        u64 now = osGetTime();
        if(c->batchPending > 0 && !c->tele.active && (now - c->batchLastMs >= 15000)) c->batchPending = 0;
        bool udpPaused = c->tele.active || (c->batchPending > 0);
        if(!udpPaused) {
            if(c->udpSock >= 0) {
                char rx[512]; struct sockaddr_in from; socklen_t fl = sizeof(from);
                while(recvfrom(c->udpSock, rx, sizeof(rx)-1, 0, (struct sockaddr*)&from, &fl) > 0) {
                    const char* fip = inet_ntoa(from.sin_addr);
                    if(strcmp(fip, c->ipStr)!=0 && strcmp(fip, "0.0.0.0")!=0) send_ann_ip(c->udpSock, from.sin_addr.s_addr, false);
                    fl = sizeof(from);
                }
            }
            if(now - lastAnn >= 1500) { broadcast_announce(c, true); lastAnn = now; }
        }''',
        ),
        (
            "LocalSend 界面接入 SELECT 设置入口",
            "else if(down & KEY_SELECT) { settings_menu_run();",
            "        if(!c->tele.active) {\n            if(down & KEY_Y) { c->presetIdx = (c->presetIdx + 1) % c->dirCount; snprintf(c->saveDir, sizeof(c->saveDir), \"%s\", c->dirs[c->presetIdx]); save_dir(c->saveDir); needDraw = true; }\n            else if(down & KEY_X) { dir_swkbd(c); needDraw = true; needBot = true; }\n        }",
            "        if(!c->tele.active) {\n            if(down & KEY_Y) { c->presetIdx = (c->presetIdx + 1) % c->dirCount; snprintf(c->saveDir, sizeof(c->saveDir), \"%s\", c->dirs[c->presetIdx]); save_dir(c->saveDir); needDraw = true; }\n            else if(down & KEY_X) { dir_swkbd(c); needDraw = true; needBot = true; }\n            else if(down & KEY_SELECT) { settings_menu_run(); needDraw = true; needBot = true; }\n        }",
        ),
        (
            "LocalSend 底部提示加入 SEL 设置",
            "[SEL]设置",
            '"[X]管目录 [Y]切目录 [B]取消/返回 [START]退出"',
            '"[X]管目录 [Y]切目录 [SEL]设置 [B]取消/返回"',
        ),
    ])

    # 4. 更新 bridge_srv.c（SELECT 入口 + 活跃传输/批次暂停 UDP 发现应答）
    patch_file("bridge_srv.c", [
        (
            "引入 settings.h",
            '#include "settings.h"',
            '#include "transfer_engine.h"',
            '#include "transfer_engine.h"\n#include "settings.h"',
        ),
        (
            "添加 batchActive 字段",
            "batchActive;",
            "volatile bool running, cancelTransfer, useZlib;",
            "volatile bool running, cancelTransfer, useZlib, batchActive;",
        ),
        (
            "handle_tcp 标记批次活跃与结束恢复",
            "c->batchActive = true;",
            "    c->cancelTransfer = false;\n    if(allOk) {",
            "    c->cancelTransfer = false;\n    c->batchActive = true;\n    if(allOk) {",
        ),
        (
            "handle_tcp 结束清除 batchActive",
            "c->batchActive = false;",
            "    free(urls);\n    u8 ack = allOk ? 0 : 1;",
            "    c->batchActive = false;\n    free(urls);\n    u8 ack = allOk ? 0 : 1;",
        ),
        (
            "br_worker 传输期间暂停 UDP 响应",
            "!c->tele.active && !c->batchActive",
            "        if(c->udpSock >= 0) {\n            char rx[64]; struct sockaddr_in from; socklen_t fl = sizeof(from);",
            "        if(c->udpSock >= 0 && !c->tele.active && !c->batchActive) {\n            char rx[64]; struct sockaddr_in from; socklen_t fl = sizeof(from);",
        ),
        (
            "CIA Bridge 界面接入 SELECT 设置入口",
            "if(!c->tele.active && (down & KEY_SELECT))",
            "        if(!c->tele.active && (down & KEY_X)) { c->useZlib = !c->useZlib; needDraw = true; }",
            "        if(!c->tele.active && (down & KEY_X)) { c->useZlib = !c->useZlib; needDraw = true; }\n        if(!c->tele.active && (down & KEY_SELECT)) { settings_menu_run(); needDraw = true; needBot = true; }",
        ),
        (
            "CIA Bridge 底部提示加入 SEL 设置",
            "[SEL]设置",
            '"[X]开关zlib  [B]取消/返回  [START]退出"',
            '"[X]zlib [SEL]设置 [B]取消/返回 [START]退出"',
        ),
    ])

    # 5. 更新 web_srv.c（SELECT 入口）
    patch_file("web_srv.c", [
        (
            "引入 settings.h",
            '#include "settings.h"',
            '#include "transfer_engine.h"',
            '#include "transfer_engine.h"\n#include "settings.h"',
        ),
        (
            "Web 界面接入 SELECT 设置入口",
            "if(!c->tele.active && (down & KEY_SELECT))",
            "        if(down & KEY_B) {\n            if(c->tele.active && !c->cancelTransfer) { c->cancelTransfer = true; needDraw = true; }\n            else if(!c->tele.active) break;\n        }",
            "        if(down & KEY_B) {\n            if(c->tele.active && !c->cancelTransfer) { c->cancelTransfer = true; needDraw = true; }\n            else if(!c->tele.active) break;\n        }\n        if(!c->tele.active && (down & KEY_SELECT)) { settings_menu_run(); needDraw = true; needBot = true; }",
        ),
        (
            "Web 底部提示加入 SEL 设置",
            "[SEL]设置",
            '"[B] 取消/返回   [START] 退出"',
            '"[SEL]设置   [B]取消/返回   [START]退出"',
        ),
    ])

    # 6. 更新 cia_browser.c（SELECT 入口）
    patch_file("cia_browser.c", [
        (
            "引入 settings.h",
            '#include "settings.h"',
            '#include "sound.h"',
            '#include "sound.h"\n#include "settings.h"',
        ),
        (
            "本地 CIA 安装器接入 SELECT 设置入口",
            "if(d & KEY_SELECT)",
            "        if(d & KEY_START) break;\n        if(d & KEY_B) {",
            "        if(d & KEY_START) break;\n        if(d & KEY_SELECT) { settings_menu_run(); dirty = true; needBot = true; continue; }\n        if(d & KEY_B) {",
        ),
        (
            "本地 CIA 安装器底部提示加入 SEL 设置",
            "[SEL]设置",
            '"[A]安装/进入  [X]安装并删除  [Y]删除\\n[L/R]翻页  [B]上级/返回  [START]退出"',
            '"[A]安装/进入 [X]装并删 [Y]删 [SEL]设置\\n[L/R]翻页  [B]上级/返回  [START]退出"',
        ),
    ])

    print("\n[完成] 解耦块已全部更新，接下来可执行 make 编译验证。")


if __name__ == "__main__":
    main()

