#include "ctr_font12_format.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void test_morton_bijection(void) {
    uint8_t seen[64] = {0};
    for (uint32_t y = 0; y < 8; y++) {
        for (uint32_t x = 0; x < 8; x++) {
            uint32_t m = ctr_font12_morton8(x, y);
            assert(m < 64u);
            assert(seen[m] == 0u);
            seen[m] = 1u;
            /* Bit 0 must equal x & 1 so even/odd X share one A4 byte */
            assert((m & 1u) == (x & 1u));
        }
    }
    /* Known PICA200 Z-order coordinates */
    assert(ctr_font12_morton8(0, 0) == 0u);
    assert(ctr_font12_morton8(1, 0) == 1u);
    assert(ctr_font12_morton8(0, 1) == 2u);
    assert(ctr_font12_morton8(1, 1) == 3u);
    assert(ctr_font12_morton8(2, 0) == 4u);
    assert(ctr_font12_morton8(7, 7) == 63u);
}

static void test_a4_nibbles_and_glyph12(void) {
    uint8_t* atlas = (uint8_t*)calloc(1, CTR_FONT12_ATLAS_SIZE_BYTES);
    assert(atlas != NULL);

    /* Slot 0 solid white */
    ctr_font12_a4_fill_slot(atlas, 0, 0xFFu);
    for (uint32_t y = 0; y < 16; y++) {
        for (uint32_t x = 0; x < 16; x++) {
            assert(ctr_font12_a4_get_pixel(atlas, x, y) == 0x0Fu);
        }
    }
    /* Neighbor slot 1 must remain zero */
    assert(ctr_font12_a4_get_pixel(atlas, 16, 0) == 0x00u);

    /* Asymmetric 12x12 glyph pattern to detect X/Y flips and nibble swaps */
    uint16_t glyph[12] = {
        0x8000u, /* (0,0) top-left only */
        0x4000u, /* (1,1) */
        0x0010u, /* (11,2) right edge */
        0x0000u,
        0xF0F0u, /* row 4: x=0..3, 8..11 */
        0x0F00u, /* row 5: x=4..7 */
        0x0000u,
        0x0000u,
        0x8010u, /* row 8 (second 8x8 tile row): x=0 and x=11 */
        0x0000u,
        0x0000u,
        0x0010u  /* (11,11) bottom-right */
    };

    const uint32_t slot = 35u; /* col=3, row=1 */
    ctr_font12_a4_write_glyph12(atlas, slot, glyph, 12u);

    uint32_t bx = (slot % CTR_FONT12_ATLAS_COLS) * CTR_FONT12_ATLAS_CELL;
    uint32_t by = (slot / CTR_FONT12_ATLAS_COLS) * CTR_FONT12_ATLAS_CELL;
    for (uint32_t ry = 0; ry < 16; ry++) {
        for (uint32_t rx = 0; rx < 16; rx++) {
            uint8_t expected = 0u;
            if (ry < 12 && rx < 12 && (glyph[ry] & (uint16_t)(1u << (15u - rx)))) {
                expected = 0x0Fu;
            }
            uint8_t got = ctr_font12_a4_get_pixel(atlas, bx + rx, by + ry);
            assert(got == expected);
        }
    }

    /* Verify even/odd nibble packing directly at (bx+0, by+0) and (bx+1, by+0) */
    uint32_t bidx = ctr_font12_a4_byte_index(bx, by);
    assert(atlas[bidx] == 0x0Fu); /* x=0 set (low nibble), x=1 clear (high nibble) */

    /* Slot 0 must remain untouched */
    assert(ctr_font12_a4_get_pixel(atlas, 4, 4) == 0x0Fu);

    free(atlas);
}

static void test_uv_orientation(void) {
    float u0, u1, vTop, vBot;
    ctr_font12_atlas_slot_uv(0, 12, 12, &u0, &u1, &vTop, &vBot);
    assert(fabsf(u0 - 0.0f) < 1e-6f);
    assert(fabsf(u1 - (12.0f / 512.0f)) < 1e-6f);
    /* Top of texture (ay=0) must be v=1.0, bottom of glyph must be smaller v */
    assert(fabsf(vTop - 1.0f) < 1e-6f);
    assert(vTop > vBot);
    assert(fabsf(vBot - (1.0f - 12.0f / 256.0f)) < 1e-6f);

    /* Last row, last col */
    ctr_font12_atlas_slot_uv(CTR_FONT12_ATLAS_SLOTS - 1u, 6, 12, &u0, &u1, &vTop, &vBot);
    assert(u0 >= 0.0f && u1 <= 1.0f && u1 > u0);
    assert(vBot >= 0.0f && vTop <= 1.0f && vTop > vBot);
}

int main(void) {
    test_morton_bijection();
    test_a4_nibbles_and_glyph12();
    test_uv_orientation();
    printf("[test_gpu_atlas] OK: Morton bijection, GPU_A4 nibbles, 12x12 glyph upload, and PICA200 UV orientation passed.\n");
    return 0;
}
