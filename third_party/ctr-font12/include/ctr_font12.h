/*
 * ctr-font12 -- Nintendo 3DS citro3d PICA200 12x12 pixel font & 2D UI renderer
 * Copyright (c) 2026 unfly93
 * SPDX-License-Identifier: MIT
 */

#ifndef CTR_FONT12_H
#define CTR_FONT12_H

#include "ctr_font12_format.h"
#include <3ds.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CTR_FONT12_RGB8(r, g, b) \
    (0xFF000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

#define CTR_FONT12_RGBA8(r, g, b, a) \
    (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

typedef struct {
    uint32_t cmdbuf_size;          /**< citro3d command buffer size (0 -> 0x10000). */
    uint32_t max_quads_per_screen; /**< Max quads queued per screen per frame (0 -> 1024). */
    uint32_t top_clear_rgba;       /**< Top screen clear color in C3D RGBA format (0 -> default). */
    uint32_t bot_clear_rgba;       /**< Bottom screen clear color in C3D RGBA format (0 -> default). */
    int      line_height;          /**< Line step in pixels (<= 0 -> 15). */
    bool     init_c3d;             /**< True to call C3D_Init()/C3D_Fini() internally. */
} CtrFont12Config;

/** Populate cfg with recommended defaults (64 KiB cmdbuf, 1024 quads/screen, dark background). */
void ctr_font12_config_default(CtrFont12Config* cfg);

/**
 * Initialize the citro3d GPU renderer and load an FNT12 binary font from disk/RomFS.
 * @param fnt12_path Path to font12.bin (e.g. "romfs:/font12.bin").
 * @param cfg        Optional configuration (NULL uses ctr_font12_config_default).
 */
bool ctr_font12_init(const char* fnt12_path, const CtrFont12Config* cfg);

/**
 * Initialize the citro3d GPU renderer using an in-memory FNT12 buffer (e.g. embedded via bin2s).
 * @param fnt12_data Pointer to FNT12 binary data (must stay valid if copy_data is false).
 * @param fnt12_size Size in bytes.
 * @param copy_data  If true, copies the buffer internally.
 * @param cfg        Optional configuration (NULL uses ctr_font12_config_default).
 */
bool ctr_font12_init_mem(const uint8_t* fnt12_data,
                         size_t fnt12_size,
                         bool copy_data,
                         const CtrFont12Config* cfg);

/** Shut down the renderer and free GPU/CPU resources. */
void ctr_font12_exit(void);

/** Update top and bottom screen clear colors (C3D 0xRRGGBBAA format). */
void ctr_font12_set_clear_colors(uint32_t top_rgba, uint32_t bot_rgba);

/** Check whether the loaded FNT12 font contains codepoint. */
bool ctr_font12_has_glyph(uint32_t codepoint);

/** Access the underlying parsed FNT12 blob (read-only), or NULL if uninitialized. */
const CtrFont12Blob* ctr_font12_get_blob(void);

/** Begin a dual-screen GPU frame (call outside blocking system applets such as swkbd). */
bool ctr_font12_frame_begin(void);

/** Flush dirty atlas/VBO caches and submit all queued quads to PICA200. */
void ctr_font12_frame_end(void);

/** Queue a solid filled rectangle (clamped to screen bounds). */
void ctr_font12_fill_rect(gfxScreen_t screen, int x, int y, int w, int h, uint32_t color);

/** Queue a 1px rectangle outline. */
void ctr_font12_draw_rect_outline(gfxScreen_t screen, int x, int y, int w, int h, uint32_t color);

/** Queue a bordered progress bar (progress clamped to [0.0f, 1.0f]). */
void ctr_font12_draw_progress(gfxScreen_t screen,
                              int x,
                              int y,
                              int w,
                              int h,
                              float progress,
                              uint32_t fg,
                              uint32_t bg,
                              uint32_t border);

/**
 * Queue wrapped UTF-8 pixel text at (x, y) within max_w pixels.
 * @return Next baseline-top Y coordinate after the last drawn line.
 */
int ctr_font12_draw_text(gfxScreen_t screen,
                         int x,
                         int y,
                         int max_w,
                         uint32_t color,
                         const char* utf8);

/**
 * Queue a 48x48 Nintendo 3DS SMDH icon (6x6 8x8 Morton RGB565 tiles, 4608 bytes) for
 * zero-deswizzle GPU upload and drawing at (x, y). Allocates a 64x64 RGB565 texture (8 KiB)
 * lazily on first call. At most one icon is displayed per frame (latest call wins).
 */
void ctr_font12_draw_smdh_icon(gfxScreen_t screen, int x, int y, const uint8_t* icon48_rgb565);

/** Measure wrapped UTF-8 text using the currently loaded FNT12 font. */
int ctr_font12_measure_utf8(const char* utf8, int max_w, int* out_w, int* out_lines);

#ifdef __cplusplus
}
#endif

#endif /* CTR_FONT12_H */
