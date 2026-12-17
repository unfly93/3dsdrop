#include "settings.h"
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
const u8 g_cfgZlibLevelVals[CFG_ZLVL_COUNT] = { 0, 1, 3, 6, 9 };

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
static const char* const s_lblZlibLvl[CFG_ZLVL_COUNT]  = { "0(关)", "1(极速)", "3(低)", "6(默认)", "9(高)" };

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
    cfg->localFsPrioIdx     = n3ds ? CFG_FS_PRIO_MAX : CFG_FS_PRIO_HIGH;
    cfg->localRefreshIdx    = CFG_REF_1S;
    cfg->ciaInstallMode     = 1;

    cfg->netPerfDebug       = 0;
    cfg->netSocBufIdx       = CFG_SOC_2M;
    cfg->netSockBufIdx      = CFG_SOCK_32K;
    cfg->netLsRxBufIdx      = n3ds ? CFG_LSRX_128K : CFG_LSRX_32K;
    cfg->netBlkIdx          = n3ds ? CFG_NBLK_1M : CFG_NBLK_256K;
    cfg->netSlotsIdx        = n3ds ? CFG_NSLOT_8 : CFG_NSLOT_4;
    cfg->netBatchIdx        = n3ds ? CFG_NBATCH_2M : CFG_NBATCH_512K;
    cfg->netBridgeZlib      = 0;
    cfg->netZlibInIdx       = CFG_ZIN_32K;
    cfg->netZlibLevelIdx    = CFG_ZLVL_6;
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
    cfg->ciaInstallMode     = clamp_u8(cfg->ciaInstallMode, 2);

    cfg->netPerfDebug       = clamp_u8(cfg->netPerfDebug, 2);
    cfg->netSocBufIdx       = clamp_u8(cfg->netSocBufIdx, CFG_SOC_COUNT);
    cfg->netSockBufIdx      = clamp_u8(cfg->netSockBufIdx, CFG_SOCK_COUNT);
    cfg->netLsRxBufIdx      = clamp_u8(cfg->netLsRxBufIdx, CFG_LSRX_COUNT);
    cfg->netBlkIdx          = clamp_u8(cfg->netBlkIdx, CFG_NBLK_COUNT);
    cfg->netSlotsIdx        = clamp_u8(cfg->netSlotsIdx, CFG_NSLOT_COUNT);
    cfg->netBatchIdx        = clamp_u8(cfg->netBatchIdx, CFG_NBATCH_COUNT);
    cfg->netBridgeZlib      = clamp_u8(cfg->netBridgeZlib, 2);
    cfg->netZlibInIdx       = clamp_u8(cfg->netZlibInIdx, CFG_ZIN_COUNT);
    cfg->netZlibLevelIdx    = clamp_u8(cfg->netZlibLevelIdx, CFG_ZLVL_COUNT);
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
        else if(strcmp(key, "ciaInstallMode") == 0) g_settings.ciaInstallMode = (u8)val;
        else if(strcmp(key, "netPerfDebug") == 0) g_settings.netPerfDebug = (u8)val;
        else if(strcmp(key, "netSocBufIdx") == 0) g_settings.netSocBufIdx = (u8)val;
        else if(strcmp(key, "netSockBufIdx") == 0) g_settings.netSockBufIdx = (u8)val;
        else if(strcmp(key, "netLsRxBufIdx") == 0) g_settings.netLsRxBufIdx = (u8)val;
        else if(strcmp(key, "netBlkIdx") == 0) g_settings.netBlkIdx = (u8)val;
        else if(strcmp(key, "netSlotsIdx") == 0) g_settings.netSlotsIdx = (u8)val;
        else if(strcmp(key, "netBatchIdx") == 0) g_settings.netBatchIdx = (u8)val;
        else if(strcmp(key, "netBridgeZlib") == 0) g_settings.netBridgeZlib = (u8)val;
        else if(strcmp(key, "netZlibInIdx") == 0) g_settings.netZlibInIdx = (u8)val;
        else if(strcmp(key, "netZlibLevelIdx") == 0) g_settings.netZlibLevelIdx = (u8)val;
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
        "ciaInstallMode=%u\n"
        "netPerfDebug=%u\n"
        "netSocBufIdx=%u\n"
        "netSockBufIdx=%u\n"
        "netLsRxBufIdx=%u\n"
        "netBlkIdx=%u\n"
        "netSlotsIdx=%u\n"
        "netBatchIdx=%u\n"
        "netBridgeZlib=%u\n"
        "netZlibInIdx=%u\n"
        "netZlibLevelIdx=%u\n",
        g_settings.localPerfDebug,
        g_settings.localBlkIdx,
        g_settings.localDblBuf,
        g_settings.localPrefetch,
        g_settings.localPrefetchSlots,
        g_settings.localFsPrioIdx,
        g_settings.localRefreshIdx,
        g_settings.ciaInstallMode,
        g_settings.netPerfDebug,
        g_settings.netSocBufIdx,
        g_settings.netSockBufIdx,
        g_settings.netLsRxBufIdx,
        g_settings.netBlkIdx,
        g_settings.netSlotsIdx,
        g_settings.netBatchIdx,
        g_settings.netBridgeZlib,
        g_settings.netZlibInIdx,
        g_settings.netZlibLevelIdx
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
        { "zlib 压缩等级", "传给电脑端 CIA Bridge 的压缩等级(0关/1/3/6/9)", &tmp.netZlibLevelIdx, CFG_ZLVL_COUNT, s_lblZlibLvl },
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

                int step = (cnt > 9) ? 18 : 20;
                for(int i = 0; i < cnt; i++) {
                    int y = 50 + i * step;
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
