#!/usr/bin/env python3
import re

# 1. Clean font12.c (same bounds logic as font12_3.c)
font12_src = '''#include "font12.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct __attribute__((packed)) { char magic[8]; u32 glyphCount; u32 reserved; } fnt12_header_t;
typedef struct __attribute__((packed)) { u32 codepoint; u32 dataOffset; u8 advance; u8 pad[3]; } fnt12_entry_t;

static u8* s_blob = NULL;
static u32 s_count = 0;
static const fnt12_entry_t* s_entries = NULL;
static const u16* s_bitmaps = NULL;

bool font12_init(const char* path) {
    FILE* fp = fopen(path, "rb");
    if(!fp) return false;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if(sz < (long)sizeof(fnt12_header_t)) { fclose(fp); return false; }
    s_blob = (u8*)malloc((size_t)sz);
    if(!s_blob || fread(s_blob, 1, (size_t)sz, fp) != (size_t)sz) {
        free(s_blob); s_blob = NULL; fclose(fp); return false;
    }
    fclose(fp);
    const fnt12_header_t* h = (const fnt12_header_t*)s_blob;
    if(memcmp(h->magic, "FNT12", 5) != 0) { free(s_blob); s_blob = NULL; return false; }
    s_count = h->glyphCount;
    s_entries = (const fnt12_entry_t*)(s_blob + sizeof(fnt12_header_t));
    s_bitmaps = (const u16*)(s_blob + sizeof(fnt12_header_t) + (size_t)s_count * sizeof(fnt12_entry_t));
    return true;
}

void font12_exit(void) {
    free(s_blob); s_blob = NULL; s_count = 0; s_entries = NULL; s_bitmaps = NULL;
}

static inline void put_px(u8* fb, int sw, int x, int y, u8 b, u8 g, u8 r) {
    if((unsigned)x >= (unsigned)sw || (unsigned)y >= 240u) return;
    u8* p = fb + ((x * 240 + (239 - y)) * 3);
    p[0] = b; p[1] = g; p[2] = r;
}

void fb_fill_rect(gfxScreen_t scr, int x, int y, int w, int h, u32 col) {
    if(w <= 0 || h <= 0) return;
    int sw = (scr == GFX_TOP) ? 400 : 320;
    u8* fb = gfxGetFramebuffer(scr, GFX_LEFT, NULL, NULL);
    if(!fb) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > sw ? sw : x + w;
    int y1 = y + h > 240 ? 240 : y + h;
    if(x0 >= x1 || y0 >= y1) return;
    u8 r = (col >> 16) & 0xFF, g = (col >> 8) & 0xFF, b = col & 0xFF;
    for(int cx = x0; cx < x1; cx++) {
        u8* p = fb + (cx * 240 + (239 - (y1 - 1))) * 3;
        for(int cy = y1 - 1; cy >= y0; cy--) { p[0] = b; p[1] = g; p[2] = r; p += 3; }
    }
}

void fb_draw_rect_outline(gfxScreen_t scr, int x, int y, int w, int h, u32 col) {
    if(w <= 0 || h <= 0) return;
    fb_fill_rect(scr, x, y, w, 1, col);
    fb_fill_rect(scr, x, y + h - 1, w, 1, col);
    fb_fill_rect(scr, x, y, 1, h, col);
    fb_fill_rect(scr, x + w - 1, y, 1, h, col);
}

void fb_draw_progress(gfxScreen_t scr, int x, int y, int w, int h, float prog, u32 fg, u32 bg, u32 bd) {
    if(prog < 0.0f) prog = 0.0f;
    if(prog > 1.0f) prog = 1.0f;
    fb_fill_rect(scr, x, y, w, h, bg);
    fb_draw_rect_outline(scr, x, y, w, h, bd);
    if(w > 4 && h > 4) fb_fill_rect(scr, x + 2, y + 2, (int)((w - 4) * prog), h - 4, fg);
}

static const fnt12_entry_t* find_glyph(u32 cp) {
    u32 lo = 0, hi = s_count;
    while(lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        if(s_entries[mid].codepoint == cp) return &s_entries[mid];
        if(s_entries[mid].codepoint < cp) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static u32 next_utf8(const char** p) {
    const u8* s = (const u8*)(*p);
    if(!*s) return 0;
    u32 c = *s++;
    if(c < 0x80) { *p = (const char*)s; return c; }
    if((c & 0xE0) == 0xC0 && (s[0] & 0xC0) == 0x80) {
        *p = (const char*)(s + 1);
        return ((c & 0x1F) << 6) | (s[0] & 0x3F);
    }
    if((c & 0xF0) == 0xE0 && (s[0] & 0xC0) == 0x80 && (s[1] & 0xC0) == 0x80) {
        *p = (const char*)(s + 2);
        return ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F);
    }
    *p = (const char*)s;
    return 0xFFFD;
}

int font12_draw_text(gfxScreen_t scr, int x, int y, int maxW, u32 col, const char* utf8) {
    if(!utf8) return y;
    int sw = (scr == GFX_TOP) ? 400 : 320;
    if(x < 0) x = 0;
    if(maxW <= 0 || x + maxW > sw) maxW = sw - x;
    u8* fb = gfxGetFramebuffer(scr, GFX_LEFT, NULL, NULL);
    if(!fb) return y;
    u8 r = (col >> 16) & 0xFF, g = (col >> 8) & 0xFF, b = col & 0xFF;
    int cx = x, cy = y;
    const char* p = utf8;
    while(*p) {
        u32 cp = next_utf8(&p);
        if(!cp) break;
        if(cp == '\r') continue;
        if(cp == '\n') {
            cx = x; cy += 15;
            if(cy + 12 > 240) break;
            continue;
        }
        const fnt12_entry_t* e = find_glyph(cp);
        if(!e) e = find_glyph('?');
        int adv = e ? e->advance : 6;
        if(cx - x + adv > maxW) {
            cx = x; cy += 15;
            if(cy + 12 > 240) break;
        }
        if(e) {
            const u16* rows = s_bitmaps + (e->dataOffset / 2);
            for(int ry = 0; ry < 12; ry++) {
                u16 m = rows[ry]; if(!m) continue;
                for(int rx = 0; rx < adv; rx++) {
                    if(m & (1u << (15 - rx))) put_px(fb, sw, cx + rx, cy + ry, b, g, r);
                }
            }
        }
        cx += adv;
    }
    return cy + 15;
}
'''

with open("/home/repos/localsend3ds-lite/source/font12.c", "w", encoding="utf-8") as f:
    f.write(font12_src)

# 2. Only touch UI buffering & swap in localsend_srv.c and web_srv.c (never touch network/HTTP)
for srv_path in ["/home/repos/localsend3ds-lite/source/localsend_srv.c",
                 "/home/repos/localsend3ds-lite/source/web_srv.c"]:
    with open(srv_path, "r", encoding="utf-8") as f:
        s = f.read()

    # Enable double buffering right before the UI while(aptMainLoop()) loop
    if "gfxSetDoubleBuffering(GFX_TOP, true);" not in s:
        s = s.replace(
            "    u64 lastDraw = 0;
    while(aptMainLoop()) {",
            "    gfxSetDoubleBuffering(GFX_TOP, true);
"
            "    gfxSetDoubleBuffering(GFX_BOTTOM, true);
"
            "    bool needDraw = true;
"
            "    bool prevActive = false;
"
            "    u64 prevProc = ~0ULL, prevSpd = ~0ULL, prevInst = ~0ULL, prevSaved = ~0ULL;
"
            "    char prevFile[256] = {0}, prevStatus[160] = {0}, prevIdle[160] = {0};

"
            "    while(aptMainLoop()) {",
            1
        )

    # Replace time-based redraw trigger with state-change trigger
    s = re.sub(
        r"u64 now = osGetTime\(\);\s*if\(lastDraw == 0 \|\| now - lastDraw >= \(c->tele\.active \? 250 : (?:100|120)\) \|\| down\)\s*\{\s*lastDraw = now;",
        "if(down || c->tele.active != prevActive || c->tele.processed != prevProc || "
        "c->tele.bytesPerSec != prevSpd || c->tele.installedCount != prevInst || "
        "c->tele.savedCount != prevSaved || strcmp(c->tele.currentFile, prevFile) != 0 || "
        "strcmp(c->tele.statusText, prevStatus) != 0 || strcmp(c->idleStatus, prevIdle) != 0) {
"
        "            needDraw = true;
"
        "        }
"
        "        if(needDraw) {
"
        "            needDraw = false;
"
        "            prevActive = c->tele.active; prevProc = c->tele.processed; prevSpd = c->tele.bytesPerSec;
"
        "            prevInst = c->tele.installedCount; prevSaved = c->tele.savedCount;
"
        "            snprintf(prevFile, sizeof(prevFile), "%s", c->tele.currentFile);
"
        "            snprintf(prevStatus, sizeof(prevStatus), "%s", c->tele.statusText);
"
        "            snprintf(prevIdle, sizeof(prevIdle), "%s", c->idleStatus);",
        s,
        count=1
    )
    s = s.replace("lastDraw = 0;", "needDraw = true;")

    # Swap buffers after gfxFlushBuffers() inside the draw block
    s = s.replace(
        "            gfxFlushBuffers();
        }
        gspWaitForVBlank();",
        "            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();",
        1
    )

    # Restore single buffering right after loop ends, before c->running = false;
    if "    gfxSetDoubleBuffering(GFX_TOP, false);" not in s:
        s = s.replace(
            "    }
    c->running = false;",
            "    }
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    c->running = false;",
            1
        )

    with open(srv_path, "w", encoding="utf-8") as f:
        f.write(s)

print("Done: UI double-buffering & redraw-on-change applied without touching network code.")
