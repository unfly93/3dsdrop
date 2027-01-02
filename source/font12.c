#include "font12.h"
#include "atlas_morton.h"
#include "ui_vshader_shbin.h"
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DISPLAY_TRANSFER_FLAGS \
    (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
     GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
     GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

#define UI_CMDBUF_SIZE         0x10000u  /* 64 KiB command buffer */
#define UI_MAX_QUADS_SCREEN    1024u
#define UI_MAX_QUADS_TOTAL     (UI_MAX_QUADS_SCREEN * 2u)
#define ATLAS_HASH_SIZE        1024u
#define ATLAS_HASH_MASK        (ATLAS_HASH_SIZE - 1u)
#define HASH_EMPTY             0x0000u
#define HASH_TOMBSTONE         0xFFFFu

typedef struct __attribute__((packed)) { char magic[8]; u32 glyphCount; u32 reserved; } fnt12_header_t;
typedef struct __attribute__((packed)) { u32 codepoint; u32 dataOffset; u8 advance; u8 pad[3]; } fnt12_entry_t;

typedef struct {
    float x, y;
    float u, v;
    u8 r, g, b, a;
} ui_vtx_t;

typedef struct {
    u32 codepoint;
    u32 lastFrame;
    u8  advance;
    u8  used;
    u8  pinned;
} atlas_slot_t;

/* Font binary state */
static u8* s_blob = NULL;
static u32 s_count = 0;
static const fnt12_entry_t* s_entries = NULL;
static const u16* s_bitmaps = NULL;

/* GPU / citro3d state */
static bool s_gpuReady = false;
static C3D_RenderTarget* s_topTarget = NULL;
static C3D_RenderTarget* s_botTarget = NULL;
static DVLB_s* s_dvlb = NULL;
static shaderProgram_s s_program;
static int s_uLocProj = -1;
static C3D_Mtx s_projTop;
static C3D_Mtx s_projBot;
static C3D_AttrInfo s_attrInfo;
static C3D_BufInfo s_bufInfo;
static C3D_Tex s_atlasTex;
static C3D_Tex s_iconTex;
static ui_vtx_t* s_vbo = NULL;
static u16* s_ibo = NULL;

/* Dynamic glyph atlas cache */
static atlas_slot_t s_slots[ATLAS_SLOTS];
static u16 s_hashSlot[ATLAS_HASH_SIZE];
static u32 s_hashTombstones = 0;
static u32 s_nextFreeSlot = 1;
static u32 s_evictCursor = 1;
static u32 s_frameGen = 1;
static bool s_atlasDirty = false;
static u16 s_fallbackSlot = 0;

/* Optional 48x48 SMDH RGB565 icon slot (zero-deswizzle GPU upload) */
static bool s_iconActive = false;
static bool s_iconDirty = false;
static gfxScreen_t s_iconScreen = GFX_BOTTOM;

/* Per-frame quad batch counters */
static bool s_inFrame = false;
static u32 s_topQuads = 0;
static u32 s_botQuads = 0;

static const fnt12_entry_t* find_glyph(u32 cp) {
    u32 lo = 0, hi = s_count;
    while(lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        if(s_entries[mid].codepoint == cp) return &s_entries[mid];
        if(s_entries[mid].codepoint < cp) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static inline u32 hash_cp(u32 cp) {
    cp ^= cp >> 16;
    cp *= 0x7FEB352Du;
    cp ^= cp >> 15;
    return cp & ATLAS_HASH_MASK;
}

static void atlas_hash_rebuild(void) {
    memset(s_hashSlot, 0, sizeof(s_hashSlot));
    s_hashTombstones = 0;
    for(u32 slot = 1; slot < ATLAS_SLOTS; slot++) {
        if(!s_slots[slot].used) continue;
        u32 h = hash_cp(s_slots[slot].codepoint);
        while(s_hashSlot[h] != HASH_EMPTY) {
            h = (h + 1u) & ATLAS_HASH_MASK;
        }
        s_hashSlot[h] = (u16)slot;
    }
}

static void atlas_hash_insert(u32 cp, u16 slot) {
    if(s_hashTombstones > 256u) atlas_hash_rebuild();
    u32 h = hash_cp(cp);
    u32 firstTomb = ATLAS_HASH_SIZE;
    for(u32 i = 0; i < ATLAS_HASH_SIZE; i++) {
        u16 cur = s_hashSlot[h];
        if(cur == HASH_EMPTY) {
            s_hashSlot[(firstTomb < ATLAS_HASH_SIZE) ? firstTomb : h] = slot;
            if(firstTomb < ATLAS_HASH_SIZE && s_hashTombstones > 0) s_hashTombstones--;
            return;
        }
        if(cur == HASH_TOMBSTONE) {
            if(firstTomb == ATLAS_HASH_SIZE) firstTomb = h;
        } else if(s_slots[cur].codepoint == cp) {
            s_hashSlot[h] = slot;
            return;
        }
        h = (h + 1u) & ATLAS_HASH_MASK;
    }
    atlas_hash_rebuild();
}

static void atlas_hash_remove(u32 cp, u16 slot) {
    u32 h = hash_cp(cp);
    for(u32 i = 0; i < ATLAS_HASH_SIZE; i++) {
        u16 cur = s_hashSlot[h];
        if(cur == HASH_EMPTY) return;
        if(cur == slot) {
            s_hashSlot[h] = HASH_TOMBSTONE;
            s_hashTombstones++;
            return;
        }
        h = (h + 1u) & ATLAS_HASH_MASK;
    }
}

static u16 atlas_lookup_slot(u32 cp) {
    u32 h = hash_cp(cp);
    for(u32 i = 0; i < ATLAS_HASH_SIZE; i++) {
        u16 cur = s_hashSlot[h];
        if(cur == HASH_EMPTY) return 0;
        if(cur != HASH_TOMBSTONE && s_slots[cur].codepoint == cp) {
            s_slots[cur].lastFrame = s_frameGen;
            return cur;
        }
        h = (h + 1u) & ATLAS_HASH_MASK;
    }
    return 0;
}

static u16 atlas_upload_glyph(const fnt12_entry_t* e, bool pin) {
    if(!e || !s_atlasTex.data) return s_fallbackSlot;

    u16 hit = atlas_lookup_slot(e->codepoint);
    if(hit != 0) return hit;

    u32 slot = 0;
    if(s_nextFreeSlot < ATLAS_SLOTS) {
        slot = s_nextFreeSlot++;
    } else {
        /* Evict an unpinned slot not used in the current frame */
        u32 bestSlot = 0;
        u32 bestAge = 0;
        for(u32 i = 0; i < ATLAS_SLOTS - 1u; i++) {
            u32 cand = s_evictCursor++;
            if(s_evictCursor >= ATLAS_SLOTS) s_evictCursor = 1u;
            if(s_slots[cand].pinned) continue;
            if(s_slots[cand].lastFrame == s_frameGen) continue;
            u32 age = s_frameGen - s_slots[cand].lastFrame;
            if(bestSlot == 0 || age > bestAge) {
                bestSlot = cand;
                bestAge = age;
                if(age >= 4u) break;
            }
        }
        if(bestSlot == 0) {
            return s_fallbackSlot;
        }
        slot = bestSlot;
        atlas_hash_remove(s_slots[slot].codepoint, (u16)slot);
    }

    const u16* rows = s_bitmaps + (e->dataOffset / 2u);
    atlas_a4_write_glyph12((u8*)s_atlasTex.data, slot, rows, e->advance);
    s_slots[slot].codepoint = e->codepoint;
    s_slots[slot].lastFrame = s_frameGen;
    s_slots[slot].advance = e->advance;
    s_slots[slot].used = 1;
    s_slots[slot].pinned = pin ? 1 : 0;
    atlas_hash_insert(e->codepoint, (u16)slot);
    s_atlasDirty = true;
    return (u16)slot;
}

static void atlas_reset_and_prewarm(void) {
    memset(s_slots, 0, sizeof(s_slots));
    memset(s_hashSlot, 0, sizeof(s_hashSlot));
    s_hashTombstones = 0;
    s_nextFreeSlot = 1;
    s_evictCursor = 1;
    s_frameGen = 1;
    s_fallbackSlot = 0;

    if(!s_atlasTex.data) return;
    memset(s_atlasTex.data, 0, ATLAS_SIZE_BYTES);

    /* Slot 0: solid opaque white cell for untextured rectangles */
    atlas_a4_fill_slot((u8*)s_atlasTex.data, 0, 0xFFu);
    s_slots[0].used = 1;
    s_slots[0].pinned = 1;

    /* Prewarm printable ASCII 0x20..0x7E */
    for(u32 cp = 0x20u; cp <= 0x7Eu; cp++) {
        const fnt12_entry_t* e = find_glyph(cp);
        if(e) {
            u16 slot = atlas_upload_glyph(e, true);
            if(cp == '?') s_fallbackSlot = slot;
        }
    }
    if(s_fallbackSlot == 0) {
        const fnt12_entry_t* q = find_glyph('?');
        if(q) s_fallbackSlot = atlas_upload_glyph(q, true);
    }
    C3D_TexFlush(&s_atlasTex);
    s_atlasDirty = false;
}

static void ui_bind_pipeline_state(void) {
    C3D_BindProgram(&s_program);
    C3D_SetAttrInfo(&s_attrInfo);
    C3D_SetBufInfo(&s_bufInfo);
    C3D_TexBind(0, &s_atlasTex);

    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                   GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);

    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env0);
    C3D_TexEnvSrc(env0, C3D_RGB, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvSrc(env0, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_TEXTURE0, 0);
    C3D_TexEnvFunc(env0, C3D_Alpha, GPU_MODULATE);

    C3D_TexEnv* env1 = C3D_GetTexEnv(1);
    C3D_TexEnvInit(env1);
}

static void push_quad(gfxScreen_t scr, float x0, float y0, float x1, float y1,
                      float u0, float u1, float vTop, float vBot, u32 col) {
    if(!s_gpuReady || !s_vbo) return;
    u32 baseQuad;
    if(scr == GFX_TOP) {
        if(s_topQuads >= UI_MAX_QUADS_SCREEN) return;
        baseQuad = s_topQuads++;
    } else {
        if(s_botQuads >= UI_MAX_QUADS_SCREEN) return;
        baseQuad = UI_MAX_QUADS_SCREEN + s_botQuads++;
    }

    u8 a = (u8)((col >> 24) & 0xFFu);
    u8 r = (u8)((col >> 16) & 0xFFu);
    u8 g = (u8)((col >> 8) & 0xFFu);
    u8 b = (u8)(col & 0xFFu);

    ui_vtx_t* v = s_vbo + (baseQuad * 4u);
    v[0] = (ui_vtx_t){ x0, y0, u0, vTop, r, g, b, a };
    v[1] = (ui_vtx_t){ x1, y0, u1, vTop, r, g, b, a };
    v[2] = (ui_vtx_t){ x0, y1, u0, vBot, r, g, b, a };
    v[3] = (ui_vtx_t){ x1, y1, u1, vBot, r, g, b, a };
}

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

    if(!C3D_Init(UI_CMDBUF_SIZE)) {
        font12_exit();
        return false;
    }

    s_topTarget = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1);
    s_botTarget = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, -1);
    if(!s_topTarget || !s_botTarget) {
        font12_exit();
        return false;
    }
    C3D_RenderTargetSetOutput(s_topTarget, GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
    C3D_RenderTargetSetOutput(s_botTarget, GFX_BOTTOM, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);

    s_dvlb = DVLB_ParseFile((u32*)ui_vshader_shbin, ui_vshader_shbin_size);
    if(!s_dvlb) {
        font12_exit();
        return false;
    }
    shaderProgramInit(&s_program);
    shaderProgramSetVsh(&s_program, &s_dvlb->DVLE[0]);
    s_uLocProj = shaderInstanceGetUniformLocation(s_program.vertexShader, "projection");

    Mtx_OrthoTilt(&s_projTop, 0.0f, 400.0f, 240.0f, 0.0f, 0.0f, 1.0f, true);
    Mtx_OrthoTilt(&s_projBot, 0.0f, 320.0f, 240.0f, 0.0f, 0.0f, 1.0f, true);

    if(!C3D_TexInit(&s_atlasTex, ATLAS_W, ATLAS_H, GPU_A4)) {
        font12_exit();
        return false;
    }
    C3D_TexSetFilter(&s_atlasTex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_atlasTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);

    if(!C3D_TexInit(&s_iconTex, 64, 64, GPU_RGB565)) {
        font12_exit();
        return false;
    }
    memset(s_iconTex.data, 0, s_iconTex.size);
    C3D_TexSetFilter(&s_iconTex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_iconTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexFlush(&s_iconTex);

    s_vbo = (ui_vtx_t*)linearAlloc((UI_MAX_QUADS_TOTAL + 1u) * 4u * sizeof(ui_vtx_t));
    s_ibo = (u16*)linearAlloc((UI_MAX_QUADS_TOTAL + 1u) * 6u * sizeof(u16));
    if(!s_vbo || !s_ibo) {
        font12_exit();
        return false;
    }
    for(u32 q = 0; q <= UI_MAX_QUADS_TOTAL; q++) {
        u16 base = (u16)(q * 4u);
        u32 idx = q * 6u;
        s_ibo[idx + 0] = base + 0;
        s_ibo[idx + 1] = base + 1;
        s_ibo[idx + 2] = base + 2;
        s_ibo[idx + 3] = base + 2;
        s_ibo[idx + 4] = base + 1;
        s_ibo[idx + 5] = base + 3;
    }
    GSPGPU_FlushDataCache(s_ibo, (UI_MAX_QUADS_TOTAL + 1u) * 6u * sizeof(u16));

    AttrInfo_Init(&s_attrInfo);
    AttrInfo_AddLoader(&s_attrInfo, 0, GPU_FLOAT, 2);         /* v0: pos */
    AttrInfo_AddLoader(&s_attrInfo, 1, GPU_FLOAT, 2);         /* v1: uv  */
    AttrInfo_AddLoader(&s_attrInfo, 2, GPU_UNSIGNED_BYTE, 4); /* v2: rgba */

    BufInfo_Init(&s_bufInfo);
    BufInfo_Add(&s_bufInfo, s_vbo, sizeof(ui_vtx_t), 3, 0x210);

    atlas_reset_and_prewarm();
    s_gpuReady = true;
    return true;
}

void font12_exit(void) {
    s_gpuReady = false;
    s_inFrame = false;
    if(s_vbo) { linearFree(s_vbo); s_vbo = NULL; }
    if(s_ibo) { linearFree(s_ibo); s_ibo = NULL; }
    if(s_iconTex.data) { C3D_TexDelete(&s_iconTex); memset(&s_iconTex, 0, sizeof(s_iconTex)); }
    if(s_atlasTex.data) { C3D_TexDelete(&s_atlasTex); memset(&s_atlasTex, 0, sizeof(s_atlasTex)); }
    if(s_dvlb) {
        shaderProgramFree(&s_program);
        DVLB_Free(s_dvlb);
        s_dvlb = NULL;
    }
    if(s_topTarget) { C3D_RenderTargetDelete(s_topTarget); s_topTarget = NULL; }
    if(s_botTarget) { C3D_RenderTargetDelete(s_botTarget); s_botTarget = NULL; }
    C3D_Fini();

    free(s_blob);
    s_blob = NULL;
    s_count = 0;
    s_entries = NULL;
    s_bitmaps = NULL;
}

bool ui_frame_begin(void) {
    if(!s_gpuReady) return false;
    s_frameGen++;
    if(s_frameGen == 0) s_frameGen = 1;
    s_topQuads = 0;
    s_botQuads = 0;
    s_iconActive = false;
    s_inFrame = true;
    return true;
}

static void ui_draw_icon_quad(void) {
    C3D_TexBind(0, &s_iconTex);
    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env0);
    C3D_TexEnvSrc(env0, C3D_RGB, GPU_TEXTURE0, 0, 0);
    C3D_TexEnvFunc(env0, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvSrc(env0, C3D_Alpha, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_Alpha, GPU_REPLACE);
    C3D_DrawElements(GPU_TRIANGLES, 6, C3D_UNSIGNED_SHORT, s_ibo + (UI_MAX_QUADS_TOTAL * 6u));
    /* Restore atlas texture + TEV */
    C3D_TexBind(0, &s_atlasTex);
    C3D_TexEnvInit(env0);
    C3D_TexEnvSrc(env0, C3D_RGB, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvSrc(env0, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_TEXTURE0, 0);
    C3D_TexEnvFunc(env0, C3D_Alpha, GPU_MODULATE);
}

void ui_frame_end(void) {
    if(!s_gpuReady || !s_inFrame) return;
    s_inFrame = false;

    if(s_topQuads == 0 && s_botQuads == 0 && !s_iconActive) return;

    if(s_atlasDirty) {
        C3D_TexFlush(&s_atlasTex);
        s_atlasDirty = false;
    }
    if(s_iconDirty) {
        C3D_TexFlush(&s_iconTex);
        s_iconDirty = false;
    }
    if(s_topQuads > 0) {
        GSPGPU_FlushDataCache(s_vbo, s_topQuads * 4u * sizeof(ui_vtx_t));
    }
    if(s_botQuads > 0) {
        GSPGPU_FlushDataCache(s_vbo + (UI_MAX_QUADS_SCREEN * 4u), s_botQuads * 4u * sizeof(ui_vtx_t));
    }
    if(s_iconActive) {
        GSPGPU_FlushDataCache(s_vbo + (UI_MAX_QUADS_TOTAL * 4u), 4u * sizeof(ui_vtx_t));
    }

    if(!C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) return;
    ui_bind_pipeline_state();

    if(s_topQuads > 0 || (s_iconActive && s_iconScreen == GFX_TOP)) {
        C3D_RenderTargetClear(s_topTarget, C3D_CLEAR_COLOR, 0x10141CFFu, 0);
        C3D_FrameDrawOn(s_topTarget);
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, s_uLocProj, &s_projTop);
        if(s_topQuads > 0) {
            C3D_DrawElements(GPU_TRIANGLES, (int)(s_topQuads * 6u), C3D_UNSIGNED_SHORT, s_ibo);
        }
        if(s_iconActive && s_iconScreen == GFX_TOP) {
            ui_draw_icon_quad();
        }
    }

    if(s_botQuads > 0 || (s_iconActive && s_iconScreen == GFX_BOTTOM)) {
        C3D_RenderTargetClear(s_botTarget, C3D_CLEAR_COLOR, 0x141822FFu, 0);
        C3D_FrameDrawOn(s_botTarget);
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, s_uLocProj, &s_projBot);
        if(s_botQuads > 0) {
            C3D_DrawElements(GPU_TRIANGLES, (int)(s_botQuads * 6u), C3D_UNSIGNED_SHORT,
                             s_ibo + (UI_MAX_QUADS_SCREEN * 6u));
        }
        if(s_iconActive && s_iconScreen == GFX_BOTTOM) {
            ui_draw_icon_quad();
        }
    }

    C3D_FrameEnd(0);
}

void fb_draw_smdh_icon(gfxScreen_t scr, int x, int y, const u8* icon48_rgb565) {
    if(!s_gpuReady || !s_iconTex.data || !s_vbo || !icon48_rgb565) return;
    /* 48x48 SMDH icon is 6x6 8x8 Morton RGB565 tiles (768 bytes per tile-row) */
    u8* dst = (u8*)s_iconTex.data;
    for(int ty = 0; ty < 6; ty++) {
        memcpy(dst + (size_t)ty * 1024u, icon48_rgb565 + (size_t)ty * 768u, 768u);
    }
    s_iconDirty = true;
    s_iconActive = true;
    s_iconScreen = scr;

    const float x0 = (float)x, y0 = (float)y;
    const float x1 = (float)(x + 48), y1 = (float)(y + 48);
    const float u0 = 0.0f, u1 = 48.0f / 64.0f;
    const float vTop = 1.0f, vBot = 1.0f - (48.0f / 64.0f);
    ui_vtx_t* v = s_vbo + (UI_MAX_QUADS_TOTAL * 4u);
    v[0] = (ui_vtx_t){ x0, y0, u0, vTop, 255, 255, 255, 255 };
    v[1] = (ui_vtx_t){ x1, y0, u1, vTop, 255, 255, 255, 255 };
    v[2] = (ui_vtx_t){ x0, y1, u0, vBot, 255, 255, 255, 255 };
    v[3] = (ui_vtx_t){ x1, y1, u1, vBot, 255, 255, 255, 255 };
}

void fb_fill_rect(gfxScreen_t scr, int x, int y, int w, int h, u32 col) {
    if(w <= 0 || h <= 0) return;
    int sw = (scr == GFX_TOP) ? 400 : 320;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > sw ? sw : x + w;
    int y1 = y + h > 240 ? 240 : y + h;
    if(x0 >= x1 || y0 >= y1) return;

    /* Sample inside slot 0 (solid 0xFF cell) */
    const float wu = 4.0f / (float)ATLAS_W;
    const float wv = 1.0f - (4.0f / (float)ATLAS_H);
    push_quad(scr, (float)x0, (float)y0, (float)x1, (float)y1, wu, wu, wv, wv, col);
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
    if((c & 0xF8) == 0xF0 && (s[0] & 0xC0) == 0x80 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *p = (const char*)(s + 3);
        return 0xFFFD;
    }
    *p = (const char*)s;
    return 0xFFFD;
}

int font12_draw_text(gfxScreen_t scr, int x, int y, int maxW, u32 col, const char* utf8) {
    if(!utf8) return y;
    int sw = (scr == GFX_TOP) ? 400 : 320;
    if(x < 0) x = 0;
    if(maxW <= 0 || x + maxW > sw) maxW = sw - x;
    int cx = x, cy = y;
    const char* p = utf8;
    while(*p) {
        u32 cp = next_utf8(&p);
        if(!cp) break;
        if(cp == '\r') continue;
        if(cp == '\n') {
            cx = x;
            cy += 15;
            if(cy + 12 > 240) break;
            continue;
        }

        u16 slot = atlas_lookup_slot(cp);
        int adv = 6;
        if(slot != 0) {
            adv = s_slots[slot].advance;
        } else {
            const fnt12_entry_t* e = find_glyph(cp);
            if(!e) e = find_glyph('?');
            if(e) {
                adv = e->advance;
                slot = atlas_upload_glyph(e, false);
            } else {
                slot = s_fallbackSlot;
            }
        }

        if(cx - x + adv > maxW) {
            cx = x;
            cy += 15;
            if(cy + 12 > 240) break;
        }

        if(cp != 0x20u && slot != 0) {
            float u0, u1, vTop, vBot;
            atlas_slot_uv(slot, (u32)adv, 12u, &u0, &u1, &vTop, &vBot);
            push_quad(scr, (float)cx, (float)cy, (float)(cx + adv), (float)(cy + 12),
                      u0, u1, vTop, vBot, col);
        }
        cx += adv;
    }
    return cy + 15;
}

void fb_draw_topbar_status(void) {
    u8 bat = 0; bool chg = false;
    MCUHWC_GetBatteryLevel(&bat);
    MCURTC_GetChargingState(&chg);
    time_t now = time(NULL); struct tm* tm = localtime(&now);
    char rt[32];
    snprintf(rt, sizeof(rt), "%02d:%02d %u%%%s", tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0, bat, chg ? "+" : "");
    font12_draw_text(GFX_TOP, 334, 6, 64, chg ? RGB8(134, 239, 172) : RGB8(230, 240, 255), rt);
}

void font12_format_eta(u64 remBytes, u64 bytesPerSec, char* out, size_t outSz) {
    if(!out || outSz == 0) return;
    if(bytesPerSec == 0) {
        snprintf(out, outSz, "--:--");
        return;
    }
    if(remBytes == 0) {
        snprintf(out, outSz, "00:00");
        return;
    }
    u64 sec = (remBytes + bytesPerSec - 1ULL) / bytesPerSec;
    if(sec > 359999ULL) sec = 359999ULL;
    unsigned h = (unsigned)(sec / 3600ULL);
    unsigned m = (unsigned)((sec % 3600ULL) / 60ULL);
    unsigned s = (unsigned)(sec % 60ULL);
    if(h > 0) snprintf(out, outSz, "%u:%02u:%02u", h, m, s);
    else snprintf(out, outSz, "%02u:%02u", m, s);
}
