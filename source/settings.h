#ifndef SETTINGS_H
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
