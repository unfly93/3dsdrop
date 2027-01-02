#include "net_ui.h"
#include "app_i18n.h"
#include "font12.h"
#include "settings.h"
#include <stdio.h>
#include <string.h>

void net_log_init(net_log_t* log) {
    memset(log, 0, sizeof(*log));
    LightLock_Init(&log->lock);
}

void net_log_add(net_log_t* log, const char* msg) {
    LightLock_Lock(&log->lock);
    if(log->count < 8) {
        snprintf(log->lines[log->count++], 88, "%s", msg);
    } else {
        memmove(log->lines[0], log->lines[1], sizeof(log->lines[0]) * 7);
        snprintf(log->lines[7], 88, "%s", msg);
    }
    log->seq++;
    LightLock_Unlock(&log->lock);
}

void net_ui_draw_top(const char* title, u32 headerCol,
                     const char* line1, const char* line2,
                     const te_telemetry_t* tele,
                     u32 peakBps, u32 avgBps, u64 startMs, u32 elapsedMs,
                     const char* extraLine) {
    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
    fb_fill_rect(GFX_TOP, 0, 0, 400, 24, headerCol);
    font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), title);
    fb_draw_topbar_status();

    u32 hu = 0, hf = 0;
    settings_get_heap_mem(&hu, &hf, NULL);
    u64 now = osGetTime();
    u64 showMs = (tele->active && startMs > 0 && now >= startMs) ? (now - startMs) : elapsedMs;

    char etaStr[16];
    u64 etaRate = tele->bytesPerSec ? (u64)tele->bytesPerSec : (u64)avgBps;
    if(etaRate == 0 && tele->active && showMs > 0 && tele->processed > 0) {
        etaRate = (tele->processed * 1000ULL) / showMs;
    }
    if(tele->active && tele->total > tele->processed) {
        font12_format_eta(tele->total - tele->processed, etaRate, etaStr, sizeof(etaStr));
    } else if(!tele->active && tele->total > 0 && tele->processed >= tele->total) {
        snprintf(etaStr, sizeof(etaStr), "00:00");
    } else {
        snprintf(etaStr, sizeof(etaStr), "--:--");
    }

    char t[1024];
    int n = snprintf(t, sizeof(t),
        TR(STR_NETUI_STATS_FMT),
        line1, line2,
        tele->currentFile[0] ? tele->currentFile : "-",
        tele->processed / 1048576.0, tele->total / 1048576.0,
        tele->total ? (tele->processed * 100.0 / tele->total) : 0.0,
        tele->bytesPerSec / 1048576.0, peakBps / 1048576.0, avgBps / 1048576.0,
        showMs / 1000.0, etaStr,
        (unsigned long)tele->queueUsed, (unsigned long)tele->queueSlots, (unsigned long)tele->waitFullCount,
        (unsigned long)(te_get_block_size() / 1024), (unsigned long)(te_get_sock_buf_size() / 1024),
        hu / 1048576.0, hf / 1048576.0);
    if(extraLine && extraLine[0] && n > 0 && (size_t)n + 2 < sizeof(t)) {
        snprintf(t + n, sizeof(t) - (size_t)n, "\n%s", extraLine);
    }

    int ty = font12_draw_text(GFX_TOP, 12, extraLine ? 30 : 32, 376, RGB8(230, 236, 245), t);
    if(g_settings.netPerfDebug) {
        char pl[128];
        snprintf(pl, sizeof(pl), TR(STR_NETUI_PERF_FMT),
            (double)tele->recvTicks / (double)SYSCLOCK_ARM11,
            (double)tele->writeTicks / (double)SYSCLOCK_ARM11,
            (double)tele->waitTicks / (double)SYSCLOCK_ARM11,
            (double)tele->drawTicks / (double)SYSCLOCK_ARM11);
        font12_draw_text(GFX_TOP, 12, ty + 2, 376, RGB8(147, 197, 253), pl);
    }
    fb_draw_progress(GFX_TOP, 12, extraLine ? 206 : 204, 376, extraLine ? 18 : 20,
                     tele->total ? (float)tele->processed / (float)tele->total : 0.0f,
                     RGB8(52, 199, 89), RGB8(34, 40, 52), RGB8(90, 105, 130));
}

void net_ui_draw_bottom(net_log_t* log, u32 titleCol, const char* hint) {
    fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
    font12_draw_text(GFX_BOTTOM, 12, 12, 296, titleCol, TR(STR_LOG_HEADER));
    char snap[8][88];
    int cnt = 0;
    LightLock_Lock(&log->lock);
    cnt = log->count;
    memcpy(snap, log->lines, sizeof(snap));
    LightLock_Unlock(&log->lock);
    int ly = 32;
    for(int i = 0; i < cnt && ly < 192; i++) {
        ly = font12_draw_text(GFX_BOTTOM, 12, ly, 296, RGB8(220, 230, 242), snap[i]);
    }
    font12_draw_text(GFX_BOTTOM, 12, 206, 296, RGB8(148, 163, 184), hint);
}
