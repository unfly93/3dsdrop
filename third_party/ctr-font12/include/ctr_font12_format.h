/*
 * ctr-font12 -- Lightweight 12x12 bitmap font & PICA200 A4 Morton dynamic atlas
 * Copyright (c) 2026 unfly93
 * SPDX-License-Identifier: MIT
 *
 * Pure ISO C11 core header (zero 3DS / libctru / citro3d dependencies).
 * Suitable for host PC unit tests and offline tooling as well as Nintendo 3DS.
 */

#ifndef CTR_FONT12_FORMAT_H
#define CTR_FONT12_FORMAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * PICA200 512x256 GPU_A4 dynamic glyph atlas layout:
 * - Total size: 512 * 256 / 2 = 65,536 bytes (64 KiB)
 * - Cell size:  16x16 px (aligned to 2x2 PICA200 8x8 Morton tiles = 128 bytes/cell)
 * - Slot grid:  32 columns x 16 rows = 512 slots
 *   - Slot 0:      reserved solid opaque white cell (0xFF) for untextured rectangles
 *   - Slots 1..511: 511 dynamic 12x12 glyph slots (with 4px transparent right/bottom guard)
 */
#define CTR_FONT12_ATLAS_W           512u
#define CTR_FONT12_ATLAS_H           256u
#define CTR_FONT12_ATLAS_CELL        16u
#define CTR_FONT12_ATLAS_COLS        (CTR_FONT12_ATLAS_W / CTR_FONT12_ATLAS_CELL)
#define CTR_FONT12_ATLAS_ROWS        (CTR_FONT12_ATLAS_H / CTR_FONT12_ATLAS_CELL)
#define CTR_FONT12_ATLAS_SLOTS       (CTR_FONT12_ATLAS_COLS * CTR_FONT12_ATLAS_ROWS)
#define CTR_FONT12_ATLAS_TILES_X     (CTR_FONT12_ATLAS_W / 8u)
#define CTR_FONT12_ATLAS_SIZE_BYTES  ((CTR_FONT12_ATLAS_W * CTR_FONT12_ATLAS_H) / 2u)
#define CTR_FONT12_ATLAS_HASH_SIZE   1024u
#define CTR_FONT12_GLYPH_BYTES       24u /* 12 rows x uint16_t */

/** FNT12 binary file header (16 bytes, little-endian). */
typedef struct {
    char     magic[8];    /* "FNT12\0\0\0" */
    uint32_t glyph_count; /* Number of sorted entries */
    uint32_t reserved;    /* Reserved (0) */
} CtrFont12Header;

/** FNT12 sorted glyph index entry (12 bytes, little-endian). */
typedef struct {
    uint32_t codepoint;   /* Unicode code point (BMP 0..0xFFFF or full UCS) */
    uint32_t data_offset; /* Byte offset into bitmap data section (multiple of 24) */
    uint8_t  advance;     /* Horizontal advance in pixels (typically 6 or 12) */
    uint8_t  pad[3];
} CtrFont12Entry;

/** Parsed FNT12 font blob handle (host & 3DS). */
typedef struct {
    uint8_t*              owned_buf;
    const uint8_t*        raw;
    size_t                raw_size;
    uint32_t              glyph_count;
    const CtrFont12Entry* entries;
    const uint16_t*       bitmaps;
    size_t                bitmap_bytes;
} CtrFont12Blob;

/** Per-slot metadata for the 512-slot dynamic atlas cache. */
typedef struct {
    uint32_t codepoint;
    uint32_t last_frame;
    uint8_t  advance;
    uint8_t  used;
    uint8_t  pinned;
} CtrFont12AtlasSlot;

/** Pure C11 dynamic glyph atlas LRU cache manager (operates on caller's 64 KiB A4 buffer). */
typedef struct {
    const CtrFont12Blob* blob;
    uint8_t*             pixels; /* Caller-owned CTR_FONT12_ATLAS_SIZE_BYTES buffer */
    CtrFont12AtlasSlot   slots[CTR_FONT12_ATLAS_SLOTS];
    uint16_t             hash_slot[CTR_FONT12_ATLAS_HASH_SIZE];
    uint32_t             hash_tombstones;
    uint32_t             next_free_slot;
    uint32_t             evict_cursor;
    uint32_t             frame_gen;
    uint16_t             fallback_slot;
} CtrFont12Atlas;

/* ---- PICA200 8x8 Morton Swizzle & GPU_A4 Inline Math ---- */

static inline uint32_t ctr_font12_morton8(uint32_t x, uint32_t y) {
    return (x & 1u)
         | ((y & 1u) << 1)
         | ((x & 2u) << 1)
         | ((y & 2u) << 2)
         | ((x & 4u) << 2)
         | ((y & 4u) << 3);
}

static inline uint32_t ctr_font12_a4_byte_index(uint32_t x, uint32_t y) {
    uint32_t tile = (y >> 3) * CTR_FONT12_ATLAS_TILES_X + (x >> 3);
    uint32_t m = ctr_font12_morton8(x & 7u, y & 7u);
    return (tile << 5) + (m >> 1);
}

static inline void ctr_font12_a4_set_pixel(uint8_t* atlas, uint32_t x, uint32_t y, uint8_t alpha4) {
    uint32_t tile = (y >> 3) * CTR_FONT12_ATLAS_TILES_X + (x >> 3);
    uint32_t m = ctr_font12_morton8(x & 7u, y & 7u);
    uint32_t idx = (tile << 5) + (m >> 1);
    uint8_t v = (uint8_t)(alpha4 & 0x0Fu);
    if ((m & 1u) == 0u) {
        atlas[idx] = (uint8_t)((atlas[idx] & 0xF0u) | v);
    } else {
        atlas[idx] = (uint8_t)((atlas[idx] & 0x0Fu) | (uint8_t)(v << 4));
    }
}

static inline uint8_t ctr_font12_a4_get_pixel(const uint8_t* atlas, uint32_t x, uint32_t y) {
    uint32_t tile = (y >> 3) * CTR_FONT12_ATLAS_TILES_X + (x >> 3);
    uint32_t m = ctr_font12_morton8(x & 7u, y & 7u);
    uint32_t idx = (tile << 5) + (m >> 1);
    return ((m & 1u) == 0u) ? (uint8_t)(atlas[idx] & 0x0Fu) : (uint8_t)((atlas[idx] >> 4) & 0x0Fu);
}

static inline void ctr_font12_a4_fill_slot(uint8_t* atlas, uint32_t slot, uint8_t byte_fill) {
    uint32_t sc = slot % CTR_FONT12_ATLAS_COLS;
    uint32_t sr = slot / CTR_FONT12_ATLAS_COLS;
    uint32_t tile_row0 = ((sr * 2u) * CTR_FONT12_ATLAS_TILES_X + (sc * 2u)) * 32u;
    uint32_t tile_row1 = ((sr * 2u + 1u) * CTR_FONT12_ATLAS_TILES_X + (sc * 2u)) * 32u;
    memset(atlas + tile_row0, byte_fill, 64u);
    memset(atlas + tile_row1, byte_fill, 64u);
}

static inline void ctr_font12_a4_write_glyph12(uint8_t* atlas,
                                               uint32_t slot,
                                               const uint16_t rows[12],
                                               uint8_t advance) {
    ctr_font12_a4_fill_slot(atlas, slot, 0x00u);
    uint32_t base_x = (slot % CTR_FONT12_ATLAS_COLS) * CTR_FONT12_ATLAS_CELL;
    uint32_t base_y = (slot / CTR_FONT12_ATLAS_COLS) * CTR_FONT12_ATLAS_CELL;
    uint32_t w = (advance > 12u) ? 12u : (uint32_t)advance;
    for (uint32_t ry = 0u; ry < 12u; ry++) {
        uint16_t m = rows[ry];
        if (!m) continue;
        for (uint32_t rx = 0u; rx < w; rx++) {
            if (m & (uint16_t)(1u << (15u - rx))) {
                ctr_font12_a4_set_pixel(atlas, base_x + rx, base_y + ry, 0x0Fu);
            }
        }
    }
}

/*
 * PICA200 texture V origin:
 * Memory row y = 0 (top of untiled texture) maps to v = 1.0f;
 * Memory row y = CTR_FONT12_ATLAS_H (bottom) maps to v = 0.0f.
 */
static inline void ctr_font12_atlas_slot_uv(uint32_t slot,
                                            uint32_t w,
                                            uint32_t h,
                                            float* u0,
                                            float* u1,
                                            float* v_top,
                                            float* v_bot) {
    uint32_t ax = (slot % CTR_FONT12_ATLAS_COLS) * CTR_FONT12_ATLAS_CELL;
    uint32_t ay = (slot / CTR_FONT12_ATLAS_COLS) * CTR_FONT12_ATLAS_CELL;
    *u0    = (float)ax / (float)CTR_FONT12_ATLAS_W;
    *u1    = (float)(ax + w) / (float)CTR_FONT12_ATLAS_W;
    *v_top = 1.0f - (float)ay / (float)CTR_FONT12_ATLAS_H;
    *v_bot = 1.0f - (float)(ay + h) / (float)CTR_FONT12_ATLAS_H;
}

/* ---- Pure C11 Core API ---- */

/** Parse and validate an FNT12 blob in memory. If copy_data is true, copies into an owned buffer. */
bool ctr_font12_blob_load_mem(CtrFont12Blob* blob, const uint8_t* data, size_t size, bool copy_data);

/** Load and validate an FNT12 binary file from disk/RomFS/SDMC. */
bool ctr_font12_blob_load_file(CtrFont12Blob* blob, const char* path);

/** Release any buffer owned by blob and reset fields to zero. */
void ctr_font12_blob_free(CtrFont12Blob* blob);

/** Binary-search a glyph entry by Unicode code point (O(log N)), or NULL if missing. */
const CtrFont12Entry* ctr_font12_blob_find(const CtrFont12Blob* blob, uint32_t codepoint);

/** Return true if codepoint exists in blob (compatible with i18n glyph-probe callbacks). */
bool ctr_font12_blob_has_glyph(const CtrFont12Blob* blob, uint32_t codepoint);

/** Return pointer to the 12 uint16_t bitmap rows for a validated entry, or NULL if out of bounds. */
const uint16_t* ctr_font12_blob_glyph_rows(const CtrFont12Blob* blob, const CtrFont12Entry* entry);

/** Decode one UTF-8 code point and advance *p; returns 0 at NUL, 0xFFFD on malformed sequence. */
uint32_t ctr_font12_next_utf8(const char** p);

/**
 * Measure wrapped UTF-8 text without rendering.
 * @param blob        Loaded FNT12 font blob.
 * @param utf8        UTF-8 text string.
 * @param max_width   Maximum line width in pixels (<= 0 disables wrapping).
 * @param line_height Vertical advance per line in pixels (<= 0 defaults to 15).
 * @param out_width   Optional output: widest rendered line in pixels.
 * @param out_lines   Optional output: total line count.
 * @return Total height in pixels (lines * line_height).
 */
int ctr_font12_measure_text(const CtrFont12Blob* blob,
                            const char* utf8,
                            int max_width,
                            int line_height,
                            int* out_width,
                            int* out_lines);

/** Initialize dynamic atlas cache, fill slot 0 solid white, and prewarm printable ASCII (0x20..0x7E). */
void ctr_font12_atlas_init(CtrFont12Atlas* atlas, uint8_t* a4_pixels, const CtrFont12Blob* blob);

/** Advance frame counter (slots touched in the current frame are never evicted mid-frame). */
void ctr_font12_atlas_next_frame(CtrFont12Atlas* atlas);

/**
 * Lookup or dynamically upload codepoint into the 512-slot A4 atlas.
 * Falls back to '?' if missing from the font blob, or fallback_slot if atlas is saturated.
 *
 * @param out_advance Optional output: horizontal advance in pixels.
 * @param out_dirty   Optional output: set to true when atlas pixel buffer was modified.
 * @return Atlas slot index (1..511), or 0 if uninitialized.
 */
uint16_t ctr_font12_atlas_acquire(CtrFont12Atlas* atlas,
                                  uint32_t codepoint,
                                  bool pin,
                                  uint8_t* out_advance,
                                  bool* out_dirty);

#ifdef __cplusplus
}
#endif

#endif /* CTR_FONT12_FORMAT_H */
