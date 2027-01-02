#ifndef TRANSFER_ENGINE_H
#define TRANSFER_ENGINE_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

#define TE_BLOCK_SIZE    (256 * 1024)
#define TE_SOCK_BUF_SIZE (32 * 1024)
#define TE_MAX_SLOTS     32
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
    u64 recvTicks;
    u64 writeTicks;
    u64 waitTicks;
    u64 drawTicks;
} te_telemetry_t;

typedef struct {
    te_telemetry_t* tele;
    bool isCia;
    u32 prevFsPrio;
    bool restoreFsPrio;
    u64 ciaTitleId;
    Handle dstHandle;
    FS_Archive sdmcArchive;
    char finalSdPath[512];
    char partSdPath[528];
    bool usingPartFile;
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
