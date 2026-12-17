#pragma once
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

#define TE_BLOCK_SIZE (128 * 1024)
#define TE_SOCK_BUF_SIZE (32 * 1024)
#define TE_MAX_SLOTS 32
#define TE_MIN_SLOTS 4

typedef struct {
    volatile bool active;
    char currentFile[128];
    char statusText[160];
    volatile u64 processed;
    volatile u64 total;
    volatile u32 bytesPerSec;
    volatile u32 queueUsed;
    volatile u32 queueSlots;
    volatile u32 waitFullCount;
    volatile u32 installedCount;
    volatile u32 savedCount;
} te_telemetry_t;

typedef struct {
    bool isCia;
    Handle dstHandle;
    FS_Archive sdmcArchive;
    u64 ciaTitleId;
    u64 writeOffset;
    u8* storage;
    u32 slotSizes[TE_MAX_SLOTS];
    u32 slotCount, readIdx, writeIdx, queued, inUse;
    LightLock lock;
    CondVar notEmpty, notFull;
    bool asyncEnabled, producerDone, abort, failed;
    char errDetail[160];
    Thread writerThread;
    u32 prevFsPrio;
    bool restoreFsPrio;
    te_telemetry_t* tele;
} te_session_t;

void te_configure_listen_socket(int sock);
void te_configure_client_socket(int sock);
int te_recv_chunk(int sock, u8* buf, int len, volatile bool* running, u64 timeoutMs);
void te_send_all(int sock, const void* data, size_t len);
bool te_session_begin(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, char* errOut, size_t errSize);
bool te_session_begin_ex(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, bool asCia, char* errOut, size_t errSize);
bool te_session_acquire_slot(te_session_t* s, u8** outBuf, u32* outSlot, volatile bool* running, char* errOut, size_t errSize);
bool te_session_commit_slot(te_session_t* s, u32 slot, u32 len, char* errOut, size_t errSize);
bool te_session_end(te_session_t* s, bool ok, u64 expectedTotal, char* errOut, size_t errSize);
