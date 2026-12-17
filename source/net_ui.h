#pragma once
#include "transfer_engine.h"
#include <3ds.h>

typedef struct {
    char lines[8][88];
    int count;
    u32 seq;
    LightLock lock;
} net_log_t;

void net_log_init(net_log_t* log);
void net_log_add(net_log_t* log, const char* msg);

void net_ui_draw_top(const char* title, u32 headerCol,
                     const char* line1, const char* line2,
                     const te_telemetry_t* tele,
                     u32 peakBps, u32 avgBps, u64 startMs, u32 elapsedMs,
                     const char* extraLine);

void net_ui_draw_bottom(net_log_t* log, u32 titleCol, const char* hint);
