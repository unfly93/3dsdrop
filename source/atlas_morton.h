#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

/*
 * PICA200 512x256 GPU_A4 dynamic glyph atlas layout:
 * - Total size: 512 * 256 / 2 = 65,536 bytes (64 KiB)
 * - Cell size:  16x16 px (aligned to 2x2 PICA200 8x8 Morton tiles = 128 bytes/cell)
 * - Slot grid:  32 columns x 16 rows = 512 slots
 *   - Slot 0:   reserved solid opaque white cell (0xFF) for untextured rectangles
 *   - Slots 1..511: 511 dynamic 12x12 glyph slots (with 4px transparent right/bottom guard)
 */
#define ATLAS_W           512u
#define ATLAS_H           256u
#define ATLAS_CELL        16u
#define ATLAS_COLS        (ATLAS_W / ATLAS_CELL)
#define ATLAS_ROWS        (ATLAS_H / ATLAS_CELL)
#define ATLAS_SLOTS       (ATLAS_COLS * ATLAS_ROWS)
#define ATLAS_TILES_X     (ATLAS_W / 8u)
#define ATLAS_SIZE_BYTES  ((ATLAS_W * ATLAS_H) / 2u)

static inline uint32_t atlas_morton8(uint32_t x, uint32_t y) {
    return (x & 1u)
         | ((y & 1u) << 1)
         | ((x & 2u) << 1)
         | ((y & 2u) << 2)
         | ((x & 4u) << 2)
         | ((y & 4u) << 3);
}

static inline uint32_t atlas_a4_byte_index(uint32_t x, uint32_t y) {
    uint32_t tile = (y >> 3) * ATLAS_TILES_X + (x >> 3);
    uint32_t m = atlas_morton8(x & 7u, y & 7u);
    return (tile << 5) + (m >> 1);
}

static inline void atlas_a4_set_pixel(uint8_t* atlas, uint32_t x, uint32_t y, uint8_t alpha4) {
    uint32_t tile = (y >> 3) * ATLAS_TILES_X + (x >> 3);
    uint32_t m = atlas_morton8(x & 7u, y & 7u);
    uint32_t idx = (tile << 5) + (m >> 1);
    uint8_t v = (uint8_t)(alpha4 & 0x0Fu);
    if ((m & 1u) == 0u) {
        atlas[idx] = (uint8_t)((atlas[idx] & 0xF0u) | v);
    } else {
        atlas[idx] = (uint8_t)((atlas[idx] & 0x0Fu) | (uint8_t)(v << 4));
    }
}

static inline uint8_t atlas_a4_get_pixel(const uint8_t* atlas, uint32_t x, uint32_t y) {
    uint32_t tile = (y >> 3) * ATLAS_TILES_X + (x >> 3);
    uint32_t m = atlas_morton8(x & 7u, y & 7u);
    uint32_t idx = (tile << 5) + (m >> 1);
    return ((m & 1u) == 0u) ? (uint8_t)(atlas[idx] & 0x0Fu) : (uint8_t)((atlas[idx] >> 4) & 0x0Fu);
}

static inline void atlas_a4_fill_slot(uint8_t* atlas, uint32_t slot, uint8_t byteFill) {
    uint32_t sc = slot % ATLAS_COLS;
    uint32_t sr = slot / ATLAS_COLS;
    uint32_t tileRow0 = ((sr * 2u) * ATLAS_TILES_X + (sc * 2u)) * 32u;
    uint32_t tileRow1 = ((sr * 2u + 1u) * ATLAS_TILES_X + (sc * 2u)) * 32u;
    memset(atlas + tileRow0, byteFill, 64u);
    memset(atlas + tileRow1, byteFill, 64u);
}

static inline void atlas_a4_write_glyph12(uint8_t* atlas, uint32_t slot, const uint16_t rows[12], uint8_t advance) {
    atlas_a4_fill_slot(atlas, slot, 0x00u);
    uint32_t baseX = (slot % ATLAS_COLS) * ATLAS_CELL;
    uint32_t baseY = (slot / ATLAS_COLS) * ATLAS_CELL;
    uint32_t w = (advance > 12u) ? 12u : (uint32_t)advance;
    for (uint32_t ry = 0u; ry < 12u; ry++) {
        uint16_t m = rows[ry];
        if (!m) continue;
        for (uint32_t rx = 0u; rx < w; rx++) {
            if (m & (uint16_t)(1u << (15u - rx))) {
                atlas_a4_set_pixel(atlas, baseX + rx, baseY + ry, 0x0Fu);
            }
        }
    }
}

/*
 * PICA200 texture V origin:
 * Memory row y = 0 (top of untiled texture) maps to v = 1.0f;
 * Memory row y = ATLAS_H (bottom) maps to v = 0.0f.
 */
static inline void atlas_slot_uv(uint32_t slot, uint32_t w, uint32_t h,
                                 float* u0, float* u1, float* vTop, float* vBot) {
    uint32_t ax = (slot % ATLAS_COLS) * ATLAS_CELL;
    uint32_t ay = (slot / ATLAS_COLS) * ATLAS_CELL;
    *u0   = (float)ax / (float)ATLAS_W;
    *u1   = (float)(ax + w) / (float)ATLAS_W;
    *vTop = 1.0f - (float)ay / (float)ATLAS_H;
    *vBot = 1.0f - (float)(ay + h) / (float)ATLAS_H;
}
