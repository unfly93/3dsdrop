#include "font12.h"
#include "ctr_font12.h"

#include <stdio.h>
#include <time.h>

bool font12_init(const char* romfsPath) {
    CtrFont12Config cfg;
    ctr_font12_config_default(&cfg);
    return ctr_font12_init(romfsPath, &cfg);
}

void font12_exit(void) {
    ctr_font12_exit();
}

bool ui_frame_begin(void) {
    return ctr_font12_frame_begin();
}

void ui_frame_end(void) {
    ctr_font12_frame_end();
}

void fb_fill_rect(gfxScreen_t scr, int x, int y, int w, int h, u32 col) {
    ctr_font12_fill_rect(scr, x, y, w, h, col);
}

void fb_draw_rect_outline(gfxScreen_t scr, int x, int y, int w, int h, u32 col) {
    ctr_font12_draw_rect_outline(scr, x, y, w, h, col);
}

void fb_draw_progress(gfxScreen_t scr, int x, int y, int w, int h, float prog, u32 fg, u32 bg, u32 bd) {
    ctr_font12_draw_progress(scr, x, y, w, h, prog, fg, bg, bd);
}

int font12_draw_text(gfxScreen_t scr, int x, int y, int maxW, u32 col, const char* utf8) {
    return ctr_font12_draw_text(scr, x, y, maxW, col, utf8);
}

void fb_draw_smdh_icon(gfxScreen_t scr, int x, int y, const u8* icon48_rgb565) {
    ctr_font12_draw_smdh_icon(scr, x, y, icon48_rgb565);
}

void fb_draw_topbar_status(void) {
    u8 bat = 0;
    bool chg = false;
    MCUHWC_GetBatteryLevel(&bat);
    MCURTC_GetChargingState(&chg);
    time_t now = time(NULL);
    struct tm* tm = localtime(&now);
    char rt[32];
    snprintf(rt, sizeof(rt), "%02d:%02d %u%%%s",
             tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0, bat, chg ? "+" : "");
    font12_draw_text(GFX_TOP, 334, 6, 64,
                     chg ? RGB8(134, 239, 172) : RGB8(230, 240, 255), rt);
}

void font12_format_eta(u64 remBytes, u64 bytesPerSec, char* out, size_t outSz) {
    if (!out || outSz == 0) return;
    if (bytesPerSec == 0) {
        snprintf(out, outSz, "--:--");
        return;
    }
    if (remBytes == 0) {
        snprintf(out, outSz, "00:00");
        return;
    }
    u64 sec = (remBytes + bytesPerSec - 1ULL) / bytesPerSec;
    if (sec > 359999ULL) sec = 359999ULL;
    unsigned h = (unsigned)(sec / 3600ULL);
    unsigned m = (unsigned)((sec % 3600ULL) / 60ULL);
    unsigned s = (unsigned)(sec % 60ULL);
    if (h > 0) snprintf(out, outSz, "%u:%02u:%02u", h, m, s);
    else snprintf(out, outSz, "%02u:%02u", m, s);
}
