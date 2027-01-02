#pragma once
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

#define RGB8(r, g, b)     (0xFF000000u | ((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))
#define RGBA8(r, g, b, a) (((u32)(a) << 24) | ((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))

bool font12_init(const char* romfsPath);
void font12_exit(void);

/* Unified PICA200 GPU frame lifecycle (call outside system applets like swkbd) */
bool ui_frame_begin(void);
void ui_frame_end(void);

void fb_fill_rect(gfxScreen_t screen, int x, int y, int w, int h, u32 color);
void fb_draw_rect_outline(gfxScreen_t screen, int x, int y, int w, int h, u32 color);
void fb_draw_progress(gfxScreen_t screen, int x, int y, int w, int h, float progress, u32 fg, u32 bg, u32 border);
int  font12_draw_text(gfxScreen_t screen, int x, int y, int maxW, u32 color, const char* utf8);
void fb_draw_smdh_icon(gfxScreen_t screen, int x, int y, const u8* icon48_rgb565);

void fb_draw_topbar_status(void);
void font12_format_eta(u64 remBytes, u64 bytesPerSec, char* out, size_t outSz);
