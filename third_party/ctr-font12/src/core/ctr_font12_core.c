/*
 * ctr-font12 -- Pure ISO C11 core: FNT12 parser, UTF-8 decoder, text measurement & LRU atlas cache
 * Copyright (c) 2026 unfly93
 * SPDX-License-Identifier: MIT
 */

#include "ctr_font12_format.h"

#include <stdio.h>
#include <stdlib.h>

_Static_assert(sizeof(CtrFont12Header) == 16u, "CtrFont12Header must be 16 bytes");
_Static_assert(sizeof(CtrFont12Entry) == 12u, "CtrFont12Entry must be 12 bytes");

#define HASH_MASK      (CTR_FONT12_ATLAS_HASH_SIZE - 1u)
#define HASH_EMPTY     0x0000u
#define HASH_TOMBSTONE 0xFFFFu

static bool validate_and_bind_blob(CtrFont12Blob* blob,
                                   const uint8_t* raw,
                                   size_t raw_size,
                                   uint8_t* owned_buf) {
    if (!blob || !raw || raw_size < sizeof(CtrFont12Header)) {
        return false;
    }

    CtrFont12Header hdr;
    memcpy(&hdr, raw, sizeof(hdr));
    if (memcmp(hdr.magic, "FNT12", 5u) != 0) {
        return false;
    }

    uint32_t count = hdr.glyph_count;
    if (count > 0x01000000u) {
        return false;
    }

    size_t entries_bytes = (size_t)count * sizeof(CtrFont12Entry);
    size_t data_start = sizeof(CtrFont12Header) + entries_bytes;
    if (data_start < sizeof(CtrFont12Header) || data_start > raw_size) {
        return false;
    }

    size_t bitmap_bytes = raw_size - data_start;
    const CtrFont12Entry* entries = (const CtrFont12Entry*)(raw + sizeof(CtrFont12Header));

    /* Verify sorted order and bitmap bounds for every entry so runtime lookup is always safe */
    for (uint32_t i = 0u; i < count; i++) {
        if (i > 0u && entries[i].codepoint <= entries[i - 1u].codepoint) {
            return false;
        }
        uint32_t off = entries[i].data_offset;
        if ((off & 1u) != 0u || (size_t)off > bitmap_bytes ||
            bitmap_bytes - (size_t)off < CTR_FONT12_GLYPH_BYTES) {
            return false;
        }
    }

    blob->owned_buf    = owned_buf;
    blob->raw          = raw;
    blob->raw_size     = raw_size;
    blob->glyph_count  = count;
    blob->entries      = entries;
    blob->bitmaps      = (const uint16_t*)(raw + data_start);
    blob->bitmap_bytes = bitmap_bytes;
    return true;
}

bool ctr_font12_blob_load_mem(CtrFont12Blob* blob,
                              const uint8_t* data,
                              size_t size,
                              bool copy_data) {
    if (!blob) return false;
    memset(blob, 0, sizeof(*blob));
    if (!data || size < sizeof(CtrFont12Header)) return false;

    uint8_t* owned = NULL;
    const uint8_t* view = data;
    if (copy_data) {
        owned = (uint8_t*)malloc(size);
        if (!owned) return false;
        memcpy(owned, data, size);
        view = owned;
    }

    if (!validate_and_bind_blob(blob, view, size, owned)) {
        free(owned);
        memset(blob, 0, sizeof(*blob));
        return false;
    }
    return true;
}

bool ctr_font12_blob_load_file(CtrFont12Blob* blob, const char* path) {
    if (!blob) return false;
    memset(blob, 0, sizeof(*blob));
    if (!path || !path[0]) return false;

    FILE* fp = fopen(path, "rb");
    if (!fp) return false;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long sz = ftell(fp);
    if (sz < (long)sizeof(CtrFont12Header) || sz > 32L * 1024L * 1024L) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }

    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) {
        fclose(fp);
        return false;
    }
    if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return false;
    }
    fclose(fp);

    if (!validate_and_bind_blob(blob, buf, (size_t)sz, buf)) {
        free(buf);
        memset(blob, 0, sizeof(*blob));
        return false;
    }
    return true;
}

void ctr_font12_blob_free(CtrFont12Blob* blob) {
    if (!blob) return;
    free(blob->owned_buf);
    memset(blob, 0, sizeof(*blob));
}

const CtrFont12Entry* ctr_font12_blob_find(const CtrFont12Blob* blob, uint32_t codepoint) {
    if (!blob || !blob->entries || blob->glyph_count == 0u) return NULL;
    uint32_t lo = 0u;
    uint32_t hi = blob->glyph_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t cp = blob->entries[mid].codepoint;
        if (cp == codepoint) return &blob->entries[mid];
        if (cp < codepoint) lo = mid + 1u;
        else hi = mid;
    }
    return NULL;
}

bool ctr_font12_blob_has_glyph(const CtrFont12Blob* blob, uint32_t codepoint) {
    return ctr_font12_blob_find(blob, codepoint) != NULL;
}

const uint16_t* ctr_font12_blob_glyph_rows(const CtrFont12Blob* blob,
                                           const CtrFont12Entry* entry) {
    if (!blob || !blob->bitmaps || !entry) return NULL;
    if ((entry->data_offset & 1u) != 0u) return NULL;
    if ((size_t)entry->data_offset > blob->bitmap_bytes ||
        blob->bitmap_bytes - (size_t)entry->data_offset < CTR_FONT12_GLYPH_BYTES) {
        return NULL;
    }
    return blob->bitmaps + (entry->data_offset / 2u);
}

uint32_t ctr_font12_next_utf8(const char** p) {
    if (!p || !*p) return 0u;
    const uint8_t* s = (const uint8_t*)(*p);
    if (!*s) return 0u;

    uint32_t c = *s++;
    if (c < 0x80u) {
        *p = (const char*)s;
        return c;
    }
    if ((c & 0xE0u) == 0xC0u) {
        if ((s[0] & 0xC0u) == 0x80u) {
            uint32_t cp = ((c & 0x1Fu) << 6) | (s[0] & 0x3Fu);
            *p = (const char*)(s + 1);
            return (cp >= 0x80u) ? cp : 0xFFFDu;
        }
        *p = (const char*)s;
        return 0xFFFDu;
    }
    if ((c & 0xF0u) == 0xE0u) {
        if ((s[0] & 0xC0u) == 0x80u && (s[1] & 0xC0u) == 0x80u) {
            uint32_t cp = ((c & 0x0Fu) << 12) | ((s[0] & 0x3Fu) << 6) | (s[1] & 0x3Fu);
            *p = (const char*)(s + 2);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0xFFFDu;
            return cp;
        }
        *p = (const char*)s;
        return 0xFFFDu;
    }
    if ((c & 0xF8u) == 0xF0u) {
        if ((s[0] & 0xC0u) == 0x80u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
            uint32_t cp = ((c & 0x07u) << 18) | ((s[0] & 0x3Fu) << 12) |
                          ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
            *p = (const char*)(s + 3);
            if (cp < 0x10000u || cp > 0x10FFFFu) return 0xFFFDu;
            return cp;
        }
        *p = (const char*)s;
        return 0xFFFDu;
    }

    *p = (const char*)s;
    return 0xFFFDu;
}

int ctr_font12_measure_text(const CtrFont12Blob* blob,
                            const char* utf8,
                            int max_width,
                            int line_height,
                            int* out_width,
                            int* out_lines) {
    if (line_height <= 0) line_height = 15;
    if (!utf8 || !utf8[0]) {
        if (out_width) *out_width = 0;
        if (out_lines) *out_lines = 0;
        return 0;
    }

    int cur_w = 0;
    int max_w = 0;
    int lines = 1;
    const char* p = utf8;

    while (*p) {
        uint32_t cp = ctr_font12_next_utf8(&p);
        if (cp == 0u) break;
        if (cp == '\r') continue;
        if (cp == '\n') {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0;
            lines++;
            continue;
        }

        int adv = 6;
        const CtrFont12Entry* e = ctr_font12_blob_find(blob, cp);
        if (!e) e = ctr_font12_blob_find(blob, '?');
        if (e) adv = (int)e->advance;

        if (max_width > 0 && cur_w > 0 && cur_w + adv > max_width) {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0;
            lines++;
        }
        cur_w += adv;
    }

    if (cur_w > max_w) max_w = cur_w;
    if (out_width) *out_width = max_w;
    if (out_lines) *out_lines = lines;
    return lines * line_height;
}

/* ---- Dynamic 512-Slot Atlas Hash + LRU Cache ---- */

static inline uint32_t hash_cp(uint32_t cp) {
    cp ^= cp >> 16;
    cp *= 0x7FEB352Du;
    cp ^= cp >> 15;
    return cp & HASH_MASK;
}

static void atlas_hash_rebuild(CtrFont12Atlas* atlas) {
    memset(atlas->hash_slot, 0, sizeof(atlas->hash_slot));
    atlas->hash_tombstones = 0u;
    for (uint32_t slot = 1u; slot < CTR_FONT12_ATLAS_SLOTS; slot++) {
        if (!atlas->slots[slot].used) continue;
        uint32_t h = hash_cp(atlas->slots[slot].codepoint);
        while (atlas->hash_slot[h] != HASH_EMPTY) {
            h = (h + 1u) & HASH_MASK;
        }
        atlas->hash_slot[h] = (uint16_t)slot;
    }
}

static void atlas_hash_insert(CtrFont12Atlas* atlas, uint32_t cp, uint16_t slot) {
    if (atlas->hash_tombstones > 256u) {
        atlas_hash_rebuild(atlas);
    }
    uint32_t h = hash_cp(cp);
    uint32_t first_tomb = CTR_FONT12_ATLAS_HASH_SIZE;
    for (uint32_t i = 0u; i < CTR_FONT12_ATLAS_HASH_SIZE; i++) {
        uint16_t cur = atlas->hash_slot[h];
        if (cur == HASH_EMPTY) {
            uint32_t dst = (first_tomb < CTR_FONT12_ATLAS_HASH_SIZE) ? first_tomb : h;
            atlas->hash_slot[dst] = slot;
            if (first_tomb < CTR_FONT12_ATLAS_HASH_SIZE && atlas->hash_tombstones > 0u) {
                atlas->hash_tombstones--;
            }
            return;
        }
        if (cur == HASH_TOMBSTONE) {
            if (first_tomb == CTR_FONT12_ATLAS_HASH_SIZE) first_tomb = h;
        } else if (atlas->slots[cur].codepoint == cp) {
            atlas->hash_slot[h] = slot;
            return;
        }
        h = (h + 1u) & HASH_MASK;
    }
    atlas_hash_rebuild(atlas);
}

static void atlas_hash_remove(CtrFont12Atlas* atlas, uint32_t cp, uint16_t slot) {
    uint32_t h = hash_cp(cp);
    for (uint32_t i = 0u; i < CTR_FONT12_ATLAS_HASH_SIZE; i++) {
        uint16_t cur = atlas->hash_slot[h];
        if (cur == HASH_EMPTY) return;
        if (cur == slot) {
            atlas->hash_slot[h] = HASH_TOMBSTONE;
            atlas->hash_tombstones++;
            return;
        }
        h = (h + 1u) & HASH_MASK;
    }
}

static uint16_t atlas_lookup_slot(CtrFont12Atlas* atlas, uint32_t cp) {
    uint32_t h = hash_cp(cp);
    for (uint32_t i = 0u; i < CTR_FONT12_ATLAS_HASH_SIZE; i++) {
        uint16_t cur = atlas->hash_slot[h];
        if (cur == HASH_EMPTY) return 0u;
        if (cur != HASH_TOMBSTONE && atlas->slots[cur].codepoint == cp) {
            atlas->slots[cur].last_frame = atlas->frame_gen;
            return cur;
        }
        h = (h + 1u) & HASH_MASK;
    }
    return 0u;
}

static uint16_t atlas_upload_entry(CtrFont12Atlas* atlas,
                                   const CtrFont12Entry* e,
                                   bool pin,
                                   bool* out_dirty) {
    if (!atlas || !atlas->pixels || !e) {
        return atlas ? atlas->fallback_slot : 0u;
    }

    uint16_t hit = atlas_lookup_slot(atlas, e->codepoint);
    if (hit != 0u) return hit;

    uint32_t slot = 0u;
    if (atlas->next_free_slot < CTR_FONT12_ATLAS_SLOTS) {
        slot = atlas->next_free_slot++;
    } else {
        /* Evict an unpinned slot not used in the current frame */
        uint32_t best_slot = 0u;
        uint32_t best_age = 0u;
        for (uint32_t i = 0u; i < CTR_FONT12_ATLAS_SLOTS - 1u; i++) {
            uint32_t cand = atlas->evict_cursor++;
            if (atlas->evict_cursor >= CTR_FONT12_ATLAS_SLOTS) {
                atlas->evict_cursor = 1u;
            }
            if (atlas->slots[cand].pinned) continue;
            if (atlas->slots[cand].last_frame == atlas->frame_gen) continue;
            uint32_t age = atlas->frame_gen - atlas->slots[cand].last_frame;
            if (best_slot == 0u || age > best_age) {
                best_slot = cand;
                best_age = age;
                if (age >= 4u) break;
            }
        }
        if (best_slot == 0u) {
            return atlas->fallback_slot;
        }
        slot = best_slot;
        atlas_hash_remove(atlas, atlas->slots[slot].codepoint, (uint16_t)slot);
    }

    const uint16_t* rows = ctr_font12_blob_glyph_rows(atlas->blob, e);
    if (!rows) {
        return atlas->fallback_slot;
    }

    ctr_font12_a4_write_glyph12(atlas->pixels, slot, rows, e->advance);
    atlas->slots[slot].codepoint  = e->codepoint;
    atlas->slots[slot].last_frame = atlas->frame_gen;
    atlas->slots[slot].advance    = e->advance;
    atlas->slots[slot].used       = 1u;
    atlas->slots[slot].pinned     = pin ? 1u : 0u;
    atlas_hash_insert(atlas, e->codepoint, (uint16_t)slot);
    if (out_dirty) *out_dirty = true;
    return (uint16_t)slot;
}

void ctr_font12_atlas_init(CtrFont12Atlas* atlas,
                           uint8_t* a4_pixels,
                           const CtrFont12Blob* blob) {
    if (!atlas) return;
    memset(atlas, 0, sizeof(*atlas));
    atlas->blob           = blob;
    atlas->pixels         = a4_pixels;
    atlas->next_free_slot = 1u;
    atlas->evict_cursor   = 1u;
    atlas->frame_gen      = 1u;

    if (!a4_pixels) return;
    memset(a4_pixels, 0, CTR_FONT12_ATLAS_SIZE_BYTES);

    /* Slot 0: solid opaque white cell (0xFF) for untextured rectangles */
    ctr_font12_a4_fill_slot(a4_pixels, 0u, 0xFFu);
    atlas->slots[0].used   = 1u;
    atlas->slots[0].pinned = 1u;

    if (!blob) return;

    /* Prewarm printable ASCII 0x20..0x7E as pinned slots */
    for (uint32_t cp = 0x20u; cp <= 0x7Eu; cp++) {
        const CtrFont12Entry* e = ctr_font12_blob_find(blob, cp);
        if (e) {
            uint16_t slot = atlas_upload_entry(atlas, e, true, NULL);
            if (cp == '?') atlas->fallback_slot = slot;
        }
    }
    if (atlas->fallback_slot == 0u) {
        const CtrFont12Entry* q = ctr_font12_blob_find(blob, '?');
        if (q) atlas->fallback_slot = atlas_upload_entry(atlas, q, true, NULL);
    }
}

void ctr_font12_atlas_next_frame(CtrFont12Atlas* atlas) {
    if (!atlas) return;
    atlas->frame_gen++;
    if (atlas->frame_gen == 0u) atlas->frame_gen = 1u;
}

uint16_t ctr_font12_atlas_acquire(CtrFont12Atlas* atlas,
                                  uint32_t codepoint,
                                  bool pin,
                                  uint8_t* out_advance,
                                  bool* out_dirty) {
    if (!atlas || !atlas->blob) {
        if (out_advance) *out_advance = 6u;
        return 0u;
    }

    uint16_t slot = atlas_lookup_slot(atlas, codepoint);
    if (slot != 0u) {
        if (out_advance) *out_advance = atlas->slots[slot].advance;
        return slot;
    }

    const CtrFont12Entry* e = ctr_font12_blob_find(atlas->blob, codepoint);
    if (!e) e = ctr_font12_blob_find(atlas->blob, '?');
    if (e) {
        if (out_advance) *out_advance = e->advance;
        return atlas_upload_entry(atlas, e, pin, out_dirty);
    }

    if (out_advance) *out_advance = 6u;
    return atlas->fallback_slot;
}
