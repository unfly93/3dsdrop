#pragma once
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

#define RGB8(r, g, b) (((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))

bool font12_init(const char* romfsPath);
void font12_exit(void);
void fb_fill_rect(gfxScreen_t screen, int x, int y, int w, int h, u32 color);
void fb_draw_rect_outline(gfxScreen_t screen, int x, int y, int w, int h, u32 color);
void fb_draw_progress(gfxScreen_t screen, int x, int y, int w, int h, float progress, u32 fg, u32 bg, u32 border);
int font12_draw_text(gfxScreen_t screen, int x, int y, int maxW, u32 color, const char* utf8);

void fb_draw_topbar_status(void);
