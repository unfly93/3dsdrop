#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
LocalSend 3DS Lite - 阶段三：网络块全量接入 + 真实堆内存显示修复
前置条件: 已运行 apply_decouple_block.py 与 apply_local_block.py
用法:
    cd /home/repos/localsend3ds-lite
    python3 apply_net_block.py
    make
"""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent
SRC = ROOT / "source"

TRANSFER_ENGINE_H = r'''#ifndef TRANSFER_ENGINE_H
#define TRANSFER_ENGINE_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

#define TE_BLOCK_SIZE    (256 * 1024)
#define TE_SOCK_BUF_SIZE (32 * 1024)
#define TE_MAX_SLOTS     16
#define TE_MIN_SLOTS     2

typedef struct {
    volatile bool active;
    char currentFile[256];
    char statusText[160];
    char degradeReport[128];
    u64 processed;
    u64 total;
    u32 bytesPerSec;
    u32 queueUsed;
    u32 queueSlots;
    u32 waitFullCount;
    u32 installedCount;
    u32 savedCount;
} te_telemetry_t;

typedef struct {
    te_telemetry_t* tele;
    bool isCia;
    u32 prevFsPrio;
    bool restoreFsPrio;
    u64 ciaTitleId;
    Handle dstHandle;
    FS_Archive sdmcArchive;
    u64 writeOffset;
    char errDetail[160];

    u32 blockSize;
    u32 batchLimit;

    LightLock lock;
    CondVar notEmpty;
    CondVar notFull;
    u8* storage;
    u32 slotCount;
    u32 slotSizes[TE_MAX_SLOTS];
    u32 readIdx;
    u32 writeIdx;
    u32 queued;
    u32 inUse;
    Thread writerThread;
    bool asyncEnabled;
    bool producerDone;
    bool abort;
    bool failed;
} te_session_t;

u32  te_get_sock_buf_size(void);
u32  te_get_block_size(void);
u32  te_get_batch_limit(void);

void te_configure_listen_socket(int sock);
void te_configure_client_socket(int sock);
int  te_recv_chunk(int sock, u8* buf, int len, volatile bool* running, u64 timeoutMs);
void te_send_all(int sock, const void* data, size_t len);

bool te_session_begin(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, char* errOut, size_t errSize);
bool te_session_begin_ex(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, bool asCia, char* errOut, size_t errSize);
bool te_session_acquire_slot(te_session_t* s, u8** outBuf, u32* outSlot, volatile bool* running, char* errOut, size_t errSize);
bool te_session_commit_slot(te_session_t* s, u32 slot, u32 len, char* errOut, size_t errSize);
bool te_session_end(te_session_t* s, bool ok, u64 expectedTotal, char* errOut, size_t errSize);

#endif
'''

TRANSFER_ENGINE_C = r'''#include "transfer_engine.h"
#include "cia_install.h"
#include "settings.h"
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

u32 te_get_sock_buf_size(void) {
    u8 idx = (g_settings.netSockBufIdx < CFG_SOCK_COUNT) ? g_settings.netSockBufIdx : CFG_SOCK_32K;
    return g_cfgSockBufBytes[idx];
}

u32 te_get_block_size(void) {
    u8 idx = (g_settings.netBlkIdx < CFG_NBLK_COUNT) ? g_settings.netBlkIdx : CFG_NBLK_256K;
    return g_cfgNetBlkBytes[idx];
}

u32 te_get_batch_limit(void) {
    u8 idx = (g_settings.netBatchIdx < CFG_NBATCH_COUNT) ? g_settings.netBatchIdx : CFG_NBATCH_1M;
    return g_cfgNetBatchBytes[idx];
}

static Result make_utf16_path(FS_Path* outPath, u16* buf, size_t cap, const char* utf8) {
    size_t len = strlen(utf8);
    if(len + 1 > cap) return -1;
    ssize_t u16len = utf8_to_utf16(buf, (const uint8_t*)utf8, len);
    if(u16len < 0 || (size_t)u16len + 1 > cap) return -2;
    buf[u16len] = 0;
    outPath->type = PATH_UTF16;
    outPath->size = ((u32)u16len + 1) * sizeof(u16);
    outPath->data = buf;
    return 0;
}

static Result ensure_dir_one(FS_Archive arch, const char* path) {
    u16 u16buf[512]; FS_Path fsp;
    Result res = make_utf16_path(&fsp, u16buf, 512, path);
    if(R_FAILED(res)) return res;
    Handle dir = 0;
    if(R_SUCCEEDED(FSUSER_OpenDirectory(&dir, arch, fsp))) { FSDIR_Close(dir); return 0; }
    return FSUSER_CreateDirectory(arch, fsp, 0);
}

static Result ensure_parent_dirs(FS_Archive arch, const char* fullPath) {
    char tmp[512]; snprintf(tmp, sizeof(tmp), "%s", fullPath);
    for(char* p = tmp + 1; *p; p++) {
        if(*p == '/') { *p = '\0'; Result r = ensure_dir_one(arch, tmp); *p = '/'; if(R_FAILED(r)) return r; }
    }
    return 0;
}

void te_configure_listen_socket(int sock) {
    int yes = 1, bufSz = (int)te_get_sock_buf_size();
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufSz, sizeof(bufSz));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufSz, sizeof(bufSz));
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
}

void te_configure_client_socket(int sock) {
    int bufSz = (int)te_get_sock_buf_size();
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufSz, sizeof(bufSz));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufSz, sizeof(bufSz));
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
}

int te_recv_chunk(int sock, u8* buf, int len, volatile bool* running, u64 timeoutMs) {
    int maxChunk = (int)te_get_sock_buf_size();
    if(maxChunk < 16 * 1024) maxChunk = 16 * 1024;
    if(len > maxChunk) len = maxChunk;
    u64 start = osGetTime();
    while(*running) {
        int r = recv(sock, buf, len, 0);
        if(r > 0) return r;
        if(r == 0) return 0;
        if(errno == EINTR) continue;
        if(errno == EAGAIN || errno == EWOULDBLOCK) {
            u64 el = osGetTime() - start;
            if(el >= timeoutMs) { errno = ETIMEDOUT; return -1; }
            int w = (int)(timeoutMs - el); if(w > 50) w = 50;
            struct pollfd pfd = { .fd = sock, .events = POLLIN };
            if(poll(&pfd, 1, w) < 0 && errno != EINTR) return -1;
        } else return -1;
    }
    errno = ECANCELED; return -1;
}

void te_send_all(int sock, const void* data, size_t len) {
    const u8* ptr = (const u8*)data;
    size_t sent = 0;
    u64 start = osGetTime();
    while(sent < len && osGetTime() - start < 10000) {
        int r = send(sock, ptr + sent, (int)(len - sent), 0);
        if(r > 0) {
            sent += (size_t)r;
            start = osGetTime();
        } else if(r == 0) {
            struct pollfd pfd = { .fd = sock, .events = POLLOUT };
            poll(&pfd, 1, 20);
        } else {
            if(errno == EINTR) continue;
            if(errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = { .fd = sock, .events = POLLOUT };
                poll(&pfd, 1, 50);
            } else {
                break;
            }
        }
    }
}

static bool write_block_sync(te_session_t* s, const u8* data, u32 len) {
    u32 done = 0;
    while(done < len) {
        u32 w = 0;
        Result res = FSFILE_Write(s->dstHandle, &w, s->writeOffset + done, data + done, len - done, 0);
        if(R_FAILED(res) || w == 0) {
            snprintf(s->errDetail, sizeof(s->errDetail), "FSFILE_Write: 0x%08lX", (unsigned long)res);
            return false;
        }
        done += w;
    }
    s->writeOffset += len;
    return true;
}

static void writer_thread_fn(void* arg) {
    te_session_t* s = (te_session_t*)arg;
    u32 blkSz = s->blockSize;
    u32 batchLimit = s->batchLimit;
    u8* mergeBuf = (batchLimit > blkSz) ? (u8*)memalign(0x1000, batchLimit) : NULL;

    while(true) {
        LightLock_Lock(&s->lock);
        while(s->queued == 0 && !s->producerDone && !s->abort) CondVar_Wait(&s->notEmpty, &s->lock);
        if(s->abort || (s->producerDone && s->queued == 0)) { LightLock_Unlock(&s->lock); break; }

        u32 slot = s->readIdx, len = s->slotSizes[slot], batch = 1, totalLen = len;
        bool wraps = false;
        if(batchLimit > 0) {
            while(batch < s->queued && totalLen + s->slotSizes[(slot + batch) % s->slotCount] <= batchLimit) {
                u32 prevIdx = (slot + batch - 1) % s->slotCount;
                u32 nextIdx = (slot + batch) % s->slotCount;
                if(s->slotSizes[prevIdx] != blkSz) break;
                if(nextIdx < prevIdx) wraps = true;
                totalLen += s->slotSizes[nextIdx];
                batch++;
            }
        }

        const u8* writePtr = s->storage + (size_t)slot * blkSz;
        if(batch > 1) {
            if(!wraps) {
                /* 连续且无回绕时可直接从环形池写出 */
            } else if(mergeBuf != NULL) {
                size_t pos = 0;
                for(u32 k = 0; k < batch; k++) {
                    u32 idx = (slot + k) % s->slotCount;
                    u32 sz = s->slotSizes[idx];
                    memcpy(mergeBuf + pos, s->storage + (size_t)idx * blkSz, sz);
                    pos += sz;
                }
                writePtr = mergeBuf;
            } else {
                batch = 1;
                totalLen = len;
            }
        }

        s->readIdx = (s->readIdx + batch) % s->slotCount;
        s->queued -= batch;
        LightLock_Unlock(&s->lock);

        bool ok = write_block_sync(s, writePtr, totalLen);

        LightLock_Lock(&s->lock);
        s->inUse -= batch;
        if(s->tele) s->tele->queueUsed = s->inUse;
        if(!ok) { s->failed = true; s->abort = true; }
        CondVar_Broadcast(&s->notFull);
        CondVar_Broadcast(&s->notEmpty);
        bool done = s->abort || (s->producerDone && s->queued == 0 && s->inUse == 0);
        LightLock_Unlock(&s->lock);
        if(done) break;
    }
    if(mergeBuf) free(mergeBuf);
}

static bool alloc_direct_block(te_session_t* s, fb_report_t* rep) {
    u32 want = s->blockSize;
    u32 cur = want;
    while(cur >= 128 * 1024) {
        s->storage = (u8*)memalign(0x1000, cur);
        if(s->storage) {
            if(cur < want) {
                fb_report_add(rep, "单块:%luK->%luK(内存不足)",
                    (unsigned long)(want / 1024), (unsigned long)(cur / 1024));
            }
            s->blockSize = cur;
            return true;
        }
        cur /= 2;
    }
    return false;
}

bool te_session_begin(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, char* errOut, size_t errSize) {
    return te_session_begin_ex(s, tele, relName, saveDir, totalSize, initBlock, initLen, cia_ends_with_ext(relName), errOut, errSize);
}

bool te_session_begin_ex(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, bool asCia, char* errOut, size_t errSize) {
    memset(s, 0, sizeof(*s));
    s->tele = tele;
    s->isCia = asCia;
    s->blockSize = te_get_block_size();
    s->batchLimit = te_get_batch_limit();

    aptSetSleepAllowed(false);
    if(R_SUCCEEDED(FSUSER_GetPriority(&s->prevFsPrio)) && R_SUCCEEDED(FSUSER_SetPriority((u32)-16))) s->restoreFsPrio = true;

    if(tele) {
        snprintf(tele->currentFile, sizeof(tele->currentFile), "%s", relName);
        snprintf(tele->statusText, sizeof(tele->statusText), s->isCia ? "安装 CIA 中..." : "保存文件中...");
        tele->degradeReport[0] = '\0';
        tele->processed = 0; tele->total = totalSize; tele->bytesPerSec = 0;
        tele->queueUsed = 0; tele->queueSlots = 0; tele->waitFullCount = 0; tele->active = true;
    }

    if(s->isCia) {
        if(R_FAILED(cia_prepare_and_start(initBlock, initLen, &s->ciaTitleId, &s->dstHandle, errOut, errSize))) {
            te_session_end(s, false, totalSize, errOut, errSize); return false;
        }
    } else {
        Result res = FSUSER_OpenArchive(&s->sdmcArchive, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""));
        if(R_FAILED(res)) { snprintf(errOut, errSize, "OpenArch: 0x%08lX", (unsigned long)res); te_session_end(s, false, totalSize, errOut, errSize); return false; }
        FSUSER_SetArchivePriority(s->sdmcArchive, (u32)-16);
        const char* base = (strncmp(saveDir, "sdmc:", 5) == 0) ? saveDir + 5 : saveDir;
        char sdPath[512];
        snprintf(sdPath, sizeof(sdPath), (base[0]=='\0' || strcmp(base,"/")==0) ? "/%s" : "%s/%s", (base[0]=='\0' || strcmp(base,"/")==0) ? relName : base, relName);
        u16 u16buf[512]; FS_Path fsp;
        if(R_FAILED(res = ensure_parent_dirs(s->sdmcArchive, sdPath)) ||
           R_FAILED(res = make_utf16_path(&fsp, u16buf, 512, sdPath)) ||
           R_FAILED(res = FSUSER_OpenFile(&s->dstHandle, s->sdmcArchive, fsp, FS_OPEN_WRITE | FS_OPEN_CREATE, 0))) {
            snprintf(errOut, errSize, "OpenFile: 0x%08lX", (unsigned long)res); te_session_end(s, false, totalSize, errOut, errSize); return false;
        }
        FSFILE_SetSize(s->dstHandle, 0);
        FSFILE_SetPriority(s->dstHandle, (u32)-16);
    }

    if(initLen > 0) {
        if(!write_block_sync(s, initBlock, initLen)) {
            snprintf(errOut, errSize, "%s", s->errDetail);
            te_session_end(s, false, totalSize, errOut, errSize);
            return false;
        }
        if(tele) { tele->processed = s->writeOffset; if(tele->total < tele->processed) tele->total = tele->processed; }
    }

    LightLock_Init(&s->lock);
    CondVar_Init(&s->notEmpty);
    CondVar_Init(&s->notFull);

    fb_report_t rep;
    fb_report_reset(&rep);

    u8 slotIdx = (g_settings.netSlotsIdx < CFG_NSLOT_COUNT) ? g_settings.netSlotsIdx : CFG_NSLOT_4;
    u32 reqSlots = g_cfgNetSlotCounts[slotIdx];
    if(reqSlots > TE_MAX_SLOTS) reqSlots = TE_MAX_SLOTS;

    if(reqSlots == 0) {
        /* 0槽: 明确走单次/直通流转路径，不分配环形队列与后台写线程 */
        if(!alloc_direct_block(s, &rep)) {
            snprintf(errOut, errSize, "Slot OOM (直通缓冲分配失败)");
            te_session_end(s, false, totalSize, errOut, errSize);
            return false;
        }
    } else {
        bool sawMemFail = false, sawThFail = false;
        for(u32 slots = reqSlots; slots >= TE_MIN_SLOTS; slots /= 2) {
            s->storage = (u8*)memalign(0x1000, (size_t)slots * s->blockSize);
            if(!s->storage) { sawMemFail = true; continue; }
            s->slotCount = slots;
            s->writerThread = threadCreate(writer_thread_fn, s, 0x10000, 0x20, 0, false);
            if(s->writerThread) {
                s->asyncEnabled = true;
                if(tele) tele->queueSlots = slots;
                break;
            }
            sawThFail = true;
            free(s->storage); s->storage = NULL; s->slotCount = 0;
        }

        if(s->asyncEnabled) {
            if(s->slotCount < reqSlots) {
                fb_report_add(&rep, "槽位:%lu->%lu(%s)",
                    (unsigned long)reqSlots, (unsigned long)s->slotCount,
                    (sawThFail && !sawMemFail) ? "线程不足" : "内存不足");
            }
        } else {
            /* 16/8/4/2 全失败 -> 逐级回落到 0槽(直通) */
            if(!alloc_direct_block(s, &rep)) {
                snprintf(errOut, errSize, "Slot OOM (0槽128K失败)");
                te_session_end(s, false, totalSize, errOut, errSize);
                return false;
            }
            fb_report_add(&rep, "槽位:%lu->0直通(%s)",
                (unsigned long)reqSlots,
                (sawThFail && !sawMemFail) ? "线程不足" : "内存不足");
        }
    }

    if(tele && fb_report_has(&rep)) {
        snprintf(tele->degradeReport, sizeof(tele->degradeReport), "%s", fb_report_text(&rep));
    }
    return true;
}

bool te_session_acquire_slot(te_session_t* s, u8** outBuf, u32* outSlot, volatile bool* running, char* errOut, size_t errSize) {
    if(!s->asyncEnabled) {
        if(!s->storage) s->storage = (u8*)memalign(0x1000, s->blockSize);
        if(!s->storage) { snprintf(errOut, errSize, "Slot OOM"); return false; }
        *outBuf = s->storage; *outSlot = 0; return true;
    }
    while(*running) {
        LightLock_Lock(&s->lock);
        if(s->failed) { snprintf(errOut, errSize, "%s", s->errDetail); LightLock_Unlock(&s->lock); return false; }
        if(s->inUse < s->slotCount) {
            *outSlot = s->writeIdx;
            *outBuf = s->storage + (size_t)s->writeIdx * s->blockSize;
            LightLock_Unlock(&s->lock);
            return true;
        }
        if(s->tele) s->tele->waitFullCount++;
        CondVar_WaitTimeout(&s->notFull, &s->lock, 25 * 1000 * 1000LL);
        LightLock_Unlock(&s->lock);
    }
    snprintf(errOut, errSize, "Cancelled"); return false;
}

bool te_session_commit_slot(te_session_t* s, u32 slot, u32 len, char* errOut, size_t errSize) {
    if(!s->asyncEnabled) {
        if(!write_block_sync(s, s->storage, len)) { snprintf(errOut, errSize, "%s", s->errDetail); return false; }
        return true;
    }
    LightLock_Lock(&s->lock);
    if(s->failed) { snprintf(errOut, errSize, "%s", s->errDetail); LightLock_Unlock(&s->lock); return false; }
    s->slotSizes[slot] = len;
    s->writeIdx = (s->writeIdx + 1) % s->slotCount;
    s->queued++;
    s->inUse++;
    if(s->tele) s->tele->queueUsed = s->inUse;
    CondVar_Signal(&s->notEmpty);
    LightLock_Unlock(&s->lock);
    return true;
}

bool te_session_end(te_session_t* s, bool ok, u64 expectedTotal, char* errOut, size_t errSize) {
    if(s->asyncEnabled && s->writerThread) {
        LightLock_Lock(&s->lock); s->producerDone = true; if(!ok) s->abort = true;
        CondVar_Broadcast(&s->notEmpty); CondVar_Broadcast(&s->notFull); LightLock_Unlock(&s->lock);
        threadJoin(s->writerThread, U64_MAX); threadFree(s->writerThread); s->writerThread = NULL;
        if(ok && s->failed) { ok = false; snprintf(errOut, errSize, "%s", s->errDetail); }
    }
    free(s->storage); s->storage = NULL; s->asyncEnabled = false;
    if(ok && expectedTotal > 0 && s->writeOffset != expectedTotal) {
        ok = false; snprintf(errOut, errSize, "Incomplete: %llu/%llu", (unsigned long long)s->writeOffset, (unsigned long long)expectedTotal);
    }
    if(s->isCia && s->dstHandle) {
        if(ok) { if(R_FAILED(cia_finish_and_seed(s->dstHandle, s->ciaTitleId, errOut, errSize))) ok = false; else if(s->tele) s->tele->installedCount++; }
        else AM_CancelCIAInstall(s->dstHandle);
        s->dstHandle = 0;
    } else {
        if(s->dstHandle) { Result cr = FSFILE_Close(s->dstHandle); s->dstHandle = 0; if(ok && R_FAILED(cr)) { ok = false; snprintf(errOut, errSize, "Close: 0x%08lX", (unsigned long)cr); } }
        if(s->sdmcArchive) { FSUSER_CloseArchive(s->sdmcArchive); s->sdmcArchive = 0; }
        if(ok && s->tele) s->tele->savedCount++;
    }
    if(s->restoreFsPrio) { FSUSER_SetPriority(s->prevFsPrio); s->restoreFsPrio = false; }
    if(s->tele) { s->tele->active = false; s->tele->queueUsed = 0; }
    aptSetSleepAllowed(true);
    return ok;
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


def fix_heap_mem_stats():
    print("== 1. 修复真实堆内存统计 (解决 64MB/剩余0MB) ==")
    patch_ops("settings.h", [
        (
            "声明 settings_get_heap_mem",
            "settings_get_heap_mem(",
            "bool settings_save(void);",
            "bool settings_save(void);\nvoid settings_get_heap_mem(u32* outUsed, u32* outFree, u32* outTotal);",
        ),
    ])

    heap_fn = r'''extern char* fake_heap_start;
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
'''
    patch_ops("settings.c", [
        (
            "引入 malloc.h / stdint.h",
            "#include <malloc.h>",
            "#include <stdarg.h>",
            "#include <malloc.h>\n#include <stdint.h>\n#include <stdarg.h>",
        ),
        (
            "实现 settings_get_heap_mem",
            "void settings_get_heap_mem(",
            "app_settings_t g_settings;",
            "app_settings_t g_settings;\n\n" + heap_fn,
        ),
        (
            "设置菜单下屏改用真实堆内存",
            "settings_get_heap_mem(&memUsed, &memFree, NULL);",
            "                u32 memUsed = osGetMemRegionUsed(MEMREGION_APPLICATION);\n                u32 memFree = osGetMemRegionFree(MEMREGION_APPLICATION);",
            "                u32 memUsed = 0, memFree = 0;\n                settings_get_heap_mem(&memUsed, &memFree, NULL);",
        ),
    ])

    # 同步修复 cia_browser.c 中所有 osGetMemRegionUsed/Free
    p = SRC / "cia_browser.c"
    t = p.read_text(encoding="utf-8")
    old_mem = (
        "    double mUsed = (double)osGetMemRegionUsed(MEMREGION_APPLICATION) / 1048576.0;\n"
        "    double mFree = (double)osGetMemRegionFree(MEMREGION_APPLICATION) / 1048576.0;"
    )
    new_mem = (
        "    u32 _mUsedB = 0, _mFreeB = 0; settings_get_heap_mem(&_mUsedB, &_mFreeB, NULL);\n"
        "    double mUsed = (double)_mUsedB / 1048576.0;\n"
        "    double mFree = (double)_mFreeB / 1048576.0;"
    )
    if old_mem in t:
        cnt = t.count(old_mem)
        t = t.replace(old_mem, new_mem)
        p.write_text(t, encoding="utf-8")
        print(f"  [更新] cia_browser.c: 替换 {cnt} 处堆内存统计")
    else:
        print("  [跳过] cia_browser.c: 堆内存统计已更新")


def patch_main_soc():
    print("== 2. main.c 接入 soc 缓冲池大小设置 ==")
    patch_ops("main.c", [
        (
            "init_services 读取 netSocBufIdx 并支持 2M->1M 回落",
            "g_cfgSocBufBytes[socIdx]",
            "    u32 socSz = s_isN3ds ? 0x200000 : 0x100000;\n    s_socBuf = memalign(0x1000, socSz);\n    if(!s_socBuf) return -1;",
            "    u8 socIdx = (g_settings.netSocBufIdx < CFG_SOC_COUNT) ? g_settings.netSocBufIdx : CFG_SOC_1M;\n"
            "    u32 socSz = g_cfgSocBufBytes[socIdx];\n"
            "    s_socBuf = memalign(0x1000, socSz);\n"
            "    if(!s_socBuf && socSz > 0x100000) { socSz = 0x100000; s_socBuf = memalign(0x1000, socSz); }\n"
            "    if(!s_socBuf) return -1;",
        ),
    ])


def write_transfer_engine():
    print("== 3. 更新 transfer_engine.h / transfer_engine.c ==")
    (SRC / "transfer_engine.h").write_text(TRANSFER_ENGINE_H.lstrip("\n"), encoding="utf-8")
    (SRC / "transfer_engine.c").write_text(TRANSFER_ENGINE_C.lstrip("\n"), encoding="utf-8")
    print("  [写入] source/transfer_engine.h")
    print("  [写入] source/transfer_engine.c")


def patch_localsend():
    print("== 4. 更新 localsend_srv.c (动态流转块 + 降级报告 + 顶屏堆内存) ==")
    patch_ops("localsend_srv.c", [
        (
            "CIA 头预读改用动态单块大小(带回落)",
            "u32 reqBlk = te_get_block_size();",
            '''        if(isCia) {
            initBuf = (u8*)memalign(0x1000, TE_BLOCK_SIZE);
            if(!initBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
            while(initLen < TE_BLOCK_SIZE && c->running) {
                int r = br_read(&br, initBuf + initLen, TE_BLOCK_SIZE - initLen);''',
            '''        u32 reqBlk = te_get_block_size();
        if(isCia) {
            while(reqBlk >= 128 * 1024 && !initBuf) {
                initBuf = (u8*)memalign(0x1000, reqBlk);
                if(!initBuf) reqBlk /= 2;
            }
            if(!initBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
            while(initLen < reqBlk && c->running) {
                int r = br_read(&br, initBuf + initLen, reqBlk - initLen);''',
        ),
        (
            "接收循环改用 sess.blockSize",
            "u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;",
            '''        c->peakBps = 0; c->avgBps = 0; c->elapsedMs = 0; c->startMs = osGetTime();
        u64 writtenTotal = initLen, lastTime = c->startMs; u32 bytesSince = initLen;
        while(ok && c->running && !c->cancelTransfer) {
            u8* slotBuf = NULL; u32 slotIdx = 0;
            if(c->cancelTransfer) { ok = false; snprintf(errDetail, sizeof(errDetail), "已取消"); break; }
            if(!te_session_acquire_slot(&sess, &slotBuf, &slotIdx, &c->running, errDetail, sizeof(errDetail))) { ok = false; snprintf(errDetail, sizeof(errDetail), c->cancelTransfer ? "已取消" : "队列错误"); break; }
            u32 chunkLen = 0; bool hitEof = false;
            while(chunkLen < TE_BLOCK_SIZE && c->running && !c->cancelTransfer) {
                int r = br_read(&br, slotBuf + chunkLen, TE_BLOCK_SIZE - chunkLen);''',
            '''        u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;
        c->peakBps = 0; c->avgBps = 0; c->elapsedMs = 0; c->startMs = osGetTime();
        u64 writtenTotal = initLen, lastTime = c->startMs; u32 bytesSince = initLen;
        while(ok && c->running && !c->cancelTransfer) {
            u8* slotBuf = NULL; u32 slotIdx = 0;
            if(c->cancelTransfer) { ok = false; snprintf(errDetail, sizeof(errDetail), "已取消"); break; }
            if(!te_session_acquire_slot(&sess, &slotBuf, &slotIdx, &c->running, errDetail, sizeof(errDetail))) { ok = false; snprintf(errDetail, sizeof(errDetail), c->cancelTransfer ? "已取消" : "队列错误"); break; }
            u32 chunkLen = 0; bool hitEof = false;
            while(chunkLen < sessBlk && c->running && !c->cancelTransfer) {
                int r = br_read(&br, slotBuf + chunkLen, sessBlk - chunkLen);''',
        ),
        (
            "传输结束附带浓缩降级报告写入下屏日志",
            "if(c->tele.degradeReport[0])",
            "        free(rxBuf);\n        char lmsg[88];",
            "        free(rxBuf);\n        char lmsg[88];\n        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), \"[降级] %.76s\", c->tele.degradeReport); ls_log(c, lmsg); }",
        ),
        (
            "顶屏显示网络参数与真实堆内存",
            "settings_get_heap_mem(&_hu, &_hf, NULL);",
            '''            char t[1024];
            snprintf(t, sizeof(t),
                "地址: %s:%d   目录: %s\\n"
                "状态: %s\\n"
                "文件: %s\\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu",
                c->ipStr, LS_PORT, c->saveDir,
                c->tele.active ? c->tele.statusText : c->idleStatus,
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                (c->tele.active ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount);''',
            '''            u32 _hu = 0, _hf = 0; settings_get_heap_mem(&_hu, &_hf, NULL);
            char t[1024];
            snprintf(t, sizeof(t),
                "地址: %s:%d   目录: %s\\n"
                "状态: %s\\n"
                "文件: %s\\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu\\n"
                "块:%luK 缓冲:%luK  内存:用%.1f/剩%.1fM",
                c->ipStr, LS_PORT, c->saveDir,
                c->tele.active ? c->tele.statusText : c->idleStatus,
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                (c->tele.active ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount,
                (unsigned long)(te_get_block_size() / 1024), (unsigned long)(te_get_sock_buf_size() / 1024),
                _hu / 1048576.0, _hf / 1048576.0);''',
        ),
    ])


def patch_bridge():
    print("== 5. 更新 bridge_srv.c (zlib开关/zIn/动态单块/降级报告/堆内存) ==")
    patch_ops("bridge_srv.c", [
        (
            "zIn 与 initBuf 改为读取配置档位",
            "u32 zInSz = g_cfgZlibInBytes[",
            '''    z_stream zs = {0}; u8* zIn = NULL;
    if(isZlib) {
        zIn = (u8*)malloc(32 * 1024);
        if(!zIn || inflateInit2(&zs, 15 + 32) != Z_OK) { free(zIn); close(s); br_log(c, "[失败] zlib初始化失败"); return false; }
    }

    u8* initBuf = isCia ? (u8*)memalign(0x1000, TE_BLOCK_SIZE) : NULL;
    u32 initLen = 0;
    if(isCia && !initBuf) ok = false;
    while(ok && isCia && initLen < TE_BLOCK_SIZE && c->running && !c->cancelTransfer) {
        if(!isZlib) {
            if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = TE_BLOCK_SIZE - initLen; if(av < tk) tk = av; memcpy(initBuf + initLen, pre + prePos, tk); prePos += (int)tk; initLen += tk; }
            else { int r = br_recv(s, initBuf + initLen, (int)(TE_BLOCK_SIZE - initLen), &c->running, &c->cancelTransfer); if(r > 0) initLen += (u32)r; else if(r == 0) break; else { ok = false; break; } }
        } else {
            if(zs.avail_in == 0) {
                if(prePos < preLen) { int tk = preLen - prePos; if(tk > 32768) tk = 32768; memcpy(zIn, pre + prePos, (size_t)tk); prePos += tk; zs.next_in = zIn; zs.avail_in = (uInt)tk; }
                else { int r = br_recv(s, zIn, 32768, &c->running, &c->cancelTransfer); if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; } else { if(r < 0) ok = false; break; } }
            }
            zs.next_out = initBuf + initLen; zs.avail_out = TE_BLOCK_SIZE - initLen;
            int zr = inflate(&zs, Z_NO_FLUSH);
            initLen = TE_BLOCK_SIZE - zs.avail_out;''',
            '''    u32 zInSz = g_cfgZlibInBytes[g_settings.netZlibInIdx < CFG_ZIN_COUNT ? g_settings.netZlibInIdx : CFG_ZIN_32K];
    z_stream zs = {0}; u8* zIn = NULL;
    if(isZlib) {
        zIn = (u8*)malloc(zInSz);
        if(!zIn || inflateInit2(&zs, 15 + 32) != Z_OK) { free(zIn); close(s); br_log(c, "[失败] zlib初始化失败"); return false; }
    }

    u32 reqBlk = te_get_block_size();
    u8* initBuf = NULL;
    if(isCia) {
        while(reqBlk >= 128 * 1024 && !initBuf) {
            initBuf = (u8*)memalign(0x1000, reqBlk);
            if(!initBuf) reqBlk /= 2;
        }
    }
    u32 initLen = 0;
    if(isCia && !initBuf) ok = false;
    while(ok && isCia && initLen < reqBlk && c->running && !c->cancelTransfer) {
        if(!isZlib) {
            if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = reqBlk - initLen; if(av < tk) tk = av; memcpy(initBuf + initLen, pre + prePos, tk); prePos += (int)tk; initLen += tk; }
            else { int r = br_recv(s, initBuf + initLen, (int)(reqBlk - initLen), &c->running, &c->cancelTransfer); if(r > 0) initLen += (u32)r; else if(r == 0) break; else { ok = false; break; } }
        } else {
            if(zs.avail_in == 0) {
                if(prePos < preLen) { int tk = preLen - prePos; if(tk > (int)zInSz) tk = (int)zInSz; memcpy(zIn, pre + prePos, (size_t)tk); prePos += tk; zs.next_in = zIn; zs.avail_in = (uInt)tk; }
                else { int r = br_recv(s, zIn, (int)zInSz, &c->running, &c->cancelTransfer); if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; } else { if(r < 0) ok = false; break; } }
            }
            zs.next_out = initBuf + initLen; zs.avail_out = reqBlk - initLen;
            int zr = inflate(&zs, Z_NO_FLUSH);
            initLen = reqBlk - zs.avail_out;''',
        ),
        (
            "主循环改用 sess.blockSize 与动态 zInSz",
            "u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;",
            '''    u64 wTot = initLen, tLast = c->startMs; u32 bSince = initLen;
    while(ok && !zDone && c->running && !c->cancelTransfer) {
        u8* sb = NULL; u32 si = 0;
        if(!te_session_acquire_slot(&sess, &sb, &si, &c->running, errD, sizeof(errD))) { ok = false; break; }
        u32 clen = 0; bool eof = false;
        while(clen < TE_BLOCK_SIZE && c->running && !c->cancelTransfer) {
            if(!isZlib) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = TE_BLOCK_SIZE - clen; if(av < tk) tk = av; memcpy(sb + clen, pre + prePos, tk); prePos += (int)tk; clen += tk; }
                else { int r = br_recv(s, sb + clen, (int)(TE_BLOCK_SIZE - clen), &c->running, &c->cancelTransfer); if(r > 0) clen += (u32)r; else if(r == 0) { eof = true; break; } else { ok = false; break; } }
                if(expectTot > 0 && wTot + clen >= expectTot) { eof = true; break; }
            } else {
                if(zs.avail_in == 0) {
                    if(prePos < preLen) { int tk = preLen - prePos; if(tk > 32768) tk = 32768; memcpy(zIn, pre + prePos, (size_t)tk); prePos += tk; zs.next_in = zIn; zs.avail_in = (uInt)tk; }
                    else { int r = br_recv(s, zIn, 32768, &c->running, &c->cancelTransfer); if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; } else if(r == 0) { eof = true; break; } else { ok = false; break; } }
                }
                zs.next_out = sb + clen; zs.avail_out = TE_BLOCK_SIZE - clen;
                int zr = inflate(&zs, Z_NO_FLUSH);
                clen = TE_BLOCK_SIZE - zs.avail_out;''',
            '''    u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;
    u64 wTot = initLen, tLast = c->startMs; u32 bSince = initLen;
    while(ok && !zDone && c->running && !c->cancelTransfer) {
        u8* sb = NULL; u32 si = 0;
        if(!te_session_acquire_slot(&sess, &sb, &si, &c->running, errD, sizeof(errD))) { ok = false; break; }
        u32 clen = 0; bool eof = false;
        while(clen < sessBlk && c->running && !c->cancelTransfer) {
            if(!isZlib) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = sessBlk - clen; if(av < tk) tk = av; memcpy(sb + clen, pre + prePos, tk); prePos += (int)tk; clen += tk; }
                else { int r = br_recv(s, sb + clen, (int)(sessBlk - clen), &c->running, &c->cancelTransfer); if(r > 0) clen += (u32)r; else if(r == 0) { eof = true; break; } else { ok = false; break; } }
                if(expectTot > 0 && wTot + clen >= expectTot) { eof = true; break; }
            } else {
                if(zs.avail_in == 0) {
                    if(prePos < preLen) { int tk = preLen - prePos; if(tk > (int)zInSz) tk = (int)zInSz; memcpy(zIn, pre + prePos, (size_t)tk); prePos += tk; zs.next_in = zIn; zs.avail_in = (uInt)tk; }
                    else { int r = br_recv(s, zIn, (int)zInSz, &c->running, &c->cancelTransfer); if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; } else if(r == 0) { eof = true; break; } else { ok = false; break; } }
                }
                zs.next_out = sb + clen; zs.avail_out = sessBlk - clen;
                int zr = inflate(&zs, Z_NO_FLUSH);
                clen = sessBlk - zs.avail_out;''',
        ),
        (
            "传输结束附带浓缩降级报告写入下屏日志",
            "if(c->tele.degradeReport[0])",
            "    c->elapsedMs = (u32)(osGetTime() - c->startMs);\n    char lmsg[88];",
            "    c->elapsedMs = (u32)(osGetTime() - c->startMs);\n    char lmsg[88];\n    if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), \"[降级] %.76s\", c->tele.degradeReport); br_log(c, lmsg); }",
        ),
        (
            "启动时从 g_settings 同步 useZlib",
            "c->useZlib = (g_settings.netBridgeZlib != 0);",
            "c->running = true; c->tcpSock = c->udpSock = -1; c->useZlib = false;",
            "c->running = true; c->tcpSock = c->udpSock = -1; c->useZlib = (g_settings.netBridgeZlib != 0);",
        ),
        (
            "按 X 切换 zlib 同步写回配置并保存",
            "g_settings.netBridgeZlib = c->useZlib ? 1 : 0;",
            "if(!c->tele.active && (down & KEY_X)) { c->useZlib = !c->useZlib; needDraw = true; }",
            "if(!c->tele.active && (down & KEY_X)) { c->useZlib = !c->useZlib; g_settings.netBridgeZlib = c->useZlib ? 1 : 0; settings_save(); needDraw = true; }",
        ),
        (
            "顶屏显示网络参数与真实堆内存",
            "settings_get_heap_mem(&_hu, &_hf, NULL);",
            '''            char t[1024];
            snprintf(t, sizeof(t),
                "地址: %s:%d   zlib压缩: %s\\n"
                "状态: %s\\n"
                "文件: %s\\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu",
                c->ipStr, BR_TCP_PORT, c->useZlib ? "开" : "关",
                c->tele.active ? c->tele.statusText : c->idleStatus,
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                (c->tele.active ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount);''',
            '''            u32 _hu = 0, _hf = 0; settings_get_heap_mem(&_hu, &_hf, NULL);
            u32 _zInK = g_cfgZlibInBytes[g_settings.netZlibInIdx < CFG_ZIN_COUNT ? g_settings.netZlibInIdx : CFG_ZIN_32K] / 1024;
            char t[1024];
            snprintf(t, sizeof(t),
                "地址: %s:%d   zlib: %s (zIn:%luK)\\n"
                "状态: %s\\n"
                "文件: %s\\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu\\n"
                "块:%luK 缓冲:%luK  内存:用%.1f/剩%.1fM",
                c->ipStr, BR_TCP_PORT, c->useZlib ? "开" : "关", (unsigned long)_zInK,
                c->tele.active ? c->tele.statusText : c->idleStatus,
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                (c->tele.active ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount,
                (unsigned long)(te_get_block_size() / 1024), (unsigned long)(te_get_sock_buf_size() / 1024),
                _hu / 1048576.0, _hf / 1048576.0);''',
        ),
    ])

    # 兼容 botSync / needBot 两种写法，确保 SELECT 返回后同步 useZlib
    p = SRC / "bridge_srv.c"
    t = p.read_text(encoding="utf-8")
    if "settings_menu_run(); c->useZlib =" not in t:
        t2, n = re.subn(
            r'if\(!c->tele\.active && \(down & KEY_SELECT\)\) \{ settings_menu_run\(\);',
            'if(!c->tele.active && (down & KEY_SELECT)) { settings_menu_run(); c->useZlib = (g_settings.netBridgeZlib != 0);',
            t,
            count=1,
        )
        if n == 1:
            p.write_text(t2, encoding="utf-8")
            print("  [更新] bridge_srv.c: SELECT 返回后同步 useZlib")


def patch_web():
    print("== 6. 更新 web_srv.c (Socket缓冲/动态单块/降级报告/堆内存) ==")
    patch_ops("web_srv.c", [
        (
            "sock_recv_timeout 上限同步 Socket 缓冲设置",
            "size_t maxChunk = te_get_sock_buf_size();",
            "static int sock_recv_timeout(int sock, void* dst, size_t len, int timeoutMs, volatile bool* running, volatile bool* cancelFlag) {\n    if(len > 32 * 1024) len = 32 * 1024;",
            "static int sock_recv_timeout(int sock, void* dst, size_t len, int timeoutMs, volatile bool* running, volatile bool* cancelFlag) {\n    size_t maxChunk = te_get_sock_buf_size();\n    if(len > maxChunk) len = maxChunk;",
        ),
        (
            "PUT /api/file 改用动态单块与 sess.blockSize",
            "u32 reqBlk = te_get_block_size();",
            '''        u8* initBuf = NULL; u32 initLen = 0;
        if(isCia) {
            initBuf = (u8*)memalign(0x1000, TE_BLOCK_SIZE);
            if(!initBuf) { send_r(c, sock, 500, "Error", "text/plain", "OOM", 3); break; }
            while(initLen < TE_BLOCK_SIZE && rem > 0 && c->running && !c->cancelTransfer) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = TE_BLOCK_SIZE - initLen; if(av < tk) tk = av; if(rem < tk) tk = (u32)rem; memcpy(initBuf + initLen, preBody + prePos, tk); prePos += (int)tk; initLen += tk; rem -= tk; }
                else { u32 w = TE_BLOCK_SIZE - initLen; if(rem < w) w = (u32)rem; int r = sock_recv_timeout(sock, initBuf + initLen, (size_t)w, WEB_IDLE_MS, &c->running, &c->cancelTransfer); if(r > 0) { initLen += (u32)r; rem -= (u64)r; } else { ok = false; bool peer = (!c->cancelTransfer && (r == 0 || errno == ECONNRESET || errno == ECONNABORTED || errno == EPIPE)); snprintf(errD, sizeof(errD), c->cancelTransfer ? "已取消" : (peer ? "对方已取消" : (errno == ETIMEDOUT ? "接收超时" : "CIA头错误 %d")), errno); break; } }
            }
            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "已取消"); }
        }
        c->peakBps = 0; c->avgBps = 0; c->elapsedMs = 0; c->startMs = osGetTime();
        te_session_t sess = {0};
        if(ok) ok = te_session_begin_ex(&sess, &c->tele, baseName, saveBase, contentLen, initBuf, initLen, isCia, errD, sizeof(errD));
        free(initBuf);
        u64 wTot = initLen, tLast = c->startMs; u32 bSince = initLen;
        while(ok && rem > 0 && c->running && !c->cancelTransfer) {
            u8* sb = NULL; u32 si = 0;
            if(c->cancelTransfer || !te_session_acquire_slot(&sess, &sb, &si, &c->running, errD, sizeof(errD))) { ok = false; snprintf(errD, sizeof(errD), "已取消"); break; }
            u32 tc = (rem < TE_BLOCK_SIZE) ? (u32)rem : TE_BLOCK_SIZE, clen = 0;''',
            '''        u32 reqBlk = te_get_block_size();
        u8* initBuf = NULL; u32 initLen = 0;
        if(isCia) {
            while(reqBlk >= 128 * 1024 && !initBuf) {
                initBuf = (u8*)memalign(0x1000, reqBlk);
                if(!initBuf) reqBlk /= 2;
            }
            if(!initBuf) { send_r(c, sock, 500, "Error", "text/plain", "OOM", 3); break; }
            while(initLen < reqBlk && rem > 0 && c->running && !c->cancelTransfer) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = reqBlk - initLen; if(av < tk) tk = av; if(rem < tk) tk = (u32)rem; memcpy(initBuf + initLen, preBody + prePos, tk); prePos += (int)tk; initLen += tk; rem -= tk; }
                else { u32 w = reqBlk - initLen; if(rem < w) w = (u32)rem; int r = sock_recv_timeout(sock, initBuf + initLen, (size_t)w, WEB_IDLE_MS, &c->running, &c->cancelTransfer); if(r > 0) { initLen += (u32)r; rem -= (u64)r; } else { ok = false; bool peer = (!c->cancelTransfer && (r == 0 || errno == ECONNRESET || errno == ECONNABORTED || errno == EPIPE)); snprintf(errD, sizeof(errD), c->cancelTransfer ? "已取消" : (peer ? "对方已取消" : (errno == ETIMEDOUT ? "接收超时" : "CIA头错误 %d")), errno); break; } }
            }
            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "已取消"); }
        }
        c->peakBps = 0; c->avgBps = 0; c->elapsedMs = 0; c->startMs = osGetTime();
        te_session_t sess = {0};
        if(ok) ok = te_session_begin_ex(&sess, &c->tele, baseName, saveBase, contentLen, initBuf, initLen, isCia, errD, sizeof(errD));
        free(initBuf);
        u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;
        u64 wTot = initLen, tLast = c->startMs; u32 bSince = initLen;
        while(ok && rem > 0 && c->running && !c->cancelTransfer) {
            u8* sb = NULL; u32 si = 0;
            if(c->cancelTransfer || !te_session_acquire_slot(&sess, &sb, &si, &c->running, errD, sizeof(errD))) { ok = false; snprintf(errD, sizeof(errD), "已取消"); break; }
            u32 tc = (rem < sessBlk) ? (u32)rem : sessBlk, clen = 0;''',
        ),
        (
            "传输结束附带浓缩降级报告写入下屏日志",
            "if(c->tele.degradeReport[0])",
            "        char lmsg[88];\n        if(ok) {",
            "        char lmsg[88];\n        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), \"[降级] %.76s\", c->tele.degradeReport); web_log(c, lmsg); }\n        if(ok) {",
        ),
        (
            "Web 监听 Socket 改用 te_configure_listen_socket",
            "te_configure_listen_socket(c->tcpSock);",
            '''        int yes = 1, bsz = 32 * 1024;
        setsockopt(c->tcpSock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        setsockopt(c->tcpSock, SOL_SOCKET, SO_RCVBUF, &bsz, sizeof(bsz));
        setsockopt(c->tcpSock, SOL_SOCKET, SO_SNDBUF, &bsz, sizeof(bsz));
        fcntl(c->tcpSock, F_SETFL, fcntl(c->tcpSock, F_GETFL, 0) | O_NONBLOCK);''',
            "        te_configure_listen_socket(c->tcpSock);",
        ),
        (
            "顶屏显示网络参数与真实堆内存",
            "settings_get_heap_mem(&_hu, &_hf, NULL);",
            '''            char t[1024];
            snprintf(t, sizeof(t),
                "地址: http://%s:%d/\\n"
                "状态: %s\\n"
                "文件: %s\\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu\\n"
                "最近请求: %.42s",
                c->ipStr, WEB_PORT,
                c->tele.active ? c->tele.statusText : c->idleStatus,
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                (c->tele.active ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount,
                c->lastReq[0] ? c->lastReq : "-");''',
            '''            u32 _hu = 0, _hf = 0; settings_get_heap_mem(&_hu, &_hf, NULL);
            char t[1024];
            snprintf(t, sizeof(t),
                "地址: http://%s:%d/\\n"
                "状态: %s\\n"
                "文件: %s\\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu\\n"
                "块:%luK 缓冲:%luK  内存:用%.1f/剩%.1fM\\n"
                "请求: %.42s",
                c->ipStr, WEB_PORT,
                c->tele.active ? c->tele.statusText : c->idleStatus,
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                (c->tele.active ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount,
                (unsigned long)(te_get_block_size() / 1024), (unsigned long)(te_get_sock_buf_size() / 1024),
                _hu / 1048576.0, _hf / 1048576.0,
                c->lastReq[0] ? c->lastReq : "-");''',
        ),
    ])


def main():
    if not (SRC / "settings.h").exists():
        print("[错误] 未找到 source/settings.h，请先运行阶段一脚本")
        sys.exit(1)

    fix_heap_mem_stats()
    patch_main_soc()
    write_transfer_engine()
    patch_localsend()
    patch_bridge()
    patch_web()

    print("\n[完成] 阶段三（网络块）与真实堆内存统计修复已全部写入，请执行 make 编译验证。")


if __name__ == "__main__":
    main()

