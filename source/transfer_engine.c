#include "transfer_engine.h"
#include "app_i18n.h"
#include "cia_install.h"
#include "ctr_err.h"
#include "ctr_transfer_cia.h"
#include "ctr_transfer_net.h"
#include "settings.h"
#include <stdio.h>
#include <string.h>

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

void te_configure_listen_socket(int sock) {
    ctr_net_configure_listen_socket(sock, te_get_sock_buf_size());
}

void te_configure_client_socket(int sock) {
    ctr_net_configure_client_socket(sock, te_get_sock_buf_size());
}

int te_recv_chunk(int sock, u8* buf, int len, volatile bool* running, u64 timeoutMs) {
    return ctr_net_recv_chunk(sock, buf, len, te_get_sock_buf_size(), running, timeoutMs);
}

void te_send_all(int sock, const void* data, size_t len) {
    (void)ctr_net_send_all(sock, data, len, 10000u);
}

static void sync_tele(te_session_t* s) {
    if(!s || !s->tele) return;
    s->tele->queueUsed     = s->pipeTele.queue_used;
    s->tele->queueSlots    = s->pipeTele.queue_slots;
    s->tele->waitFullCount = s->pipeTele.wait_full_count;
    s->tele->writeTicks    = s->pipeTele.write_ticks;
    s->tele->waitTicks     = s->pipeTele.wait_ticks;
}

static void format_degrade_report(te_session_t* s, u32 reqSlots) {
    if(!s || !s->tele) return;
    const CtrTransferDegrade* deg = &s->pipeTele.degrade;
    if(deg->flags == CTR_TR_DEG_NONE) return;

    fb_report_t rep;
    fb_report_reset(&rep);
    const char* reason = (deg->flags & CTR_TR_DEG_THREAD_FAIL)
                             ? TR(STR_TE_REASON_THREAD)
                             : TR(STR_TE_REASON_MEM);

    if(reqSlots == 0u) {
        if(deg->flags & CTR_TR_DEG_BLOCK_REDUCED) {
            fb_report_add(&rep, TR(STR_TE_DEG_BLK_OOM_FMT),
                (unsigned long)(deg->req_block_size / 1024u),
                (unsigned long)(deg->actual_block_size / 1024u));
        }
    } else if(deg->flags & CTR_TR_DEG_ASYNC_TO_DIRECT) {
        if(deg->flags & CTR_TR_DEG_BLOCK_REDUCED) {
            fb_report_add(&rep, TR(STR_TE_DEG_BLK_OOM_FMT),
                (unsigned long)(deg->req_block_size / 1024u),
                (unsigned long)(deg->actual_block_size / 1024u));
        }
        fb_report_add(&rep, TR(STR_TE_DEG_DIRECT_FMT), (unsigned long)reqSlots, reason);
    } else {
        if(deg->flags & CTR_TR_DEG_BLOCK_REDUCED) {
            fb_report_add(&rep, TR(STR_TE_DEG_BLK_CONTIG_FMT),
                (unsigned long)(deg->req_block_size / 1024u),
                (unsigned long)(deg->actual_block_size / 1024u));
        }
        if(deg->flags & CTR_TR_DEG_SLOTS_REDUCED) {
            fb_report_add(&rep, TR(STR_TE_DEG_SLOTS_FMT),
                (unsigned long)reqSlots, (unsigned long)deg->actual_slots, reason);
        }
    }

    if(fb_report_has(&rep)) {
        snprintf(s->tele->degradeReport, sizeof(s->tele->degradeReport), "%s", fb_report_text(&rep));
    }
}

bool te_session_begin(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, char* errOut, size_t errSize) {
    return te_session_begin_ex(s, tele, relName, saveDir, totalSize, initBlock, initLen, cia_ends_with_ext(relName), errOut, errSize);
}

bool te_session_begin_ex(te_session_t* s, te_telemetry_t* tele, const char* relName, const char* saveDir, u64 totalSize, const u8* initBlock, u32 initLen, bool asCia, char* errOut, size_t errSize) {
    memset(s, 0, sizeof(*s));
    s->tele = tele;
    s->isCia = asCia;

    if(tele) {
        snprintf(tele->currentFile, sizeof(tele->currentFile), "%s", relName);
        snprintf(tele->statusText, sizeof(tele->statusText), "%s",
                 s->isCia ? TR(STR_TE_ST_INSTALLING) : TR(STR_TE_ST_SAVING));
        tele->degradeReport[0] = '\0';
        tele->processed = 0;
        tele->total = totalSize;
        tele->bytesPerSec = 0;
        tele->queueUsed = 0;
        tele->queueSlots = 0;
        tele->waitFullCount = 0;
        tele->recvTicks = 0;
        tele->writeTicks = 0;
        tele->waitTicks = 0;
        tele->drawTicks = 0;
        tele->active = true;
    }

    Handle dstHandle = 0;
    if(s->isCia) {
        if(R_FAILED(cia_prepare_and_start_ex(initBlock, initLen, totalSize,
                                             &s->ciaTitleId, &s->ciaHandle, errOut, errSize))) {
            te_session_end(s, false, totalSize, errOut, errSize);
            return false;
        }
        dstHandle = s->ciaHandle;
    } else {
        CtrTransferError sinkErr = CTR_TR_OK;
        Result sinkRes = 0;
        if(!ctr_sd_sink_open(&s->sdSink, saveDir, relName, totalSize, -16, &sinkErr, &sinkRes)) {
            if(sinkErr == CTR_TR_ERR_NO_SPACE) {
                (void)ctr_check_sd_space(totalSize, errOut, errSize);
            } else {
                ctr_err_format(sinkRes, TR(STR_ERR_OPEN_PREFIX), errOut, errSize);
            }
            te_session_end(s, false, totalSize, errOut, errSize);
            return false;
        }
        dstHandle = s->sdSink.handle;
    }

    u8 slotIdx = (g_settings.netSlotsIdx < CFG_NSLOT_COUNT) ? g_settings.netSlotsIdx : CFG_NSLOT_4;
    u32 reqSlots = g_cfgNetSlotCounts[slotIdx];
    if(reqSlots > TE_MAX_SLOTS) reqSlots = TE_MAX_SLOTS;

    CtrPipeConfig pcfg;
    ctr_pipe_config_default(&pcfg);
    pcfg.block_size  = te_get_block_size();
    pcfg.slot_count  = reqSlots;
    pcfg.batch_limit = te_get_batch_limit();
    pcfg.fs_priority = -16;

    CtrTransferError pipeErr = CTR_TR_OK;
    Result pipeRes = 0;
    if(!ctr_pipe_begin(&s->pipe, dstHandle, &pcfg, initBlock, initLen,
                       &s->pipeTele, &pipeErr, &pipeRes)) {
        if(pipeErr == CTR_TR_ERR_OOM) {
            snprintf(errOut, errSize, "%s",
                     (reqSlots == 0u) ? TR(STR_TE_ERR_DIRECT_OOM) : TR(STR_TE_ERR_ZERO_OOM));
        } else {
            ctr_err_format(pipeRes, TR(STR_ERR_WRITE_PREFIX), errOut, errSize);
        }
        te_session_end(s, false, totalSize, errOut, errSize);
        return false;
    }

    s->blockSize = s->pipe.block_size;
    if(initLen > 0u && tele) {
        tele->processed = s->pipe.write_offset;
        if(tele->total < tele->processed) tele->total = tele->processed;
    }
    sync_tele(s);
    format_degrade_report(s, reqSlots);
    return true;
}

bool te_session_acquire_slot(te_session_t* s, u8** outBuf, u32* outSlot, volatile bool* running, char* errOut, size_t errSize) {
    CtrTransferError err = CTR_TR_OK;
    Result res = 0;
    bool ok = ctr_pipe_acquire_slot(&s->pipe, outBuf, outSlot, running, &err, &res);
    sync_tele(s);
    if(!ok && errOut && errSize > 0) {
        if(err == CTR_TR_ERR_CANCELED) snprintf(errOut, errSize, "Cancelled");
        else if(err == CTR_TR_ERR_OOM) snprintf(errOut, errSize, "Slot OOM");
        else ctr_err_format(res, TR(STR_ERR_WRITE_PREFIX), errOut, errSize);
    }
    return ok;
}

bool te_session_commit_slot(te_session_t* s, u32 slot, u32 len, char* errOut, size_t errSize) {
    CtrTransferError err = CTR_TR_OK;
    Result res = 0;
    bool ok = ctr_pipe_commit_slot(&s->pipe, slot, len, &err, &res);
    sync_tele(s);
    if(!ok && errOut && errSize > 0) {
        ctr_err_format(res, TR(STR_ERR_WRITE_PREFIX), errOut, errSize);
    }
    return ok;
}

bool te_session_end(te_session_t* s, bool ok, u64 expectedTotal, char* errOut, size_t errSize) {
    CtrTransferError pipeErr = CTR_TR_OK;
    Result pipeRes = 0;
    if(s->pipe.active || s->pipe.storage || s->pipe.writer_thread) {
        bool pipeOk = ctr_pipe_end(&s->pipe, ok, expectedTotal, &pipeErr, &pipeRes);
        if(ok && !pipeOk) {
            ok = false;
            if(errOut && errSize > 0) {
                if(pipeErr == CTR_TR_ERR_INCOMPLETE) {
                    snprintf(errOut, errSize, "Incomplete: %llu/%llu",
                             (unsigned long long)s->pipe.write_offset,
                             (unsigned long long)expectedTotal);
                } else {
                    ctr_err_format(pipeRes, TR(STR_ERR_WRITE_PREFIX), errOut, errSize);
                }
            }
        }
    }
    sync_tele(s);

    if(s->isCia && s->ciaHandle) {
        if(ok) {
            if(R_FAILED(cia_finish_and_seed(s->ciaHandle, s->ciaTitleId, errOut, errSize))) {
                ok = false;
            } else if(s->tele) {
                s->tele->installedCount++;
            }
        } else {
            ctr_cia_cancel_install(s->ciaHandle);
        }
        s->ciaHandle = 0;
    } else if(s->sdSink.open || s->sdSink.handle || s->sdSink.archive) {
        CtrTransferError sinkErr = CTR_TR_OK;
        Result sinkRes = 0;
        bool sinkOk = ctr_sd_sink_close(&s->sdSink, ok, &sinkErr, &sinkRes);
        if(ok && !sinkOk) {
            ok = false;
            if(errOut && errSize > 0) {
                const char* pfx = (sinkErr == CTR_TR_ERR_RENAME)
                                      ? TR(STR_ERR_RENAME_PREFIX)
                                      : TR(STR_ERR_CLOSE_PREFIX);
                ctr_err_format(sinkRes, pfx, errOut, errSize);
            }
        }
        if(ok && s->tele) s->tele->savedCount++;
    }

    if(s->tele) {
        s->tele->active = false;
        s->tele->queueUsed = 0;
    }
    return ok;
}
