#include "settings.h"
#include "app_i18n.h"
#include "font12.h"
#include "self_update.h"
#include "sound.h"
#include <malloc.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

_Static_assert(CFG_LANG_MAX == CTR_I18N_CODE_MAX, "CFG_LANG_MAX must match CTR_I18N_CODE_MAX");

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
static const uint32_t s_lblBoolIds[2]                    = { STR_VAL_OFF, STR_VAL_ON };
static const char* const s_lblLocalBlk[CFG_LBLK_COUNT]   = { "128K", "256K", "512K", "1M", "2M" };
static const uint32_t s_lblPrefetchIds[CFG_PF_COUNT]     = { STR_VAL_PF_OFF, STR_VAL_PF_CORE2 };
static const uint32_t s_lblPfSlotIds[CFG_PF_SLOT_COUNT]  = { STR_VAL_SLOT_1, STR_VAL_SLOT_2 };
static const uint32_t s_lblFsPrioIds[CFG_FS_PRIO_COUNT]  = { STR_VAL_FS_DEF, STR_VAL_FS_MOD, STR_VAL_FS_HIGH, STR_VAL_FS_MAX };
static const uint32_t s_lblRefreshIds[CFG_REF_COUNT]     = { STR_VAL_REF_1S, STR_VAL_REF_OFF };

static const char* const s_lblSocBuf[CFG_SOC_COUNT]      = { "1M", "2M", "3M", "4M" };
static const char* const s_lblSockBuf[CFG_SOCK_COUNT]    = { "16K", "32K" };
static const char* const s_lblLsRx[CFG_LSRX_COUNT]       = { "32K", "64K", "128K" };
static const char* const s_lblNetBlk[CFG_NBLK_COUNT]     = { "128K", "256K", "512K", "1M", "2M" };
static const uint32_t s_lblNetSlotsIds[CFG_NSLOT_COUNT]  = {
    STR_VAL_NSLOT_0, STR_VAL_NSLOT_2, STR_VAL_NSLOT_4, STR_VAL_NSLOT_8,
    STR_VAL_NSLOT_16, STR_VAL_NSLOT_24, STR_VAL_NSLOT_32
};
static const char* const s_lblNetBatchRaw[CFG_NBATCH_COUNT] = { NULL, "512K", "1M", "2M", "4M" };
static const uint32_t s_lblZlibModeIds[2]                = { STR_VAL_ZLIB_OFF, STR_VAL_ZLIB_ON };
static const char* const s_lblZlibIn[CFG_ZIN_COUNT]      = { "16K", "32K", "64K", "128K", "256K" };
static const uint32_t s_lblZlibLvlIds[CFG_ZLVL_COUNT]    = {
    STR_VAL_ZLVL_0, STR_VAL_ZLVL_1, STR_VAL_ZLVL_3, STR_VAL_ZLVL_6, STR_VAL_ZLVL_9
};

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
    snprintf(cfg->lang, sizeof(cfg->lang), "auto");

    cfg->localPerfDebug     = 0;
    cfg->localBlkIdx        = CFG_LBLK_1M;
    cfg->localDblBuf        = n3ds ? 1 : 0;
    cfg->localPrefetch      = n3ds ? CFG_PF_CORE2 : CFG_PF_OFF;
    cfg->localPrefetchSlots = CFG_PF_SLOT_1;
    cfg->localFsPrioIdx     = n3ds ? CFG_FS_PRIO_MAX : CFG_FS_PRIO_HIGH;
    cfg->localRefreshIdx    = CFG_REF_1S;
    cfg->ciaInstallMode     = 1;
    cfg->onlineSeedFetch    = 1;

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
    cfg->lang[sizeof(cfg->lang) - 1] = '\0';
    if(!cfg->lang[0] || strcasecmp(cfg->lang, "auto") == 0) {
        snprintf(cfg->lang, sizeof(cfg->lang), "auto");
    } else {
        char norm[CTR_I18N_CODE_MAX];
        ctr_i18n_normalize_code(cfg->lang, norm, sizeof(norm));
        snprintf(cfg->lang, sizeof(cfg->lang), "%s", norm);
    }

    cfg->localPerfDebug     = clamp_u8(cfg->localPerfDebug, 2);
    cfg->localBlkIdx        = clamp_u8(cfg->localBlkIdx, CFG_LBLK_COUNT);
    cfg->localDblBuf        = clamp_u8(cfg->localDblBuf, 2);
    cfg->localPrefetch      = clamp_u8(cfg->localPrefetch, CFG_PF_COUNT);
    cfg->localPrefetchSlots = clamp_u8(cfg->localPrefetchSlots, CFG_PF_SLOT_COUNT);
    cfg->localFsPrioIdx     = clamp_u8(cfg->localFsPrioIdx, CFG_FS_PRIO_COUNT);
    cfg->localRefreshIdx    = clamp_u8(cfg->localRefreshIdx, CFG_REF_COUNT);
    cfg->ciaInstallMode     = clamp_u8(cfg->ciaInstallMode, 2);
    cfg->onlineSeedFetch    = clamp_u8(cfg->onlineSeedFetch, 2);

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
        char sval[32] = {0};
        if(sscanf(line, " %63[^= \t\r\n] = %31s", key, sval) != 2) continue;
        if(strcmp(key, "lang") == 0) {
            snprintf(g_settings.lang, sizeof(g_settings.lang), "%s", sval);
            continue;
        }
        char* endp = NULL;
        long lval = strtol(sval, &endp, 10);
        if(endp == sval) continue;
        int val = (int)lval;
        if(strcmp(key, "localPerfDebug") == 0) g_settings.localPerfDebug = (u8)val;
        else if(strcmp(key, "localBlkIdx") == 0) g_settings.localBlkIdx = (u8)val;
        else if(strcmp(key, "localDblBuf") == 0) g_settings.localDblBuf = (u8)val;
        else if(strcmp(key, "localPrefetch") == 0) g_settings.localPrefetch = (u8)val;
        else if(strcmp(key, "localPrefetchSlots") == 0) g_settings.localPrefetchSlots = (u8)val;
        else if(strcmp(key, "localFsPrioIdx") == 0) g_settings.localFsPrioIdx = (u8)val;
        else if(strcmp(key, "localRefreshIdx") == 0) g_settings.localRefreshIdx = (u8)val;
        else if(strcmp(key, "ciaInstallMode") == 0) g_settings.ciaInstallMode = (u8)val;
        else if(strcmp(key, "onlineSeedFetch") == 0) g_settings.onlineSeedFetch = (u8)val;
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
        "lang=%s\n"
        "localPerfDebug=%u\n"
        "localBlkIdx=%u\n"
        "localDblBuf=%u\n"
        "localPrefetch=%u\n"
        "localPrefetchSlots=%u\n"
        "localFsPrioIdx=%u\n"
        "localRefreshIdx=%u\n"
        "ciaInstallMode=%u\n"
        "onlineSeedFetch=%u\n"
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
        g_settings.lang,
        g_settings.localPerfDebug,
        g_settings.localBlkIdx,
        g_settings.localDblBuf,
        g_settings.localPrefetch,
        g_settings.localPrefetchSlots,
        g_settings.localFsPrioIdx,
        g_settings.localRefreshIdx,
        g_settings.ciaInstallMode,
        g_settings.onlineSeedFetch,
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
    uint32_t nameId;
    uint32_t descId;
    u8* fieldPtr;
    int count;
    const char* const* rawLabels;
    const uint32_t* trLabelIds;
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

    char langOpts[APP_I18N_MAX_OPTIONS][CTR_I18N_CODE_MAX];
    char langLabelBufs[APP_I18N_MAX_OPTIONS][CTR_I18N_CODE_MAX];
    const char* langLabelPtrs[APP_I18N_MAX_OPTIONS];
    size_t langCnt = app_i18n_get_options(langOpts, APP_I18N_MAX_OPTIONS);
    if(langCnt == 0) {
        snprintf(langOpts[0], sizeof(langOpts[0]), "auto");
        langCnt = 1;
    }
    u8 langIdx = 0;
    for(size_t i = 0; i < langCnt; i++) {
        if(strcasecmp(langOpts[i], tmp.lang) == 0) {
            langIdx = (u8)i;
            break;
        }
    }

    const char* netBatchLabels[CFG_NBATCH_COUNT];
    for(int i = 0; i < CFG_NBATCH_COUNT; i++) netBatchLabels[i] = s_lblNetBatchRaw[i];

    cfg_item_t localItems[] = {
        { STR_SET_LANG_NAME,    STR_SET_LANG_DESC,    &langIdx,               (int)langCnt,      langLabelPtrs,  NULL },
        { STR_SET_LPERF_NAME,   STR_SET_LPERF_DESC,   &tmp.localPerfDebug,    2,                 NULL,           s_lblBoolIds },
        { STR_SET_LBLK_NAME,    STR_SET_LBLK_DESC,    &tmp.localBlkIdx,       CFG_LBLK_COUNT,    s_lblLocalBlk,  NULL },
        { STR_SET_LDBL_NAME,    STR_SET_LDBL_DESC,    &tmp.localDblBuf,       2,                 NULL,           s_lblBoolIds },
        { STR_SET_LPF_NAME,     STR_SET_LPF_DESC,     &tmp.localPrefetch,     CFG_PF_COUNT,      NULL,           s_lblPrefetchIds },
        { STR_SET_LPFSLOT_NAME, STR_SET_LPFSLOT_DESC, &tmp.localPrefetchSlots,CFG_PF_SLOT_COUNT, NULL,           s_lblPfSlotIds },
        { STR_SET_LFSPRIO_NAME, STR_SET_LFSPRIO_DESC, &tmp.localFsPrioIdx,    CFG_FS_PRIO_COUNT, NULL,           s_lblFsPrioIds },
        { STR_SET_LREF_NAME,    STR_SET_LREF_DESC,    &tmp.localRefreshIdx,   CFG_REF_COUNT,     NULL,           s_lblRefreshIds },
        { STR_SET_OSEED_NAME,   STR_SET_OSEED_DESC,   &tmp.onlineSeedFetch,   2,                 NULL,           s_lblBoolIds },
    };
    cfg_item_t netItems[] = {
        { STR_SET_NPERF_NAME,   STR_SET_NPERF_DESC,   &tmp.netPerfDebug,      2,                 NULL,           s_lblBoolIds },
        { STR_SET_NSOC_NAME,    STR_SET_NSOC_DESC,    &tmp.netSocBufIdx,      CFG_SOC_COUNT,     s_lblSocBuf,    NULL },
        { STR_SET_NSOCK_NAME,   STR_SET_NSOCK_DESC,   &tmp.netSockBufIdx,     CFG_SOCK_COUNT,    s_lblSockBuf,   NULL },
        { STR_SET_NLSRX_NAME,   STR_SET_NLSRX_DESC,   &tmp.netLsRxBufIdx,     CFG_LSRX_COUNT,    s_lblLsRx,      NULL },
        { STR_SET_NBLK_NAME,    STR_SET_NBLK_DESC,    &tmp.netBlkIdx,         CFG_NBLK_COUNT,    s_lblNetBlk,    NULL },
        { STR_SET_NSLOTS_NAME,  STR_SET_NSLOTS_DESC,  &tmp.netSlotsIdx,       CFG_NSLOT_COUNT,   NULL,           s_lblNetSlotsIds },
        { STR_SET_NBATCH_NAME,  STR_SET_NBATCH_DESC,  &tmp.netBatchIdx,       CFG_NBATCH_COUNT,  netBatchLabels, NULL },
        { STR_SET_NZLIB_NAME,   STR_SET_NZLIB_DESC,   &tmp.netBridgeZlib,     2,                 NULL,           s_lblZlibModeIds },
        { STR_SET_NZIN_NAME,    STR_SET_NZIN_DESC,    &tmp.netZlibInIdx,      CFG_ZIN_COUNT,     s_lblZlibIn,    NULL },
        { STR_SET_NZLVL_NAME,   STR_SET_NZLVL_DESC,   &tmp.netZlibLevelIdx,   CFG_ZLVL_COUNT,    NULL,           s_lblZlibLvlIds },
    };

    const int localCnt = (int)(sizeof(localItems) / sizeof(localItems[0]));
    const int netCnt   = (int)(sizeof(netItems) / sizeof(netItems[0]));

    int tab = 0; /* 0: 常规与本地, 1: 网络传输 */
    int cur = 0;
    bool needTop = true, needBot = true;
    uint32_t statusId = STR_SET_STATUS_INIT;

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
            if(p == &langIdx) {
                snprintf(tmp.lang, sizeof(tmp.lang), "%s", langOpts[langIdx]);
                app_i18n_apply(tmp.lang);
            }
            statusId = STR_SET_STATUS_MOD;
            needTop = true; needBot = true;
        }
        if(d & KEY_RIGHT) {
            u8* p = items[cur].fieldPtr;
            *p = (u8)((*p + 1) % items[cur].count);
            if(p == &langIdx) {
                snprintf(tmp.lang, sizeof(tmp.lang), "%s", langOpts[langIdx]);
                app_i18n_apply(tmp.lang);
            }
            statusId = STR_SET_STATUS_MOD;
            needTop = true; needBot = true;
        }
        if(d & KEY_X) {
            self_update_run_ui();
            needTop = true; needBot = true;
            continue;
        }
        if(d & KEY_Y) {
            settings_fill_defaults(&tmp);
            langIdx = 0;
            app_i18n_apply(tmp.lang);
            statusId = STR_SET_STATUS_RESET;
            needTop = true; needBot = true;
        }
        if(d & KEY_A) {
            g_settings = tmp;
            if(settings_save()) {
                savedAny = true;
                app_i18n_apply(g_settings.lang);
                sound_play_ok();
                statusId = STR_SET_STATUS_SAVED;
                needTop = true; needBot = true;
            } else {
                sound_play_err();
                statusId = STR_SET_STATUS_ERR;
                needBot = true;
            }
        }

        if(needTop || needBot) {
            needTop = false; needBot = false;
            items = (tab == 0) ? localItems : netItems;
            cnt = (tab == 0) ? localCnt : netCnt;

            for(size_t li = 0; li < langCnt; li++) {
                langLabelPtrs[li] = app_i18n_option_label(langOpts[li], langLabelBufs[li], sizeof(langLabelBufs[li]));
            }
            netBatchLabels[0] = TR(STR_VAL_BATCH_OFF);

            if(ui_frame_begin()) {
                fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(16, 20, 28));
                fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(36, 78, 130));
                font12_draw_text(GFX_TOP, 10, 6, 260, RGB8(255, 255, 255), TR(STR_SET_TITLE));
                fb_draw_topbar_status();

                fb_fill_rect(GFX_TOP, 10, 28, 186, 18, tab == 0 ? RGB8(59, 130, 246) : RGB8(28, 34, 48));
                fb_draw_rect_outline(GFX_TOP, 10, 28, 186, 18, tab == 0 ? RGB8(147, 197, 253) : RGB8(58, 68, 90));
                font12_draw_text(GFX_TOP, 22, 31, 166, RGB8(255, 255, 255), TR(STR_SET_TAB_LOCAL));

                fb_fill_rect(GFX_TOP, 204, 28, 186, 18, tab == 1 ? RGB8(16, 135, 100) : RGB8(28, 34, 48));
                fb_draw_rect_outline(GFX_TOP, 204, 28, 186, 18, tab == 1 ? RGB8(110, 231, 183) : RGB8(58, 68, 90));
                font12_draw_text(GFX_TOP, 228, 31, 152, RGB8(255, 255, 255), TR(STR_SET_TAB_NET));

                int step = (cnt > 9) ? 18 : 20;
                for(int i = 0; i < cnt; i++) {
                    int y = 50 + i * step;
                    bool sel = (i == cur);
                    if(sel) fb_fill_rect(GFX_TOP, 8, y - 2, 384, 18, RGB8(37, 62, 105));
                    font12_draw_text(GFX_TOP, 14, y, 165, sel ? RGB8(255, 255, 255) : RGB8(215, 225, 238), TR(items[i].nameId));

                    u8 val = *(items[i].fieldPtr);
                    const char* lbl = items[i].trLabelIds ? TR(items[i].trLabelIds[val]) : items[i].rawLabels[val];
                    char vbuf[48];
                    snprintf(vbuf, sizeof(vbuf), "< %s >", lbl ? lbl : "");
                    font12_draw_text(GFX_TOP, 182, y, 130, sel ? RGB8(134, 239, 172) : RGB8(147, 197, 253), vbuf);
                    draw_slider_bar(318, y + 4, 68, (int)val, items[i].count, sel);
                }

                u32 memUsed = 0, memFree = 0;
                settings_get_heap_mem(&memUsed, &memFree, NULL);

                fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));
                fb_fill_rect(GFX_BOTTOM, 10, 10, 300, 44, RGB8(26, 32, 46));
                fb_draw_rect_outline(GFX_BOTTOM, 10, 10, 300, 44, RGB8(52, 64, 88));
                char sysLine[128];
                snprintf(sysLine, sizeof(sysLine),
                    TR(STR_SET_SYS_FMT),
                    n3ds ? "New 3DS (804MHz)" : "Old 3DS",
                    memUsed / 1048576.0, memFree / 1048576.0);
                font12_draw_text(GFX_BOTTOM, 16, 16, 288, RGB8(147, 197, 253), sysLine);

                fb_fill_rect(GFX_BOTTOM, 10, 62, 300, 74, RGB8(26, 32, 46));
                fb_draw_rect_outline(GFX_BOTTOM, 10, 62, 300, 74, RGB8(52, 64, 88));
                font12_draw_text(GFX_BOTTOM, 16, 68, 288, RGB8(253, 186, 116), TR(items[cur].nameId));
                font12_draw_text(GFX_BOTTOM, 16, 86, 288, RGB8(226, 232, 240), TR(items[cur].descId));

                font12_draw_text(GFX_BOTTOM, 12, 146, 296, RGB8(134, 239, 172), TR(statusId));

                font12_draw_text(GFX_BOTTOM, 12, 174, 296, RGB8(148, 163, 184), TR(STR_SET_HINT));

                ui_frame_end();
            }
        } else {
            gspWaitForVBlank();
        }
    }

    app_i18n_apply(g_settings.lang);
    return savedAny;
}
