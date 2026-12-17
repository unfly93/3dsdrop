#include "transfer_engine.h"
#include "cia_install.h"
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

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
    int yes = 1, bufSz = TE_SOCK_BUF_SIZE;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufSz, sizeof(bufSz));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufSz, sizeof(bufSz));
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
}

void te_configure_client_socket(int sock) {
    int bufSz = TE_SOCK_BUF_SIZE;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &bufSz, sizeof(bufSz));
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &bufSz, sizeof(bufSz));
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
}
int te_recv_chunk(int sock, u8* buf, int len, volatile bool* running, u64 timeoutMs) {
    if(len > 32 * 1024) len = 32 * 1024;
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
    s->writeOffset += len; return true;
}

static void writer_thread_fn(void* arg) {
    te_session_t* s = (te_session_t*)arg;
    u8* mergeBuf = (u8*)memalign(0x1000, 2 * 1024 * 1024);
    while(true) {
        LightLock_Lock(&s->lock);
        while(s->queued == 0 && !s->producerDone && !s->abort) CondVar_Wait(&s->notEmpty, &s->lock);
        if(s->abort || (s->producerDone && s->queued == 0)) { LightLock_Unlock(&s->lock); break; }
        u32 slot = s->readIdx, len = s->slotSizes[slot], batch = 1, totalLen = len;
        bool wraps = false;
        while(batch < s->queued && totalLen + s->slotSizes[(slot + batch) % s->slotCount] <= (2 * 1024 * 1024)) {
            u32 prevIdx = (slot + batch - 1) % s->slotCount;
            u32 nextIdx = (slot + batch) % s->slotCount;
            if(s->slotSizes[prevIdx] != TE_BLOCK_SIZE) break;
            if(nextIdx < prevIdx) wraps = true;
            totalLen += s->slotSizes[nextIdx];
            batch++;
        }
        const u8* writePtr = s->storage + (size_t)slot * TE_BLOCK_SIZE;
        if(batch > 1) {
            if(!wraps) {
                /* 连续且无回绕时可直接写 storage */
            } else if(mergeBuf != NULL) {
                size_t pos = 0;
                for(u32 k = 0; k < batch; k++) {
                    u32 idx = (slot + k) % s->slotCount;
                    u32 sz = s->slotSizes[idx];
                    memcpy(mergeBuf + pos, s->storage + (size_t)idx * TE_BLOCK_SIZE, sz);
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
        s->inUse -= batch; if(s->tele) s->tele->queueUsed = s->inUse;
        if(!ok) { s->failed = true; s->abort = true; }
        CondVar_Broadcast(&s->notFull); CondVar_Broadcast(&s->notEmpty);
        bool done = s->abort || (s->producerDone && s->queued == 0 && s->inUse == 0);
        LightLock_Unlock(&s->lock);
        if(done) break;
    }
    if(mergeBuf) free(mergeBuf);
}
bool te_session_begin(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, char* errOut, size_t errSize) {
    return te_session_begin_ex(s, tele, relName, saveDir, totalSize, initBlock, initLen, cia_ends_with_ext(relName), errOut, errSize);
}
bool te_session_begin_ex(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, bool asCia, char* errOut, size_t errSize) {
    memset(s, 0, sizeof(*s)); s->tele = tele; s->isCia = asCia;
    aptSetSleepAllowed(false);
    if(R_SUCCEEDED(FSUSER_GetPriority(&s->prevFsPrio)) && R_SUCCEEDED(FSUSER_SetPriority((u32)-16))) s->restoreFsPrio = true;
    if(tele) {
        snprintf(tele->currentFile, sizeof(tele->currentFile), "%s", relName);
        snprintf(tele->statusText, sizeof(tele->statusText), s->isCia ? "安装 CIA 中..." : "保存文件中...");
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
        FSFILE_SetSize(s->dstHandle, 0); FSFILE_SetPriority(s->dstHandle, (u32)-16);
    }
    if(initLen > 0) {
        if(!write_block_sync(s, initBlock, initLen)) { snprintf(errOut, errSize, "%s", s->errDetail); te_session_end(s, false, totalSize, errOut, errSize); return false; }
        if(tele) { tele->processed = s->writeOffset; if(tele->total < tele->processed) tele->total = tele->processed; }
    }
    LightLock_Init(&s->lock); CondVar_Init(&s->notEmpty); CondVar_Init(&s->notFull);
    for(u32 slots = TE_MAX_SLOTS; slots >= TE_MIN_SLOTS; slots /= 2) {
        s->storage = (u8*)memalign(0x1000, (size_t)slots * TE_BLOCK_SIZE);
        if(s->storage) {
            s->slotCount = slots;
            s->writerThread = threadCreate(writer_thread_fn, s, 0x10000, 0x20, 0, false);
            if(s->writerThread) { s->asyncEnabled = true; if(tele) tele->queueSlots = slots; break; }
            free(s->storage); s->storage = NULL; s->slotCount = 0;
        }
    }
    return true;
}
bool te_session_acquire_slot(te_session_t* s, u8** outBuf, u32* outSlot, volatile bool* running, char* errOut, size_t errSize) {
    if(!s->asyncEnabled) {
        if(!s->storage) s->storage = (u8*)memalign(0x1000, TE_BLOCK_SIZE);
        if(!s->storage) { snprintf(errOut, errSize, "Slot OOM"); return false; }
        *outBuf = s->storage; *outSlot = 0; return true;
    }
    while(*running) {
        LightLock_Lock(&s->lock);
        if(s->failed) { snprintf(errOut, errSize, "%s", s->errDetail); LightLock_Unlock(&s->lock); return false; }
        if(s->inUse < s->slotCount) {
            *outSlot = s->writeIdx; *outBuf = s->storage + (size_t)s->writeIdx * TE_BLOCK_SIZE;
            LightLock_Unlock(&s->lock); return true;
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
    s->slotSizes[slot] = len; s->writeIdx = (s->writeIdx + 1) % s->slotCount;
    s->queued++; s->inUse++; if(s->tele) s->tele->queueUsed = s->inUse;
    CondVar_Signal(&s->notEmpty); LightLock_Unlock(&s->lock); return true;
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
    aptSetSleepAllowed(true); return ok;
}
