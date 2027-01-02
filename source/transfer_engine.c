#include "transfer_engine.h"
#include "app_i18n.h"
#include "cia_install.h"
#include "ctr_err.h"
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
        u64 _wk0 = svcGetSystemTick();
        Result res = FSFILE_Write(s->dstHandle, &w, s->writeOffset + done, data + done, len - done, 0);
        if(s->tele) s->tele->writeTicks += (svcGetSystemTick() - _wk0);
        if(R_FAILED(res) || w == 0) {
            ctr_err_format(res, TR(STR_ERR_WRITE_PREFIX), s->errDetail, sizeof(s->errDetail));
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
                fb_report_add(rep, TR(STR_TE_DEG_BLK_OOM_FMT),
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
        snprintf(tele->statusText, sizeof(tele->statusText), "%s", s->isCia ? TR(STR_TE_ST_INSTALLING) : TR(STR_TE_ST_SAVING));
        tele->degradeReport[0] = '\0';
        tele->processed = 0; tele->total = totalSize; tele->bytesPerSec = 0;
        tele->queueUsed = 0; tele->queueSlots = 0; tele->waitFullCount = 0;
        tele->recvTicks = 0; tele->writeTicks = 0; tele->waitTicks = 0; tele->drawTicks = 0;
        tele->active = true;
    }

    if(s->isCia) {
        if(R_FAILED(cia_prepare_and_start_ex(initBlock, initLen, totalSize, &s->ciaTitleId, &s->dstHandle, errOut, errSize))) {
            te_session_end(s, false, totalSize, errOut, errSize); return false;
        }
    } else {
        if(totalSize > 0 && !ctr_check_sd_space(totalSize, errOut, errSize)) {
            te_session_end(s, false, totalSize, errOut, errSize); return false;
        }
        Result res = FSUSER_OpenArchive(&s->sdmcArchive, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""));
        if(R_FAILED(res)) { ctr_err_format(res, TR(STR_ERR_OPEN_PREFIX), errOut, errSize); te_session_end(s, false, totalSize, errOut, errSize); return false; }
        FSUSER_SetArchivePriority(s->sdmcArchive, (u32)-16);
        const char* base = (strncmp(saveDir, "sdmc:", 5) == 0) ? saveDir + 5 : saveDir;
        snprintf(s->finalSdPath, sizeof(s->finalSdPath), (base[0]=='\0' || strcmp(base,"/")==0) ? "/%s" : "%s/%s", (base[0]=='\0' || strcmp(base,"/")==0) ? relName : base, relName);
        if(strlen(s->finalSdPath) + 5 < 510) {
            snprintf(s->partSdPath, sizeof(s->partSdPath), "%s.part", s->finalSdPath);
            s->usingPartFile = true;
        } else {
            snprintf(s->partSdPath, sizeof(s->partSdPath), "%s", s->finalSdPath);
            s->usingPartFile = false;
        }
        u16 u16buf[512]; FS_Path fsp;
        if(R_FAILED(res = ensure_parent_dirs(s->sdmcArchive, s->partSdPath)) ||
           R_FAILED(res = make_utf16_path(&fsp, u16buf, 512, s->partSdPath)) ||
           R_FAILED(res = FSUSER_OpenFile(&s->dstHandle, s->sdmcArchive, fsp, FS_OPEN_WRITE | FS_OPEN_CREATE, 0))) {
            ctr_err_format(res, TR(STR_ERR_OPEN_PREFIX), errOut, errSize);
            s->partSdPath[0] = '\0';
            te_session_end(s, false, totalSize, errOut, errSize); return false;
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
            snprintf(errOut, errSize, "%s", TR(STR_TE_ERR_DIRECT_OOM));
            te_session_end(s, false, totalSize, errOut, errSize);
            return false;
        }
    } else {
        bool sawMemFail = false, sawThFail = false;
        u32 origBlk = s->blockSize;
        u32 curBlk = origBlk;
        while(!s->asyncEnabled) {
            for(int si = (int)slotIdx; si >= CFG_NSLOT_2; si--) {
                u32 slots = g_cfgNetSlotCounts[si];
                s->storage = (u8*)memalign(0x1000, (size_t)slots * curBlk);
                if(!s->storage) { sawMemFail = true; continue; }
                s->blockSize = curBlk;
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
            if(s->asyncEnabled || curBlk <= 128 * 1024) break;
            curBlk /= 2;
        }

        if(s->asyncEnabled) {
            if(s->blockSize < origBlk) {
                fb_report_add(&rep, TR(STR_TE_DEG_BLK_CONTIG_FMT),
                    (unsigned long)(origBlk / 1024), (unsigned long)(s->blockSize / 1024));
            }
            if(s->slotCount < reqSlots) {
                fb_report_add(&rep, TR(STR_TE_DEG_SLOTS_FMT),
                    (unsigned long)reqSlots, (unsigned long)s->slotCount,
                    (sawThFail && !sawMemFail) ? TR(STR_TE_REASON_THREAD) : TR(STR_TE_REASON_MEM));
            }
        } else {
            s->blockSize = origBlk;
            if(!alloc_direct_block(s, &rep)) {
                snprintf(errOut, errSize, "%s", TR(STR_TE_ERR_ZERO_OOM));
                te_session_end(s, false, totalSize, errOut, errSize);
                return false;
            }
            fb_report_add(&rep, TR(STR_TE_DEG_DIRECT_FMT),
                (unsigned long)reqSlots,
                (sawThFail && !sawMemFail) ? TR(STR_TE_REASON_THREAD) : TR(STR_TE_REASON_MEM));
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
        u64 _wt0 = svcGetSystemTick();
        CondVar_WaitTimeout(&s->notFull, &s->lock, 25 * 1000 * 1000LL);
        if(s->tele) s->tele->waitTicks += (svcGetSystemTick() - _wt0);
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
        if(s->dstHandle) {
            Result cr = FSFILE_Close(s->dstHandle);
            s->dstHandle = 0;
            if(ok && R_FAILED(cr)) {
                ok = false;
                ctr_err_format(cr, TR(STR_ERR_CLOSE_PREFIX), errOut, errSize);
            }
        }
        if(s->sdmcArchive && s->partSdPath[0]) {
            u16 u1[512], u2[512];
            FS_Path fPart, fFinal;
            bool partValid = R_SUCCEEDED(make_utf16_path(&fPart, u1, 512, s->partSdPath));
            if(s->usingPartFile) {
                if(ok) {
                    if(partValid && R_SUCCEEDED(make_utf16_path(&fFinal, u2, 512, s->finalSdPath))) {
                        FSUSER_DeleteFile(s->sdmcArchive, fFinal);
                        Result rr = FSUSER_RenameFile(s->sdmcArchive, fPart, s->sdmcArchive, fFinal);
                        if(R_FAILED(rr)) {
                            ok = false;
                            ctr_err_format(rr, TR(STR_ERR_RENAME_PREFIX), errOut, errSize);
                            FSUSER_DeleteFile(s->sdmcArchive, fPart);
                        }
                    } else {
                        ok = false;
                        if(partValid) FSUSER_DeleteFile(s->sdmcArchive, fPart);
                    }
                } else if(partValid) {
                    FSUSER_DeleteFile(s->sdmcArchive, fPart);
                }
            } else if(!ok && partValid) {
                FSUSER_DeleteFile(s->sdmcArchive, fPart);
            }
            s->partSdPath[0] = '\0';
        }
        if(s->sdmcArchive) { FSUSER_CloseArchive(s->sdmcArchive); s->sdmcArchive = 0; }
        if(ok && s->tele) s->tele->savedCount++;
    }
    if(s->restoreFsPrio) { FSUSER_SetPriority(s->prevFsPrio); s->restoreFsPrio = false; }
    if(s->tele) { s->tele->active = false; s->tele->queueUsed = 0; }
    aptSetSleepAllowed(true);
    return ok;
}
