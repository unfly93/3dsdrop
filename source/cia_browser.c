#include "cia_browser.h"
#include "cia_install.h"
#include "font12.h"
#include "sound.h"
#include "settings.h"
#include <3ds.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CB_MAX_ENTRIES 256
#define CB_BUF_SIZE (1024 * 1024)

typedef struct { char name[256]; bool isDir; u64 size; } cb_entry_t;
typedef struct {
    FS_Archive arch; char cwd[512];
    cb_entry_t items[CB_MAX_ENTRIES]; int count, cur;
    char logs[10][120]; int logCnt;
} cb_ctx_t;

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
    u16 u16b[512]; FS_Path fsp; Handle dh = 0;
    Result r = cb_make_u16_path(&fsp, u16b, 512, dirPath);
    if(R_FAILED(r)) return r;
    r = FSUSER_OpenDirectory(&dh, arch, fsp);
    if(R_FAILED(r)) return r;

    FS_DirectoryEntry ents[8]; u32 cnt = 0;
    while(R_SUCCEEDED(FSDIR_Read(dh, &cnt, 8, ents)) && cnt > 0) {
        for(u32 i = 0; i < cnt; i++) {
            char nm[256] = {0};
            ssize_t l = utf16_to_utf8((uint8_t*)nm, ents[i].name, sizeof(nm) - 1);
            if(l <= 0) continue;
            nm[l] = '\0';
            if(strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
            char child[600];
            cb_join_path(child, sizeof(child), dirPath, nm);
            Result sub = (ents[i].attributes & FS_ATTRIBUTE_DIRECTORY)
                ? cb_del_dir_rec(arch, child)
                : cb_del_file(arch, child);
            if(R_FAILED(sub)) {
                FSDIR_Close(dh);
                return sub;
            }
        }
    }
    FSDIR_Close(dh);

    r = cb_make_u16_path(&fsp, u16b, 512, dirPath);
    if(R_FAILED(r)) return r;
    return FSUSER_DeleteDirectory(arch, fsp);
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
    cb_entry_t* tmp = (cb_entry_t*)malloc(sizeof(cb_entry_t) * CB_MAX_ENTRIES);
    if(!tmp) {
        FSDIR_Close(dh);
        return false;
    }
    int nCnt = 0;
    FS_DirectoryEntry ents[8]; u32 cnt = 0;
    while(nCnt < CB_MAX_ENTRIES && R_SUCCEEDED(FSDIR_Read(dh, &cnt, 8, ents)) && cnt > 0) {
        for(u32 i = 0; i < cnt && nCnt < CB_MAX_ENTRIES; i++) {
            char nm[256] = {0};
            ssize_t l = utf16_to_utf8((uint8_t*)nm, ents[i].name, sizeof(nm) - 1);
            if(l <= 0) continue;
            nm[l] = '\0';
            if(strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
            bool dir = (ents[i].attributes & FS_ATTRIBUTE_DIRECTORY) != 0;
            snprintf(tmp[nCnt].name, 256, "%s", nm);
            tmp[nCnt].isDir = dir;
            tmp[nCnt].size = ents[i].fileSize;
            nCnt++;
        }
    }
    FSDIR_Close(dh);
    if(nCnt > 1) qsort(tmp, (size_t)nCnt, sizeof(cb_entry_t), cb_cmp);
    memcpy(c->items, tmp, sizeof(cb_entry_t) * (size_t)nCnt);
    free(tmp);

    c->count = nCnt;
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
    u8* bufs[3];
    u32 slotLen[3];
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
    bool showPerf, u64 sdTicks, u64 amTicks, u64 waitTicks, u64 drawTicks, u32 blkCnt, int* botSync
) {
    double sec = (now > t0) ? ((double)(now - t0) / 1000.0) : 0.001;
    u32 _mUsedB = 0, _mFreeB = 0; settings_get_heap_mem(&_mUsedB, &_mFreeB, NULL);
    double mUsed = (double)_mUsedB / 1048576.0;
    double mFree = (double)_mFreeB / 1048576.0;
    double bMib  = (double)allocBytes / 1048576.0;

    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
    fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(124, 58, 237));
    font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), "本地安装 CIA");
    fb_draw_topbar_status();

    char info[640];
    snprintf(info, sizeof(info),
        "%s(%s)  [%s]\n"
        "文件: %.30s\n"
        "进度: %.2f / %.2f MiB (%.1f%%)\n"
        "均速: %.2f MiB/s   耗时: %.1f 秒\n"
        "内存: 用%.1f/剩%.1f MiB  缓冲: %.2f MiB",
        stage, delAfter ? "装并删" : "安装", modeTag,
        name,
        (double)off / 1048576.0, (double)fsz / 1048576.0,
        fsz ? ((double)off * 100.0 / (double)fsz) : 0.0,
        ((double)off / 1048576.0) / sec, sec,
        mUsed, mFree, bMib);
    int y = font12_draw_text(GFX_TOP, 14, 32, 372, RGB8(230, 236, 245), info);

    if(fb_report_has(rep)) {
        char rline[128];
        snprintf(rline, sizeof(rline), "降级: %.46s", fb_report_text(rep));
        y = font12_draw_text(GFX_TOP, 14, y + 2, 372, RGB8(251, 191, 36), rline);
    }

    if(showPerf) {
        double sdS   = (double)sdTicks   / (double)SYSCLOCK_ARM11;
        double amS   = (double)amTicks   / (double)SYSCLOCK_ARM11;
        double waitS = (double)waitTicks / (double)SYSCLOCK_ARM11;
        double drawS = (double)drawTicks / (double)SYSCLOCK_ARM11;
        char pline[160];
        snprintf(pline, sizeof(pline),
            "打点: SD %.2fs  AM %.2fs  等 %.2fs  刷 %.2fs\n"
            "总耗时: %llu ms   已搬运块: %lu",
            sdS, amS, waitS, drawS,
            (unsigned long long)(now >= t0 ? (now - t0) : 0),
            (unsigned long)blkCnt);
        font12_draw_text(GFX_TOP, 14, y + 2, 372, RGB8(147, 197, 253), pline);
    }

    font12_draw_text(GFX_TOP, 14, 184, 372, RGB8(148, 163, 184), "[B] 取消安装");
    fb_draw_progress(GFX_TOP, 14, 204, 372, 20, fsz ? (float)off / (float)fsz : 0.0f,
        RGB8(52, 199, 89), RGB8(34, 40, 52), RGB8(90, 105, 130));
    if(botSync && *botSync > 0) {
        (*botSync)--;
        fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));
        fb_fill_rect(GFX_BOTTOM, 10, 14, 300, 76, RGB8(26, 32, 46));
        fb_draw_rect_outline(GFX_BOTTOM, 10, 14, 300, 76, RGB8(64, 78, 108));
        char binfo[256];
        snprintf(binfo, sizeof(binfo),
            "模式: %s\n"
            "应用内存: 已用 %.1f / 剩余 %.1f MiB\n"
            "实际缓冲: %.2f MiB   滴答调试: %s",
            modeTag, mUsed, mFree, bMib, showPerf ? "开" : "关");
        font12_draw_text(GFX_BOTTOM, 18, 22, 284, RGB8(215, 226, 240), binfo);
        font12_draw_text(GFX_BOTTOM, 14, 112, 292, RGB8(148, 163, 184),
            "安装期间已禁止系统休眠\n按 [B] 可随时取消安装\n结束后自动返回列表并写入日志");
    }
    gfxFlushBuffers();
    gfxSwapBuffers();
}

static bool cb_alloc_buffers(u8* bufs[3], u32 blkSz, int count) {
    for(int i = 0; i < 3; i++) bufs[i] = NULL;
    for(int i = 0; i < count; i++) {
        bufs[i] = (u8*)memalign(0x1000, blkSz);
        if(!bufs[i]) {
            for(int j = 0; j < i; j++) { free(bufs[j]); bufs[j] = NULL; }
            return false;
        }
    }
    return true;
}

static bool cb_install_one(cb_ctx_t* c, const char* fullPath, const char* name, bool delAfter, char* err, size_t errSz) {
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
    int reqBufCnt = reqDbl ? (1 + reqPfSlots) : 1;
    bool reqPrefetch = (g_settings.localPrefetch == CFG_PF_CORE2);
    int fsPrioIdx = (g_settings.localFsPrioIdx < CFG_FS_PRIO_COUNT) ? g_settings.localFsPrioIdx : 0;
    int thPrioIdx = (g_settings.localThPrioIdx < CFG_TH_PRIO_COUNT) ? g_settings.localThPrioIdx : 0;
    int refIdx = (g_settings.localRefreshIdx < CFG_REF_COUNT) ? g_settings.localRefreshIdx : CFG_REF_1S;
    u32 refMs = g_cfgRefreshMs[refIdx];
    bool perfDebug = (g_settings.localPerfDebug != 0);

    /* 无阻塞逐级回落分配：先降预读槽位 -> 退单缓冲 -> 按 2M->1M->512K->256K->128K 降块 */
    u8* bufs[3] = { NULL, NULL, NULL };
    int actualBlkIdx = reqBlkIdx;
    int actualBufCnt = reqBufCnt;
    bool allocated = false;

    if(cb_alloc_buffers(bufs, g_cfgLocalBlkBytes[reqBlkIdx], reqBufCnt)) {
        allocated = true;
    } else {
        if(reqBufCnt == 3 && cb_alloc_buffers(bufs, g_cfgLocalBlkBytes[reqBlkIdx], 2)) {
            actualBufCnt = 2;
            allocated = true;
            fb_report_add(&rep, "预读槽:2->1(内存不足)");
        } else if(reqBufCnt >= 2 && cb_alloc_buffers(bufs, g_cfgLocalBlkBytes[reqBlkIdx], 1)) {
            actualBufCnt = 1;
            allocated = true;
            fb_report_add(&rep, "双缓冲->单缓冲(内存不足)");
        } else {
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
                    fb_report_add(&rep, "缓冲:%s×%d->%s单缓冲(内存不足)",
                        s_cbBlkNames[reqBlkIdx], reqBufCnt, s_cbBlkNames[actualBlkIdx]);
                } else {
                    fb_report_add(&rep, "缓冲:%s->%s(内存不足)",
                        s_cbBlkNames[reqBlkIdx], s_cbBlkNames[actualBlkIdx]);
                }
            }
        }
    }

    if(!allocated) {
        snprintf(err, errSz, "内存不足(128K分配失败)");
        cb_log(c, "[失败] 内存不足: 128K仍无法分配");
        sound_play_err();
        return false;
    }

    u32 blkSz = g_cfgLocalBlkBytes[actualBlkIdx];
    u32 allocBytes = blkSz * (u32)actualBufCnt;

    /* 预读线程判定：Old 3DS 无核 2 强制退回同步 */
    bool usePfThread = false;
    if(reqPrefetch && actualBufCnt >= 2) {
        if(isN3ds) usePfThread = true;
        else fb_report_add(&rep, "预读:Old3DS无核2->同步");
    }

    /* 安装期间禁止休眠 + 应用共享 FS 优先级与线程优先级 */
    aptSetSleepAllowed(false);
    cb_apply_arch_prio(c->arch);
    if(fsPrioIdx != CFG_FS_PRIO_DEFAULT) {
        s32 pval = g_cfgFsPrioVals[fsPrioIdx];
        if(R_SUCCEEDED(FSUSER_GetPriority(&prevFsPrio)) && R_SUCCEEDED(FSUSER_SetPriority((u32)pval))) {
            restFsPrio = true;
        }
    }
    s32 targetThPrio = g_cfgThPrioVals[thPrioIdx];
    if(thPrioIdx != CFG_TH_PRIO_DEFAULT && R_SUCCEEDED(svcGetThreadPriority(&origThPrio, CUR_THREAD_HANDLE))) {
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
           R_SUCCEEDED(cia_prepare_and_start(bufs[0], curGot, &tid, &amh, err, errSz))) {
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

                s32 spawnPrio = targetThPrio;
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
                }
                if(pfTh) {
                    pfActive = true;
                } else {
                    fb_report_add(&rep, "预读线程失败->同步");
                }
            }

            snprintf(modeTag, sizeof(modeTag), "%s%s%s%s",
                s_cbBlkNames[actualBlkIdx],
                pfActive ? (actualBufCnt == 3 ? " 核2×2槽" : " 核2×1槽") : (actualBufCnt >= 2 ? " 双缓同步" : " 单缓同步"),
                refMs == 0 ? " 不刷新" : "",
                perfDebug ? " DBG" : "");

            /* 进入搬运循环前先画 1 帧，确保不刷新模式下也有清晰起始提示 */
            int instBotSync = 2;
            {
                u64 dk0 = svcGetSystemTick();
                cb_draw_install_ui("正在安装", name, delAfter, modeTag, 0, fsz, t0, t0,
                    allocBytes, &rep, perfDebug, syncReadTicks, amWriteTicks, waitPfTicks, drawTicks, blkCnt, &instBotSync);
                drawTicks += (svcGetSystemTick() - dk0);
                lastDraw = t0;
            }

            int curSlot = 0;
            while(ok && off < fsz && aptMainLoop()) {
                hidScanInput();
                if(hidKeysDown() & KEY_B) {
                    ok = false; canceled = true; snprintf(err, errSz, "已取消安装"); break;
                }

                u64 wk0 = svcGetSystemTick();
                u32 wr = 0;
                Result wRes = FSFILE_Write(amh, &wr, off, bufs[curSlot], curGot, 0);
                amWriteTicks += (svcGetSystemTick() - wk0);
                if(R_FAILED(wRes) || wr != curGot) {
                    ok = false; snprintf(err, errSz, "写入失败 0x%08lX", (unsigned long)wRes); break;
                }
                off += wr;
                blkCnt++;

                u64 now = osGetTime();
                if(refMs > 0 && (now - lastDraw >= refMs)) {
                    lastDraw = now;
                    u64 totalSdTicks = syncReadTicks;
                    if(pfActive) {
                        LightLock_Lock(&pf.lock);
                        totalSdTicks += pf.sdReadTicks;
                        LightLock_Unlock(&pf.lock);
                    }
                    u64 dk0 = svcGetSystemTick();
                    cb_draw_install_ui("正在安装", name, delAfter, modeTag, off, fsz, t0, now,
                        allocBytes, &rep, perfDebug, totalSdTicks, amWriteTicks, waitPfTicks, drawTicks, blkCnt, &instBotSync);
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
                        snprintf(err, errSz, "预读失败 0x%08lX", (unsigned long)pf.readRes);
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
                        ok = false; snprintf(err, errSz, "读取失败 0x%08lX", (unsigned long)rr); break;
                    }
                }
            }

            cb_stop_pf_ring(&pfTh, &pf, &pfActive);

            /* 结束 / 取消 / 报错时强制恢复刷新结果（尤其是“不刷新”档位） */
            {
                u64 now = osGetTime();
                u64 totalSdTicks = syncReadTicks + pf.sdReadTicks;
                const char* endStage = ok ? "收尾/Seed..." : (canceled ? "已取消" : "安装失败");
                u64 dk0 = svcGetSystemTick();
                cb_draw_install_ui(endStage, name, delAfter, modeTag, off, fsz, t0, now,
                    allocBytes, &rep, perfDebug, totalSdTicks, amWriteTicks, waitPfTicks, drawTicks, blkCnt, &instBotSync);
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
                snprintf(rmsg, sizeof(rmsg), "[降级] %.108s", fb_report_text(&rep));
                cb_log(c, rmsg);
            }
            if(perfDebug) {
                u64 totalMs = osGetTime() - t0;
                double sdS   = (double)(syncReadTicks + pf.sdReadTicks) / (double)SYSCLOCK_ARM11;
                double amS   = (double)amWriteTicks / (double)SYSCLOCK_ARM11;
                double waitS = (double)waitPfTicks  / (double)SYSCLOCK_ARM11;
                double drawS = (double)drawTicks    / (double)SYSCLOCK_ARM11;
                char pmsg[120];
                snprintf(pmsg, sizeof(pmsg), "[打点] %.1fs SD:%.2f AM:%.2f 等:%.2f 刷:%.2f",
                    totalMs / 1000.0, sdS, amS, waitS, drawS);
                cb_log(c, pmsg);
            }
        }
    } else {
        snprintf(err, errSz, "打开文件失败");
    }

    if(fh) FSFILE_Close(fh);
    if(restFsPrio) FSUSER_SetPriority(prevFsPrio);
    if(restThPrio) svcSetThreadPriority(CUR_THREAD_HANDLE, origThPrio);
    aptSetSleepAllowed(true);
    for(int i = 0; i < 3; i++) { if(bufs[i]) free(bufs[i]); }
    if(ok && delAfter) cb_del_file(c->arch, fullPath);
    if(ok) sound_play_ok(); else if(!canceled) sound_play_err();
    return ok;
}
static void cb_draw_top_list(cb_ctx_t* c) {
    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
    fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(124, 58, 237));
    font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), "本地 CIA 安装器");
    fb_draw_topbar_status();
    if(c->count == 0) font12_draw_text(GFX_TOP, 14, 48, 372, RGB8(148, 163, 184), "当前目录没有子文件夹或文件\n按 [B] 返回上一级");
    int top = c->cur >= 10 ? c->cur - 9 : 0;
    for(int i = top; i < c->count && i < top + 10; i++) {
        int y = 30 + (i - top) * 20;
        if(i == c->cur) fb_fill_rect(GFX_TOP, 6, y - 2, 388, 18, RGB8(59, 130, 246));
        char line[128];
        if(c->items[i].isDir) snprintf(line, sizeof(line), "/%.42s", c->items[i].name);
        else snprintf(line, sizeof(line), "%.34s (%.1fM)", c->items[i].name, c->items[i].size / 1048576.0);
        font12_draw_text(GFX_TOP, 10, y, 380, i == c->cur ? RGB8(255,255,255) : (c->items[i].isDir ? RGB8(147,197,253) : RGB8(225,232,242)), line);
    }
}

static void cb_draw_bot_panel(cb_ctx_t* c) {
    fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
    char pathHdr[128];
    snprintf(pathHdr, sizeof(pathHdr), "路径: %.36s (%d项)", c->cwd, c->count);
    font12_draw_text(GFX_BOTTOM, 10, 6, 300, RGB8(147, 197, 253), pathHdr);

    u32 _mUsedB = 0, _mFreeB = 0; settings_get_heap_mem(&_mUsedB, &_mFreeB, NULL);
    double mUsed = (double)_mUsedB / 1048576.0;
    double mFree = (double)_mFreeB / 1048576.0;
    double cfgBuf = (double)cb_calc_cfg_buf_bytes() / 1048576.0;
    char memLine[128];
    snprintf(memLine, sizeof(memLine), "内存:用%.1f/剩%.1fM  配置缓冲:%.2fM", mUsed, mFree, cfgBuf);
    font12_draw_text(GFX_BOTTOM, 10, 22, 300, RGB8(134, 239, 172), memLine);

    font12_draw_text(GFX_BOTTOM, 10, 38, 300, RGB8(196, 181, 253), "操作日志:");
    int ly = 54;
    int startLog = (c->logCnt > 7) ? (c->logCnt - 7) : 0;
    for(int i = startLog; i < c->logCnt && ly < 182; i++) {
        ly = font12_draw_text(GFX_BOTTOM, 10, ly, 300, RGB8(215, 226, 240), c->logs[i]);
    }
    font12_draw_text(GFX_BOTTOM, 10, 192, 300, RGB8(148, 163, 184),
        "[A]安装/进入 [X]装并删 [Y]删 [SEL]设置\n[L/R]翻页  [B]上级/返回  [START]退出");
}

static bool cb_confirm(cb_ctx_t* c, const char* title, const char* name, u32 col) {
    cb_draw_top_list(c);
    cb_draw_bot_panel(c);
    fb_fill_rect(GFX_BOTTOM, 16, 70, 288, 96, RGB8(30, 36, 50));
    fb_draw_rect_outline(GFX_BOTTOM, 16, 70, 288, 96, col);
    char msg[320]; snprintf(msg, sizeof(msg), "%s\n%.36s\n\n[A] 确认    [B] 取消", title, name);
    font12_draw_text(GFX_BOTTOM, 26, 82, 268, RGB8(255, 220, 220), msg);
    gfxFlushBuffers();
    gfxSwapBuffers();
    while(aptMainLoop()) {
        hidScanInput(); u32 d = hidKeysDown();
        if(d & KEY_A) return true;
        if(d & (KEY_B | KEY_START)) return false;
        gspWaitForVBlank();
    }
    return false;
}

void cia_browser_run(void) {
    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);
    cb_ctx_t* c = (cb_ctx_t*)calloc(1, sizeof(cb_ctx_t));
    if(!c) return;
    if(R_FAILED(FSUSER_OpenArchive(&c->arch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) { free(c); return; }
    cb_apply_arch_prio(c->arch);

    snprintf(c->cwd, sizeof(c->cwd), "/");
    FILE* fp = fopen("sdmc:/3ds/localsend3ds_dir.txt", "r");
    if(fp) {
        char buf[256] = {0};
        if(fgets(buf, sizeof(buf), fp)) {
            char* nl = strpbrk(buf, "\r\n"); if(nl) *nl = '\0';
            const char* p = (strncmp(buf, "sdmc:", 5) == 0) ? buf + 5 : buf;
            if(p[0] == '/') snprintf(c->cwd, sizeof(c->cwd), "%s", p);
        }
        fclose(fp);
    }
    cb_norm_cwd(c->cwd);
    cb_scan(c, 0);
    if(c->count == 0 && strcmp(c->cwd, "/") != 0) { strcpy(c->cwd, "/"); cb_scan(c, 0); }
    { char initMsg[120]; snprintf(initMsg, sizeof(initMsg), "[启动目录 %d项] %s", c->count, c->cwd); cb_log(c, initMsg); }

    hidScanInput(); hidKeysDown();
    int topSync = 2, botSync = 2;
    u64 repTime = 0; u32 repKey = 0;
    while(aptMainLoop()) {
        hidScanInput(); u32 d = hidKeysDown(), held = hidKeysHeld();
        u64 now = osGetTime();
        if(d & (KEY_UP | KEY_DOWN)) { repKey = d & (KEY_UP | KEY_DOWN); repTime = now + 260; }
        else if((held & repKey) && repKey && now >= repTime) { d |= repKey; repTime = now + 55; }
        else if(!(held & (KEY_UP | KEY_DOWN))) repKey = 0;

        if(d & KEY_START) break;
        if(d & KEY_SELECT) { settings_menu_run(); cb_apply_arch_prio(c->arch); topSync = 2; botSync = 2; continue; }
        if(d & KEY_B) {
            cb_norm_cwd(c->cwd);
            if(strcmp(c->cwd, "/") == 0) break;
            char* sl = strrchr(c->cwd, '/');
            if(sl && sl != c->cwd) *sl = '\0'; else strcpy(c->cwd, "/");
            cb_scan(c, 0); topSync = 2; botSync = 2;
        }
        if(c->count > 0) {
            if(c->cur >= c->count) c->cur = c->count - 1;
            if(d & KEY_UP) { c->cur = (c->cur - 1 + c->count) % c->count; topSync = 2; }
            if(d & KEY_DOWN) { c->cur = (c->cur + 1) % c->count; topSync = 2; }
            if(d & KEY_L) { c->cur = (c->cur > 10) ? c->cur - 10 : 0; topSync = 2; }
            if(d & KEY_R) { c->cur = (c->cur + 10 < c->count) ? c->cur + 10 : c->count - 1; topSync = 2; }
            cb_entry_t* it = &c->items[c->cur];
            char full[600];
            cb_join_path(full, sizeof(full), c->cwd, it->name);
            bool isCia = !it->isDir && cia_ends_with_ext(it->name);
            if(d & KEY_A) {
                if(it->isDir) {
                    char prevCwd[512];
                    int prevCur = c->cur;
                    snprintf(prevCwd, sizeof(prevCwd), "%s", c->cwd);
                    snprintf(c->cwd, sizeof(c->cwd), "%.*s", (int)(sizeof(c->cwd) - 1), full);
                    Result sr = cb_scan_ex(c, 0);
                    char lm[120];
                    if(R_FAILED(sr)) {
                        snprintf(c->cwd, sizeof(c->cwd), "%s", prevCwd);
                        cb_scan_ex(c, prevCur);
                        snprintf(lm, sizeof(lm), "[进目录失败 %08lX] %s", (unsigned long)sr, full);
                    } else {
                        snprintf(lm, sizeof(lm), "[目录 %d项] %s", c->count, c->cwd);
                    }
                    cb_log(c, lm);
                    topSync = 2; botSync = 2;
                } else if(isCia) {
                    botSync = 2;
                    if(cb_confirm(c, "确认安装以下 CIA?", it->name, RGB8(59, 130, 246))) {
                        char err[128] = {0}, lm[88];
                        bool ok = cb_install_one(c, full, it->name, false, err, sizeof(err));
                        snprintf(lm, sizeof(lm), ok ? "[已安装] %.60s" : "[失败] %s", ok ? it->name : err);
                        cb_log(c, lm);
                    }
                    topSync = 2; botSync = 2;
                }
            } else if((d & KEY_X) && isCia) {
                botSync = 2;
                if(cb_confirm(c, "确认安装并删除以下 CIA?", it->name, RGB8(245, 158, 11))) {
                    char err[128] = {0}, lm[88];
                    bool ok = cb_install_one(c, full, it->name, true, err, sizeof(err));
                    snprintf(lm, sizeof(lm), ok ? "[装并删] %.60s" : "[失败] %s", ok ? it->name : err);
                    cb_log(c, lm);
                    if(ok) cb_scan(c, c->cur);
                }
                topSync = 2; botSync = 2;
            } else if(d & KEY_Y) {
                botSync = 2;
                int delIdx = c->cur;
                if(cb_confirm(c, it->isDir ? "确认删除文件夹(含内部文件)?" : "确认删除以下文件?", it->name, RGB8(239, 68, 68))) {
                    Result dr = it->isDir ? cb_del_dir_rec(c->arch, full) : cb_del_file(c->arch, full);
                    char lm[88];
                    if(R_SUCCEEDED(dr)) {
                        snprintf(lm, sizeof(lm), "[已删除] %s", full);
                        cb_log(c, lm);
                        cb_scan_ex(c, delIdx);
                    } else {
                        snprintf(lm, sizeof(lm), "[删失败 %08lX] %s", (unsigned long)dr, full);
                        cb_log(c, lm);
                    }
                }
                topSync = 2; botSync = 2;
            }
        }
        if(topSync > 0 || botSync > 0) {
            if(topSync > 0) { topSync--; cb_draw_top_list(c); }
            if(botSync > 0) { botSync--; cb_draw_bot_panel(c); }
            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();
    }
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    FSUSER_CloseArchive(c->arch);
    free(c);
}
