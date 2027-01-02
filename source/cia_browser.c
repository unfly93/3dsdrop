#include "cia_browser.h"
#include "app_i18n.h"
#include "cia_install.h"
#include "ctr_err.h"
#include "dir_picker.h"
#include "font12.h"
#include "lcd_power.h"
#include "smdh_cache.h"
#include "sound.h"
#include "settings.h"
#include <3ds.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CB_INIT_CAP    256
#define CB_MAX_ENTRIES 4096
#define CB_BUF_SIZE    (1024 * 1024)

typedef struct { char name[256]; bool isDir; bool marked; u64 size; } cb_entry_t;
typedef struct {
    FS_Archive arch; char cwd[512];
    cb_entry_t* items; int count, cap, cur;
    bool truncated;
    smdh_cache_t* smdh;
    const smdh_info_t* curInfo;
    u64 hoverSince;
    bool hoverLoaded;
    char logs[10][120]; int logCnt;
} cb_ctx_t;

static int cb_count_marked(const cb_ctx_t* c) {
    int n = 0;
    for(int i = 0; i < c->count; i++) {
        if(!c->items[i].isDir && c->items[i].marked) n++;
    }
    return n;
}

static void cb_log(cb_ctx_t* c, const char* msg) {
    if(c->logCnt < 10) snprintf(c->logs[c->logCnt++], 120, "%s", msg);
    else { memmove(c->logs[0], c->logs[1], sizeof(c->logs[0]) * 9); snprintf(c->logs[9], 120, "%s", msg); }
}

static void cb_norm_cwd(char* cwd) {
    if(!cwd || !cwd[0] || cwd[0] != '/') {
        if(cwd) strcpy(cwd, "/");
        return;
    }
    char out[512];
    size_t oi = 0;
    for(size_t i = 0; cwd[i] != '\0' && oi + 1 < sizeof(out); i++) {
        if(cwd[i] == '/' && oi > 0 && out[oi - 1] == '/') continue;
        out[oi++] = cwd[i];
    }
    while(oi > 1 && out[oi - 1] == '/') oi--;
    if(oi == 0) out[oi++] = '/';
    out[oi] = '\0';
    strcpy(cwd, out);
}

static void cb_join_path(char* dst, size_t dstSz, const char* base, const char* name) {
    if(strcmp(base, "/") == 0) snprintf(dst, dstSz, "/%s", name);
    else snprintf(dst, dstSz, "%s/%s", base, name);
    cb_norm_cwd(dst);
}

static Result cb_make_u16_path(FS_Path* fsp, u16* buf, size_t cap, const char* utf8) {
    if(!utf8 || !utf8[0] || !buf || cap < 2) return -1;
    size_t len = strlen(utf8);
    ssize_t n = utf8_to_utf16(buf, (const uint8_t*)utf8, len);
    if(n < 0 || (size_t)n + 1 > cap) return -2;
    buf[n] = 0;
    fsp->type = PATH_UTF16;
    fsp->size = ((u32)n + 1) * sizeof(u16);
    fsp->data = buf;
    return 0;
}

static Result cb_del_file(FS_Archive arch, const char* path) {
    u16 u16b[512]; FS_Path fsp;
    Result r = cb_make_u16_path(&fsp, u16b, 512, path);
    if(R_FAILED(r)) return r;
    return FSUSER_DeleteFile(arch, fsp);
}

static Result cb_del_dir_rec(FS_Archive arch, const char* dirPath) {
    u16 u16b[512]; FS_Path fsp;
    Result r = cb_make_u16_path(&fsp, u16b, 512, dirPath);
    if(R_FAILED(r)) return r;
    return FSUSER_DeleteDirectoryRecursively(arch, fsp);
}

static int cb_cmp(const void* a, const void* b) {
    const cb_entry_t *x = (const cb_entry_t*)a, *y = (const cb_entry_t*)b;
    if(x->isDir != y->isDir) return y->isDir - x->isDir;
    return strcasecmp(x->name, y->name);
}

static Result cb_scan_ex(cb_ctx_t* c, int keepCur) {
    cb_norm_cwd(c->cwd);
    u16 u16b[512]; FS_Path fsp; Handle dh = 0;
    Result pr = cb_make_u16_path(&fsp, u16b, 512, c->cwd);
    if(R_FAILED(pr)) return pr;
    Result dr = FSUSER_OpenDirectory(&dh, c->arch, fsp);
    if(R_FAILED(dr)) return dr;
    int tmpCap = CB_INIT_CAP;
    cb_entry_t* tmp = (cb_entry_t*)malloc(sizeof(cb_entry_t) * (size_t)tmpCap);
    if(!tmp) {
        FSDIR_Close(dh);
        return -1;
    }
    int nCnt = 0;
    bool trunc = false;
    FS_DirectoryEntry ents[32]; u32 cnt = 0;
    while(R_SUCCEEDED(FSDIR_Read(dh, &cnt, 32, ents)) && cnt > 0) {
        for(u32 i = 0; i < cnt; i++) {
            char nm[256] = {0};
            ssize_t l = utf16_to_utf8((uint8_t*)nm, ents[i].name, sizeof(nm) - 1);
            if(l <= 0) continue;
            nm[l] = '\0';
            if(strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
            if(nCnt >= CB_MAX_ENTRIES) {
                trunc = true;
                break;
            }
            if(nCnt >= tmpCap) {
                int newCap = tmpCap * 2;
                if(newCap > CB_MAX_ENTRIES) newCap = CB_MAX_ENTRIES;
                cb_entry_t* grown = (cb_entry_t*)realloc(tmp, sizeof(cb_entry_t) * (size_t)newCap);
                if(!grown) {
                    trunc = true;
                    break;
                }
                tmp = grown;
                tmpCap = newCap;
            }
            bool dir = (ents[i].attributes & FS_ATTRIBUTE_DIRECTORY) != 0;
            snprintf(tmp[nCnt].name, 256, "%s", nm);
            tmp[nCnt].isDir = dir;
            tmp[nCnt].marked = false;
            tmp[nCnt].size = ents[i].fileSize;
            nCnt++;
        }
        if(trunc) break;
    }
    FSDIR_Close(dh);
    if(nCnt > 1) qsort(tmp, (size_t)nCnt, sizeof(cb_entry_t), cb_cmp);
    free(c->items);
    c->items = tmp;
    c->cap = tmpCap;
    c->count = nCnt;
    c->truncated = trunc;
    if(nCnt <= 0) c->cur = 0;
    else if(keepCur < 0) c->cur = 0;
    else if(keepCur >= nCnt) c->cur = nCnt - 1;
    else c->cur = keepCur;
    return 0;
}
static bool cb_scan(cb_ctx_t* c, int keepCur) { return R_SUCCEEDED(cb_scan_ex(c, keepCur)); }
#ifndef SYSCLOCK_ARM11
#define SYSCLOCK_ARM11 268111856ULL
#endif

static const char* const s_cbBlkNames[CFG_LBLK_COUNT] = {
    "128K", "256K", "512K", "1M", "2M"
};

static void cb_apply_arch_prio(FS_Archive arch) {
    if(!arch) return;
    u8 idx = g_settings.localFsPrioIdx;
    if(idx >= CFG_FS_PRIO_COUNT) idx = 0;
    s32 pval = (idx == CFG_FS_PRIO_DEFAULT) ? 0 : g_cfgFsPrioVals[idx];
    FSUSER_SetArchivePriority(arch, (u32)pval);
}

static u32 cb_calc_cfg_buf_bytes(void) {
    u8 blkIdx = g_settings.localBlkIdx < CFG_LBLK_COUNT ? g_settings.localBlkIdx : CFG_LBLK_1M;
    u32 blkSz = g_cfgLocalBlkBytes[blkIdx];
    u32 cnt = 1;
    if(g_settings.localDblBuf) {
        u8 slotIdx = g_settings.localPrefetchSlots < CFG_PF_SLOT_COUNT ? g_settings.localPrefetchSlots : 0;
        cnt = 1 + g_cfgPrefetchSlots[slotIdx];
    }
    return blkSz * cnt;
}

typedef struct {
    Handle fh;
    u8* bufs[5];
    u32 slotLen[5];
    int ringCap;
    int head;
    int tail;
    int filled;
    int inUse;
    u32 blkSz;
    u64 fsz;
    u64 nextOff;
    bool eof;
    bool stop;
    bool readFailed;
    Result readRes;
    u64 sdReadTicks;
    LightLock lock;
    CondVar canProd;
    CondVar canCons;
} cb_pf_ring_t;

static void cb_pf_worker(void* arg) {
    cb_pf_ring_t* pf = (cb_pf_ring_t*)arg;
    while(true) {
        LightLock_Lock(&pf->lock);
        while(!pf->stop && !pf->eof && pf->inUse >= pf->ringCap) {
            CondVar_Wait(&pf->canProd, &pf->lock);
        }
        if(pf->stop || pf->eof) {
            LightLock_Unlock(&pf->lock);
            break;
        }
        int slot = pf->tail;
        u64 roff = pf->nextOff;
        u32 want = ((pf->fsz - roff) < pf->blkSz) ? (u32)(pf->fsz - roff) : pf->blkSz;
        LightLock_Unlock(&pf->lock);

        u64 tk0 = svcGetSystemTick();
        u32 got = 0;
        Result rr = FSFILE_Read(pf->fh, &got, roff, pf->bufs[slot], want);
        u64 tk1 = svcGetSystemTick();

        LightLock_Lock(&pf->lock);
        pf->sdReadTicks += (tk1 - tk0);
        if(R_FAILED(rr) || got == 0) {
            pf->readFailed = true;
            pf->readRes = rr;
            pf->eof = true;
        } else {
            pf->slotLen[slot] = got;
            pf->tail = (pf->tail + 1) % pf->ringCap;
            pf->filled++;
            pf->inUse++;
            pf->nextOff += got;
            if(pf->nextOff >= pf->fsz) pf->eof = true;
        }
        CondVar_Signal(&pf->canCons);
        LightLock_Unlock(&pf->lock);
    }
}

static void cb_stop_pf_ring(Thread* th, cb_pf_ring_t* pf, bool* active) {
    if(*active && *th) {
        LightLock_Lock(&pf->lock);
        pf->stop = true;
        CondVar_Broadcast(&pf->canProd);
        CondVar_Broadcast(&pf->canCons);
        LightLock_Unlock(&pf->lock);
        threadJoin(*th, U64_MAX);
        threadFree(*th);
    }
    *th = NULL;
    *active = false;
}

static void cb_draw_install_ui(
    const char* stage, const char* name, bool delAfter,
    const char* modeTag, u64 off, u64 fsz, u64 t0, u64 now,
    u32 allocBytes, const fb_report_t* rep,
    bool showPerf, u64 sdTicks, u64 amTicks, u64 waitTicks, u64 drawTicks, u32 blkCnt,
    int batchCur, int batchTot
) {
    if(lcd_power_is_off()) return;
    if(!ui_frame_begin()) return;
    double sec = (now > t0) ? ((double)(now - t0) / 1000.0) : 0.001;
    u32 _mUsedB = 0, _mFreeB = 0; settings_get_heap_mem(&_mUsedB, &_mFreeB, NULL);
    double mUsed = (double)_mUsedB / 1048576.0;
    double mFree = (double)_mFreeB / 1048576.0;
    double bMib  = (double)allocBytes / 1048576.0;

    char etaStr[16];
    u64 rateBps = (now > t0 && off > 0) ? ((off * 1000ULL) / (now - t0)) : 0ULL;
    if(fsz > off) font12_format_eta(fsz - off, rateBps, etaStr, sizeof(etaStr));
    else snprintf(etaStr, sizeof(etaStr), "00:00");

    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
    fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(124, 58, 237));
    char hdrTitle[80];
    if(batchTot > 1) snprintf(hdrTitle, sizeof(hdrTitle), TR(STR_CB_BATCH_TITLE_FMT), batchCur, batchTot);
    else snprintf(hdrTitle, sizeof(hdrTitle), "%s", TR(STR_CB_INSTALL_TITLE));
    font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), hdrTitle);
    fb_draw_topbar_status();

    char info[640];
    snprintf(info, sizeof(info),
        TR(STR_CB_INST_INFO_FMT),
        stage, delAfter ? TR(STR_CB_INST_ACT_DEL) : TR(STR_CB_INST_ACT), modeTag,
        name,
        (double)off / 1048576.0, (double)fsz / 1048576.0,
        fsz ? ((double)off * 100.0 / (double)fsz) : 0.0,
        ((double)off / 1048576.0) / sec, sec, etaStr,
        mUsed, mFree, bMib);
    int y = font12_draw_text(GFX_TOP, 14, 32, 372, RGB8(230, 236, 245), info);

    if(fb_report_has(rep)) {
        char rline[128];
        snprintf(rline, sizeof(rline), TR(STR_CB_DEG_LINE_FMT), fb_report_text(rep));
        y = font12_draw_text(GFX_TOP, 14, y + 2, 372, RGB8(251, 191, 36), rline);
    }

    if(showPerf) {
        double sdS   = (double)sdTicks   / (double)SYSCLOCK_ARM11;
        double amS   = (double)amTicks   / (double)SYSCLOCK_ARM11;
        double waitS = (double)waitTicks / (double)SYSCLOCK_ARM11;
        double drawS = (double)drawTicks / (double)SYSCLOCK_ARM11;
        char pline[160];
        snprintf(pline, sizeof(pline),
            TR(STR_CB_PERF_FMT),
            sdS, amS, waitS, drawS,
            (unsigned long long)(now >= t0 ? (now - t0) : 0),
            (unsigned long)blkCnt);
        font12_draw_text(GFX_TOP, 14, y + 2, 372, RGB8(147, 197, 253), pline);
    }

    font12_draw_text(GFX_TOP, 14, 184, 372, RGB8(148, 163, 184), TR(STR_CB_HOLD_B_CANCEL));
    fb_draw_progress(GFX_TOP, 14, 204, 372, 20, fsz ? (float)off / (float)fsz : 0.0f,
        RGB8(52, 199, 89), RGB8(34, 40, 52), RGB8(90, 105, 130));

    fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));
    fb_fill_rect(GFX_BOTTOM, 10, 14, 300, 76, RGB8(26, 32, 46));
    fb_draw_rect_outline(GFX_BOTTOM, 10, 14, 300, 76, RGB8(64, 78, 108));
    char binfo[256];
    snprintf(binfo, sizeof(binfo),
        TR(STR_CB_BOT_INST_FMT),
        modeTag, mUsed, mFree, bMib, showPerf ? TR(STR_VAL_ON) : TR(STR_VAL_OFF));
    font12_draw_text(GFX_BOTTOM, 18, 22, 284, RGB8(215, 226, 240), binfo);
    font12_draw_text(GFX_BOTTOM, 14, 112, 292, RGB8(148, 163, 184), TR(STR_CB_BOT_INST_HINT));

    ui_frame_end();
}

static bool cb_alloc_buffers(u8* bufs[5], u32 blkSz, int count) {
    for(int i = 0; i < 5; i++) bufs[i] = NULL;
    for(int i = 0; i < count; i++) {
        bufs[i] = (u8*)memalign(0x1000, blkSz);
        if(!bufs[i]) {
            for(int j = 0; j < i; j++) { free(bufs[j]); bufs[j] = NULL; }
            return false;
        }
    }
    return true;
}

static bool cb_install_one(cb_ctx_t* c, const char* fullPath, const char* name, bool delAfter,
                           int batchCur, int batchTot, bool* outCanceled, char* err, size_t errSz) {
    u16 u16b[512]; FS_Path fsp; Handle fh = 0, amh = 0; u64 fsz = 0, tid = 0, off = 0;
    u32 prevFsPrio = 0; bool restFsPrio = false;
    s32 origThPrio = 0x30; bool restThPrio = false;
    bool ok = false, canceled = false;
    bool isN3ds = false; APT_CheckNew3DS(&isN3ds);

    fb_report_t rep;
    fb_report_reset(&rep);

    /* 读取当前本地块配置 */
    int reqBlkIdx = (g_settings.localBlkIdx < CFG_LBLK_COUNT) ? g_settings.localBlkIdx : CFG_LBLK_1M;
    bool reqDbl = (g_settings.localDblBuf != 0);
    int reqPfSlotIdx = (g_settings.localPrefetchSlots < CFG_PF_SLOT_COUNT) ? g_settings.localPrefetchSlots : CFG_PF_SLOT_1;
    int reqPfSlots = (int)g_cfgPrefetchSlots[reqPfSlotIdx];
    bool reqPrefetch = (g_settings.localPrefetch == CFG_PF_CORE2);
    bool canPrefetch = reqPrefetch && isN3ds;
    if(reqPrefetch && !isN3ds) fb_report_add(&rep, "%s", TR(STR_CB_DEG_OLD3DS));
    int reqBufCnt = (reqDbl && canPrefetch) ? (1 + reqPfSlots) : 1;
    int fsPrioIdx = (g_settings.localFsPrioIdx < CFG_FS_PRIO_COUNT) ? g_settings.localFsPrioIdx : 0;
    /* 线程优先级固定默认 0x18 */
    int refIdx = (g_settings.localRefreshIdx < CFG_REF_COUNT) ? g_settings.localRefreshIdx : CFG_REF_1S;
    u32 refMs = g_cfgRefreshMs[refIdx];
    bool perfDebug = (g_settings.localPerfDebug != 0);

    /* 无阻塞逐级回落分配：先降预读槽位 -> 退单缓冲 -> 按 2M->1M->512K->256K->128K 降块 */
    u8* bufs[5] = { NULL, NULL, NULL, NULL, NULL };
    int actualBlkIdx = reqBlkIdx;
    int actualBufCnt = reqBufCnt;
    bool allocated = false;

    if(cb_alloc_buffers(bufs, g_cfgLocalBlkBytes[reqBlkIdx], reqBufCnt)) {
        allocated = true;
    } else {
        for(int cnt = reqBufCnt - 1; cnt >= 1; cnt--) {
            if(cb_alloc_buffers(bufs, g_cfgLocalBlkBytes[reqBlkIdx], cnt)) {
                actualBufCnt = cnt;
                allocated = true;
                if(cnt >= 2) fb_report_add(&rep, TR(STR_CB_DEG_PF_SLOT_FMT), reqBufCnt - 1, cnt - 1);
                else fb_report_add(&rep, "%s", TR(STR_CB_DEG_MULTI_TO_SINGLE));
                break;
            }
        }
        if(!allocated) {
            actualBufCnt = 1;
            for(int idx = reqBlkIdx - 1; idx >= CFG_LBLK_128K; idx--) {
                if(cb_alloc_buffers(bufs, g_cfgLocalBlkBytes[idx], 1)) {
                    actualBlkIdx = idx;
                    allocated = true;
                    break;
                }
            }
            if(allocated) {
                if(reqBufCnt >= 2) {
                    fb_report_add(&rep, TR(STR_CB_DEG_BUFM_FMT),
                        s_cbBlkNames[reqBlkIdx], reqBufCnt, s_cbBlkNames[actualBlkIdx]);
                } else {
                    fb_report_add(&rep, TR(STR_CB_DEG_BUFS_FMT),
                        s_cbBlkNames[reqBlkIdx], s_cbBlkNames[actualBlkIdx]);
                }
            }
        }
    }

    if(!allocated) {
        snprintf(err, errSz, "%s", TR(STR_CB_ERR_OOM_128K));
        cb_log(c, TR(STR_CB_LOG_OOM_128K));
        sound_play_err();
        return false;
    }

    u32 blkSz = g_cfgLocalBlkBytes[actualBlkIdx];
    u32 allocBytes = blkSz * (u32)actualBufCnt;

    /* 预读线程判定：Old 3DS 无核 2 强制退回同步 */
    bool usePfThread = (canPrefetch && actualBufCnt >= 2);

    /* 安装期间禁止休眠 + 应用共享 FS 优先级与线程优先级 */
    aptSetSleepAllowed(false);
    cb_apply_arch_prio(c->arch);
    if(fsPrioIdx != CFG_FS_PRIO_DEFAULT) {
        s32 pval = g_cfgFsPrioVals[fsPrioIdx];
        if(R_SUCCEEDED(FSUSER_GetPriority(&prevFsPrio)) && R_SUCCEEDED(FSUSER_SetPriority((u32)pval))) {
            restFsPrio = true;
        }
    }
    s32 targetThPrio = 0x18;
    if(R_SUCCEEDED(svcGetThreadPriority(&origThPrio, CUR_THREAD_HANDLE)) && origThPrio != targetThPrio) {
        if(R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, targetThPrio))) restThPrio = true;
    }

    /* 滴答与耗时统计 */
    u64 t0 = osGetTime(), lastDraw = 0;
    u64 syncReadTicks = 0, amWriteTicks = 0, waitPfTicks = 0, drawTicks = 0;
    u32 blkCnt = 0;

    cb_pf_ring_t pf;
    memset(&pf, 0, sizeof(pf));
    Thread pfTh = NULL;
    bool pfActive = false;

    char modeTag[64];
    if(R_SUCCEEDED(cb_make_u16_path(&fsp, u16b, 512, fullPath)) &&
       R_SUCCEEDED(FSUSER_OpenFile(&fh, c->arch, fsp, FS_OPEN_READ, 0)) &&
       R_SUCCEEDED(FSFILE_GetSize(fh, &fsz)) && fsz > 0) {
        if(fsPrioIdx != CFG_FS_PRIO_DEFAULT) {
            FSFILE_SetPriority(fh, (u32)g_cfgFsPrioVals[fsPrioIdx]);
        }

        u32 firstWant = (fsz < blkSz) ? (u32)fsz : blkSz;
        u32 curGot = 0;
        u64 rk0 = svcGetSystemTick();
        Result rFirst = FSFILE_Read(fh, &curGot, 0, bufs[0], firstWant);
        syncReadTicks += (svcGetSystemTick() - rk0);

        if(R_SUCCEEDED(rFirst) && curGot > 0 &&
           R_SUCCEEDED(cia_prepare_and_start_ex(bufs[0], curGot, fsz, &tid, &amh, err, errSz))) {
            ok = true;
            t0 = osGetTime();

            /* 若还有后续数据且启用后台预读线程，启动常驻核 2 环形预读线程 */
            if(usePfThread && curGot < fsz) {
                pf.fh = fh;
                for(int i = 0; i < actualBufCnt; i++) pf.bufs[i] = bufs[i];
                pf.ringCap = actualBufCnt;
                pf.head = 1 % actualBufCnt;
                pf.tail = 1 % actualBufCnt;
                pf.filled = 0;
                pf.inUse = 1; /* bufs[0] 当前由主线程持有 */
                pf.blkSz = blkSz;
                pf.fsz = fsz;
                pf.nextOff = curGot;
                pf.eof = false;
                pf.stop = false;
                pf.readFailed = false;
                pf.sdReadTicks = 0;
                LightLock_Init(&pf.lock);
                CondVar_Init(&pf.canProd);
                CondVar_Init(&pf.canCons);

                pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, 0x18, 2, false);
                if(!pfTh) {
                    pfTh = threadCreate(cb_pf_worker, &pf, 0x4000, 0x30, 2, false);
                    if(pfTh) fb_report_add(&rep, "%s", TR(STR_CB_DEG_PF_PRIO));
                }
                if(pfTh) {
                    pfActive = true;
                } else {
                    fb_report_add(&rep, "%s", TR(STR_CB_DEG_PF_FAIL));
                }
            }

            char pfTag[24];
            if(pfActive) snprintf(pfTag, sizeof(pfTag), TR(STR_CB_TAG_CORE2_FMT), actualBufCnt - 1);
            else snprintf(pfTag, sizeof(pfTag), "%s", actualBufCnt >= 2 ? TR(STR_CB_TAG_DBL_SYNC) : TR(STR_CB_TAG_SGL_SYNC));
            snprintf(modeTag, sizeof(modeTag), "%s%s%s%s",
                s_cbBlkNames[actualBlkIdx], pfTag,
                refMs == 0 ? TR(STR_CB_TAG_NOREF) : "",
                perfDebug ? " DBG" : "");

            /* 进入搬运循环前先画 1 帧，确保不刷新模式下也有清晰起始提示 */
            {
                u64 dk0 = svcGetSystemTick();
                cb_draw_install_ui(TR(STR_CB_STAGE_INSTALLING), name, delAfter, modeTag, 0, fsz, t0, t0,
                    allocBytes, &rep, perfDebug, syncReadTicks, amWriteTicks, waitPfTicks, drawTicks, blkCnt,
                    batchCur, batchTot);
                drawTicks += (svcGetSystemTick() - dk0);
                lastDraw = t0;
            }

            int curSlot = 0;
            while(ok && off < fsz && aptMainLoop()) {
                hidScanInput();
                u32 kd = hidKeysDown(), kh = hidKeysHeld();
                if(lcd_power_handle_wake(kd, kh)) {
                    lastDraw = 0;
                } else if(kd & KEY_L) {
                    lcd_power_toggle();
                    if(!lcd_power_is_off()) lastDraw = 0;
                } else if((kd | kh) & KEY_B) {
                    ok = false; canceled = true; snprintf(err, errSz, "%s", TR(STR_CB_ERR_CANCELED)); break;
                }

                u64 wk0 = svcGetSystemTick();
                u32 wr = 0;
                Result wRes = FSFILE_Write(amh, &wr, off, bufs[curSlot], curGot, 0);
                amWriteTicks += (svcGetSystemTick() - wk0);
                if(R_FAILED(wRes) || wr != curGot) {
                    ok = false; ctr_err_format(wRes, TR(STR_ERR_WRITE_PREFIX), err, errSz); break;
                }
                off += wr;
                blkCnt++;

                u64 now = osGetTime();
                if(!lcd_power_is_off() && ((refMs > 0 && (now - lastDraw >= refMs)) || lastDraw == 0)) {
                    lastDraw = now;
                    u64 totalSdTicks = syncReadTicks;
                    if(pfActive) {
                        LightLock_Lock(&pf.lock);
                        totalSdTicks += pf.sdReadTicks;
                        LightLock_Unlock(&pf.lock);
                    }
                    u64 dk0 = svcGetSystemTick();
                    cb_draw_install_ui(TR(STR_CB_STAGE_INSTALLING), name, delAfter, modeTag, off, fsz, t0, now,
                        allocBytes, &rep, perfDebug, totalSdTicks, amWriteTicks, waitPfTicks, drawTicks, blkCnt,
                        batchCur, batchTot);
                    drawTicks += (svcGetSystemTick() - dk0);
                }

                if(off >= fsz) break;

                if(pfActive) {
                    u64 lk0 = svcGetSystemTick();
                    LightLock_Lock(&pf.lock);
                    /* 释放主线程刚写完的槽位，唤醒后台预读线程继续填槽 */
                    pf.inUse--;
                    CondVar_Signal(&pf.canProd);
                    while(pf.filled == 0 && !pf.eof && !pf.readFailed) {
                        CondVar_Wait(&pf.canCons, &pf.lock);
                    }
                    if(pf.filled > 0) {
                        curSlot = pf.head;
                        curGot = pf.slotLen[curSlot];
                        pf.head = (pf.head + 1) % pf.ringCap;
                        pf.filled--;
                        /* inUse 保持不变：该槽位从队列转为主线程持有 */
                    } else {
                        ok = false;
                        ctr_err_format(pf.readRes, TR(STR_ERR_PF_PREFIX), err, errSz);
                    }
                    LightLock_Unlock(&pf.lock);
                    waitPfTicks += (svcGetSystemTick() - lk0);
                } else {
                    curSlot = (actualBufCnt >= 2) ? ((curSlot + 1) % actualBufCnt) : 0;
                    u32 want = ((fsz - off) < blkSz) ? (u32)(fsz - off) : blkSz;
                    u64 rk = svcGetSystemTick();
                    Result rr = FSFILE_Read(fh, &curGot, off, bufs[curSlot], want);
                    syncReadTicks += (svcGetSystemTick() - rk);
                    if(R_FAILED(rr) || curGot == 0) {
                        ok = false; ctr_err_format(rr, TR(STR_ERR_READ_PREFIX), err, errSz); break;
                    }
                }
            }

            cb_stop_pf_ring(&pfTh, &pf, &pfActive);

            /* 结束 / 取消 / 报错时强制恢复刷新结果（尤其是“不刷新”档位） */
            {
                u64 now = osGetTime();
                u64 totalSdTicks = syncReadTicks + pf.sdReadTicks;
                const char* endStage = ok ? TR(STR_CB_STAGE_FINISHING) : (canceled ? TR(STR_CB_STAGE_CANCELED) : TR(STR_CB_STAGE_FAILED));
                u64 dk0 = svcGetSystemTick();
                cb_draw_install_ui(endStage, name, delAfter, modeTag, off, fsz, t0, now,
                    allocBytes, &rep, perfDebug, totalSdTicks, amWriteTicks, waitPfTicks, drawTicks, blkCnt,
                    batchCur, batchTot);
                drawTicks += (svcGetSystemTick() - dk0);
            }

            if(ok) {
                if(R_FAILED(cia_finish_and_seed(amh, tid, err, errSz))) ok = false;
            } else {
                AM_CancelCIAInstall(amh);
            }

            /* 记录浓缩降级报告与调试打点结果到下屏日志 */
            if(fb_report_has(&rep)) {
                char rmsg[120];
                snprintf(rmsg, sizeof(rmsg), TR(STR_LOG_DEGRADE_FMT), fb_report_text(&rep));
                cb_log(c, rmsg);
            }
            if(perfDebug) {
                u64 totalMs = osGetTime() - t0;
                double sdS   = (double)(syncReadTicks + pf.sdReadTicks) / (double)SYSCLOCK_ARM11;
                double amS   = (double)amWriteTicks / (double)SYSCLOCK_ARM11;
                double waitS = (double)waitPfTicks  / (double)SYSCLOCK_ARM11;
                double drawS = (double)drawTicks    / (double)SYSCLOCK_ARM11;
                char pmsg[120];
                snprintf(pmsg, sizeof(pmsg), TR(STR_CB_LOG_PERF_FMT),
                    totalMs / 1000.0, sdS, amS, waitS, drawS);
                cb_log(c, pmsg);
            }
        } else if(!err[0]) {
            ctr_err_format(rFirst, TR(STR_ERR_FIRST_READ_PREFIX), err, errSz);
        }
    } else {
        snprintf(err, errSz, "%s", TR(STR_CB_ERR_OPEN));
    }

    if(fh) FSFILE_Close(fh);
    if(restFsPrio) FSUSER_SetPriority(prevFsPrio);
    if(restThPrio) svcSetThreadPriority(CUR_THREAD_HANDLE, origThPrio);
    aptSetSleepAllowed(true);
    for(int i = 0; i < 5; i++) { if(bufs[i]) free(bufs[i]); }
    if(ok && delAfter) cb_del_file(c->arch, fullPath);
    if(ok) smdh_cache_invalidate(c->smdh, fullPath);
    if(outCanceled) *outCanceled = canceled;
    if(!ok || batchTot <= 1 || batchCur >= batchTot) lcd_power_wake();
    if(ok) sound_play_ok(); else if(!canceled) sound_play_err();
    return ok;
}

static void cb_draw_top_list(cb_ctx_t* c) {
    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
    fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(124, 58, 237));
    int marked = cb_count_marked(c);
    char hdr[80];
    if(marked > 0) snprintf(hdr, sizeof(hdr), TR(STR_CB_LIST_SEL_FMT), TR(STR_CB_LIST_TITLE), marked);
    else snprintf(hdr, sizeof(hdr), "%s", TR(STR_CB_LIST_TITLE));
    font12_draw_text(GFX_TOP, 10, 6, 310, RGB8(255, 255, 255), hdr);
    fb_draw_topbar_status();
    if(c->count == 0) font12_draw_text(GFX_TOP, 14, 48, 372, RGB8(148, 163, 184), TR(STR_CB_EMPTY_DIR));
    int top = c->cur >= 10 ? c->cur - 9 : 0;
    for(int i = top; i < c->count && i < top + 10; i++) {
        int y = 30 + (i - top) * 20;
        if(i == c->cur) fb_fill_rect(GFX_TOP, 6, y - 2, 388, 18, RGB8(59, 130, 246));
        else if(c->items[i].marked) fb_fill_rect(GFX_TOP, 6, y - 2, 388, 18, RGB8(22, 52, 46));
        char line[140];
        if(c->items[i].isDir) snprintf(line, sizeof(line), "/%.42s", c->items[i].name);
        else if(c->items[i].marked) snprintf(line, sizeof(line), "[*] %.30s (%.1fM)", c->items[i].name, c->items[i].size / 1048576.0);
        else snprintf(line, sizeof(line), "%.34s (%.1fM)", c->items[i].name, c->items[i].size / 1048576.0);
        u32 col = (i == c->cur) ? RGB8(255,255,255)
                : (c->items[i].marked ? RGB8(134,239,172)
                : (c->items[i].isDir ? RGB8(147,197,253) : RGB8(225,232,242)));
        font12_draw_text(GFX_TOP, 10, y, 380, col, line);
    }
}

static void cb_draw_bot_panel(cb_ctx_t* c, bool allowIcon) {
    fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
    char pathHdr[128];
    snprintf(pathHdr, sizeof(pathHdr), c->truncated ? TR(STR_CB_PATH_TRUNC_FMT) : TR(STR_CB_PATH_FMT), c->cwd, c->count);
    font12_draw_text(GFX_BOTTOM, 10, 4, 300, RGB8(147, 197, 253), pathHdr);

    u32 _mUsedB = 0, _mFreeB = 0; settings_get_heap_mem(&_mUsedB, &_mFreeB, NULL);
    double mUsed = (double)_mUsedB / 1048576.0;
    double mFree = (double)_mFreeB / 1048576.0;
    double cfgBuf = (double)cb_calc_cfg_buf_bytes() / 1048576.0;
    char memLine[128];
    snprintf(memLine, sizeof(memLine), TR(STR_CB_MEM_FMT), mUsed, mFree, cfgBuf);
    font12_draw_text(GFX_BOTTOM, 10, 19, 300, RGB8(134, 239, 172), memLine);

    int logTitleY = 36;
    if(c->curInfo && c->curInfo->valid) {
        const smdh_info_t* mi = c->curInfo;
        fb_fill_rect(GFX_BOTTOM, 8, 36, 304, 58, RGB8(28, 34, 48));
        fb_draw_rect_outline(GFX_BOTTOM, 8, 36, 304, 58, RGB8(64, 80, 112));
        if(allowIcon && mi->hasIcon) {
            fb_draw_smdh_icon(GFX_BOTTOM, 13, 41, mi->icon48);
        } else {
            fb_fill_rect(GFX_BOTTOM, 13, 41, 48, 48, RGB8(38, 48, 68));
            fb_draw_rect_outline(GFX_BOTTOM, 13, 41, 48, 48, RGB8(90, 110, 145));
            font12_draw_text(GFX_BOTTOM, 26, 59, 30, RGB8(180, 200, 230), "CIA");
        }
        const char* tname = mi->title[0] ? mi->title : (c->count > 0 ? c->items[c->cur].name : "-");
        char sub1[80], sub2[96], ciaVer[16], instVer[16];
        smdh_format_ver(mi->ciaVersion, ciaVer, sizeof(ciaVer));
        if(mi->publisher[0]) snprintf(sub1, sizeof(sub1), "%.30s", mi->publisher);
        else snprintf(sub1, sizeof(sub1), "TID %016llX", (unsigned long long)mi->titleId);

        if(mi->installed) {
            smdh_format_ver(mi->installedVer, instVer, sizeof(instVer));
            snprintf(sub2, sizeof(sub2), TR(STR_SMDH_INSTALLED_FMT), smdh_category_label(mi->titleId), ciaVer, instVer);
        } else {
            snprintf(sub2, sizeof(sub2), TR(STR_SMDH_NOT_INST_FMT), smdh_category_label(mi->titleId), ciaVer);
        }
        font12_draw_text(GFX_BOTTOM, 67, 40, 240, RGB8(255, 255, 255), tname);
        font12_draw_text(GFX_BOTTOM, 67, 56, 240, RGB8(148, 163, 184), sub1);
        font12_draw_text(GFX_BOTTOM, 67, 72, 240, mi->installed ? RGB8(134, 239, 172) : RGB8(251, 191, 36), sub2);
        logTitleY = 98;
    }

    font12_draw_text(GFX_BOTTOM, 10, logTitleY, 300, RGB8(196, 181, 253), TR(STR_LOG_HEADER));
    int ly = logTitleY + 15;
    int maxLogs = (logTitleY > 50) ? 4 : 7;
    int startLog = (c->logCnt > maxLogs) ? (c->logCnt - maxLogs) : 0;
    for(int i = startLog; i < c->logCnt && ly < 182; i++) {
        ly = font12_draw_text(GFX_BOTTOM, 10, ly, 300, RGB8(215, 226, 240), c->logs[i]);
    }
    font12_draw_text(GFX_BOTTOM, 10, 192, 300, RGB8(148, 163, 184), TR(STR_CB_HINT));
}

static bool cb_confirm(cb_ctx_t* c, const char* title, const char* name, u32 col) {
    if(ui_frame_begin()) {
        cb_draw_top_list(c);
        cb_draw_bot_panel(c, false);
        /* Semi-transparent hardware dim backdrop */
        fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGBA8(8, 12, 20, 175));
        fb_fill_rect(GFX_BOTTOM, 16, 70, 288, 96, RGB8(30, 36, 50));
        fb_draw_rect_outline(GFX_BOTTOM, 16, 70, 288, 96, col);
        char msg[320]; snprintf(msg, sizeof(msg), TR(STR_CB_CONFIRM_FMT), title, name);
        font12_draw_text(GFX_BOTTOM, 26, 82, 268, RGB8(255, 220, 220), msg);
        ui_frame_end();
    }
    while(aptMainLoop()) {
        hidScanInput(); u32 d = hidKeysDown();
        if(d & KEY_A) return true;
        if(d & (KEY_B | KEY_START)) return false;
        gspWaitForVBlank();
    }
    return false;
}

static void cb_reset_hover(cb_ctx_t* c, u64 now) {
    c->curInfo = NULL;
    c->hoverSince = now;
    c->hoverLoaded = false;
    if(c->count > 0 && c->cur >= 0 && c->cur < c->count) {
        cb_entry_t* it = &c->items[c->cur];
        if(!it->isDir && cia_ends_with_ext(it->name)) {
            char full[600];
            cb_join_path(full, sizeof(full), c->cwd, it->name);
            const smdh_info_t* hit = smdh_cache_lookup(c->smdh, full, ctr_i18n_active_code());
            if(hit) {
                c->curInfo = hit;
                c->hoverLoaded = true;
            }
        } else {
            c->hoverLoaded = true;
        }
    } else {
        c->hoverLoaded = true;
    }
}

static void cb_run_batch(cb_ctx_t* c, bool delAfter) {
    int total = cb_count_marked(c);
    if(total <= 0) return;
    char titleBuf[96];
    snprintf(titleBuf, sizeof(titleBuf), delAfter ? TR(STR_CB_CONFIRM_BATCH_DEL_FMT) : TR(STR_CB_CONFIRM_BATCH_INST_FMT), total);
    if(!cb_confirm(c, titleBuf, c->cwd, delAfter ? RGB8(245, 158, 11) : RGB8(59, 130, 246))) return;

    int doneIdx = 0, okCnt = 0, failCnt = 0;
    bool aborted = false;
    for(int i = 0; i < c->count; i++) {
        if(c->items[i].isDir || !c->items[i].marked) continue;
        doneIdx++;
        char full[600], err[128] = {0}, lm[104];
        cb_join_path(full, sizeof(full), c->cwd, c->items[i].name);
        bool canceled = false;
        bool ok = cb_install_one(c, full, c->items[i].name, delAfter, doneIdx, total, &canceled, err, sizeof(err));
        if(ok) {
            okCnt++;
            c->items[i].marked = false;
            snprintf(lm, sizeof(lm), delAfter ? TR(STR_CB_LOG_INST_DEL_FMT) : TR(STR_CB_LOG_INSTALLED_FMT), c->items[i].name);
        } else {
            failCnt++;
            snprintf(lm, sizeof(lm), TR(STR_CB_LOG_FAIL_FMT), err);
        }
        cb_log(c, lm);
        if(canceled) { aborted = true; break; }
    }
    lcd_power_wake();
    char sumMsg[104];
    snprintf(sumMsg, sizeof(sumMsg), aborted ? TR(STR_CB_LOG_BATCH_ABORT_FMT) : TR(STR_CB_LOG_BATCH_DONE_FMT), okCnt, failCnt);
    cb_log(c, sumMsg);
    if(delAfter && okCnt > 0) cb_scan(c, c->cur);
}

void cia_browser_run(void) {
    cb_ctx_t* c = (cb_ctx_t*)calloc(1, sizeof(cb_ctx_t));
    if(!c) return;
    if(R_FAILED(FSUSER_OpenArchive(&c->arch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) { free(c); return; }
    cb_apply_arch_prio(c->arch);
    c->smdh = smdh_cache_create();

    snprintf(c->cwd, sizeof(c->cwd), "/");
    {
        char defDir[256] = {0};
        dir_picker_load_current(defDir, sizeof(defDir));
        const char* p = (strncmp(defDir, "sdmc:", 5) == 0) ? defDir + 5 : defDir;
        if(p[0] == '/') snprintf(c->cwd, sizeof(c->cwd), "%s", p);
    }
    cb_norm_cwd(c->cwd);
    cb_scan(c, 0);
    if(c->count == 0 && strcmp(c->cwd, "/") != 0) { strcpy(c->cwd, "/"); cb_scan(c, 0); }
    { char initMsg[120]; snprintf(initMsg, sizeof(initMsg), TR(STR_CB_LOG_INIT_DIR_FMT), c->count, c->cwd); cb_log(c, initMsg); }

    hidScanInput(); hidKeysDown();
    bool needDraw = true;
    u64 repTime = 0; u32 repKey = 0;
    cb_reset_hover(c, osGetTime());
    while(aptMainLoop()) {
        hidScanInput(); u32 d = hidKeysDown(), held = hidKeysHeld();
        u64 now = osGetTime();
        if(d & (KEY_UP | KEY_DOWN)) { repKey = d & (KEY_UP | KEY_DOWN); repTime = now + 260; }
        else if((held & repKey) && repKey && now >= repTime) { d |= repKey; repTime = now + 55; }
        else if(!(held & (KEY_UP | KEY_DOWN))) repKey = 0;

        if(d & KEY_START) break;
        if(d & KEY_SELECT) { settings_menu_run(); cb_apply_arch_prio(c->arch); cb_reset_hover(c, osGetTime()); needDraw = true; continue; }
        if(d & KEY_B) {
            cb_norm_cwd(c->cwd);
            if(strcmp(c->cwd, "/") == 0) break;
            char* sl = strrchr(c->cwd, '/');
            if(sl && sl != c->cwd) *sl = '\0'; else strcpy(c->cwd, "/");
            cb_scan(c, 0); cb_reset_hover(c, now); needDraw = true;
        }
        if(c->count > 0) {
            if(c->cur >= c->count) c->cur = c->count - 1;
            int prevCur = c->cur;
            if(d & KEY_UP) { c->cur = (c->cur - 1 + c->count) % c->count; needDraw = true; }
            if(d & KEY_DOWN) { c->cur = (c->cur + 1) % c->count; needDraw = true; }
            if(d & KEY_L) { c->cur = (c->cur > 10) ? c->cur - 10 : 0; needDraw = true; }
            if(d & KEY_R) { c->cur = (c->cur + 10 < c->count) ? c->cur + 10 : c->count - 1; needDraw = true; }

            if(d & KEY_RIGHT) {
                cb_entry_t* curIt = &c->items[c->cur];
                if(!curIt->isDir && cia_ends_with_ext(curIt->name)) {
                    curIt->marked = !curIt->marked;
                    if(c->cur + 1 < c->count) c->cur++;
                    needDraw = true;
                }
            }
            if(d & KEY_LEFT) {
                int ciaCnt = 0, mkCnt = 0;
                for(int i = 0; i < c->count; i++) {
                    if(!c->items[i].isDir && cia_ends_with_ext(c->items[i].name)) {
                        ciaCnt++;
                        if(c->items[i].marked) mkCnt++;
                    }
                }
                if(ciaCnt > 0) {
                    bool setVal = (mkCnt < ciaCnt);
                    for(int i = 0; i < c->count; i++) {
                        if(!c->items[i].isDir && cia_ends_with_ext(c->items[i].name)) {
                            c->items[i].marked = setVal;
                        }
                    }
                    needDraw = true;
                }
            }

            if(c->cur != prevCur) cb_reset_hover(c, now);

            cb_entry_t* it = &c->items[c->cur];
            char full[600];
            cb_join_path(full, sizeof(full), c->cwd, it->name);
            bool isCia = !it->isDir && cia_ends_with_ext(it->name);
            int marked = cb_count_marked(c);

            if(d & KEY_A) {
                if(marked > 0 && !it->isDir) {
                    cb_run_batch(c, false);
                    cb_reset_hover(c, osGetTime());
                    needDraw = true;
                } else if(it->isDir) {
                    char prevCwd[512];
                    int saveCur = c->cur;
                    snprintf(prevCwd, sizeof(prevCwd), "%s", c->cwd);
                    snprintf(c->cwd, sizeof(c->cwd), "%.*s", (int)(sizeof(c->cwd) - 1), full);
                    Result sr = cb_scan_ex(c, 0);
                    char lm[120];
                    if(R_FAILED(sr)) {
                        snprintf(c->cwd, sizeof(c->cwd), "%s", prevCwd);
                        cb_scan_ex(c, saveCur);
                        snprintf(lm, sizeof(lm), TR(STR_CB_LOG_OPEN_DIR_ERR_FMT), (unsigned long)sr, full);
                    } else {
                        snprintf(lm, sizeof(lm), TR(STR_CB_LOG_DIR_FMT), c->count, c->cwd);
                    }
                    cb_log(c, lm);
                    cb_reset_hover(c, osGetTime());
                    needDraw = true;
                } else if(isCia) {
                    if(cb_confirm(c, TR(STR_CB_CONFIRM_INSTALL), it->name, RGB8(59, 130, 246))) {
                        char err[128] = {0}, lm[88];
                        bool ok = cb_install_one(c, full, it->name, false, 1, 1, NULL, err, sizeof(err));
                        snprintf(lm, sizeof(lm), ok ? TR(STR_CB_LOG_INSTALLED_FMT) : TR(STR_CB_LOG_FAIL_FMT), ok ? it->name : err);
                        cb_log(c, lm);
                        cb_reset_hover(c, osGetTime());
                    }
                    needDraw = true;
                }
            } else if(d & KEY_X) {
                if(marked > 0) {
                    cb_run_batch(c, true);
                    cb_reset_hover(c, osGetTime());
                    needDraw = true;
                } else if(isCia) {
                    if(cb_confirm(c, TR(STR_CB_CONFIRM_INST_DEL), it->name, RGB8(245, 158, 11))) {
                        char err[128] = {0}, lm[88];
                        bool ok = cb_install_one(c, full, it->name, true, 1, 1, NULL, err, sizeof(err));
                        snprintf(lm, sizeof(lm), ok ? TR(STR_CB_LOG_INST_DEL_FMT) : TR(STR_CB_LOG_FAIL_FMT), ok ? it->name : err);
                        cb_log(c, lm);
                        if(ok) cb_scan(c, c->cur);
                        cb_reset_hover(c, osGetTime());
                    }
                    needDraw = true;
                }
            } else if(d & KEY_Y) {
                int delIdx = c->cur;
                if(cb_confirm(c, it->isDir ? TR(STR_CB_CONFIRM_DEL_DIR) : TR(STR_CB_CONFIRM_DEL_FILE), it->name, RGB8(239, 68, 68))) {
                    Result dr = it->isDir ? cb_del_dir_rec(c->arch, full) : cb_del_file(c->arch, full);
                    char lm[88];
                    if(R_SUCCEEDED(dr)) {
                        smdh_cache_invalidate(c->smdh, full);
                        snprintf(lm, sizeof(lm), TR(STR_WEB_LOG_DEL_FMT), full);
                        cb_log(c, lm);
                        cb_scan_ex(c, delIdx);
                        cb_reset_hover(c, osGetTime());
                    } else {
                        snprintf(lm, sizeof(lm), TR(STR_CB_LOG_DEL_ERR_FMT), (unsigned long)dr, full);
                        cb_log(c, lm);
                    }
                }
                needDraw = true;
            }

            if(!c->hoverLoaded && (now - c->hoverSince >= 150) && !it->isDir && cia_ends_with_ext(it->name)) {
                c->curInfo = smdh_cache_load(c->smdh, c->arch, full, ctr_i18n_active_code());
                c->hoverLoaded = true;
                needDraw = true;
            }
        }
        if(needDraw) {
            needDraw = false;
            if(ui_frame_begin()) {
                cb_draw_top_list(c);
                cb_draw_bot_panel(c, true);
                ui_frame_end();
            }
        } else {
            gspWaitForVBlank();
        }
    }
    lcd_power_wake();
    smdh_cache_destroy(c->smdh);
    FSUSER_CloseArchive(c->arch);
    free(c->items);
    free(c);
}
