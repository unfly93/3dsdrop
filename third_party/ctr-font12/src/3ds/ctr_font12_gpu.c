/*
 * ctr-font12 -- Nintendo 3DS citro3d PICA200 GPU backend
 * Copyright (c) 2026 unfly93
 * SPDX-License-Identifier: MIT
 */

#include "ctr_font12.h"
#include "ctr_font12_vshader_shbin.h"

#include <citro3d.h>
#include <stdlib.h>
#include <string.h>

#define DISPLAY_TRANSFER_FLAGS \
    (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
     GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
     GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

typedef struct {
    float   x, y;
    float   u, v;
    uint8_t r, g, b, a;
} CtrFont12Vertex;

static CtrFont12Config    s_cfg;
static CtrFont12Blob      s_blob;
static CtrFont12Atlas     s_atlas;
static bool               s_gpu_ready = false;
static bool               s_owns_c3d  = false;
static bool               s_in_frame  = false;
static bool               s_atlas_dirty = false;

static C3D_RenderTarget*  s_top_target = NULL;
static C3D_RenderTarget*  s_bot_target = NULL;
static DVLB_s*            s_dvlb       = NULL;
static shaderProgram_s    s_program;
static int                s_uloc_proj  = -1;
static C3D_Mtx            s_proj_top;
static C3D_Mtx            s_proj_bot;
static C3D_AttrInfo       s_attr_info;
static C3D_BufInfo        s_buf_info;
static C3D_Tex            s_atlas_tex;
static C3D_Tex            s_icon_tex;
static bool               s_icon_active = false;
static bool               s_icon_dirty  = false;
static gfxScreen_t        s_icon_screen = GFX_BOTTOM;

static CtrFont12Vertex*   s_vbo = NULL;
static uint16_t*          s_ibo = NULL;
static uint32_t           s_max_quads_screen = 0u;
static uint32_t           s_top_quads = 0u;
static uint32_t           s_bot_quads = 0u;

void ctr_font12_config_default(CtrFont12Config* cfg) {
    if (!cfg) return;
    cfg->cmdbuf_size          = 0x10000u;
    cfg->max_quads_per_screen = 1024u;
    cfg->top_clear_rgba       = 0x10141CFFu;
    cfg->bot_clear_rgba       = 0x141822FFu;
    cfg->line_height          = 15;
    cfg->init_c3d             = true;
}

static void bind_pipeline_state(void) {
    C3D_BindProgram(&s_program);
    C3D_SetAttrInfo(&s_attr_info);
    C3D_SetBufInfo(&s_buf_info);
    C3D_TexBind(0, &s_atlas_tex);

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

static void push_quad(gfxScreen_t scr,
                      float x0, float y0, float x1, float y1,
                      float u0, float u1, float v_top, float v_bot,
                      uint32_t col) {
    if (!s_gpu_ready || !s_vbo) return;

    uint32_t base_quad;
    if (scr == GFX_TOP) {
        if (s_top_quads >= s_max_quads_screen) return;
        base_quad = s_top_quads++;
    } else {
        if (s_bot_quads >= s_max_quads_screen) return;
        base_quad = s_max_quads_screen + s_bot_quads++;
    }

    uint8_t a = (uint8_t)((col >> 24) & 0xFFu);
    uint8_t r = (uint8_t)((col >> 16) & 0xFFu);
    uint8_t g = (uint8_t)((col >> 8) & 0xFFu);
    uint8_t b = (uint8_t)(col & 0xFFu);

    CtrFont12Vertex* v = s_vbo + (base_quad * 4u);
    v[0] = (CtrFont12Vertex){ x0, y0, u0, v_top, r, g, b, a };
    v[1] = (CtrFont12Vertex){ x1, y0, u1, v_top, r, g, b, a };
    v[2] = (CtrFont12Vertex){ x0, y1, u0, v_bot, r, g, b, a };
    v[3] = (CtrFont12Vertex){ x1, y1, u1, v_bot, r, g, b, a };
}

static bool init_gpu_with_loaded_blob(const CtrFont12Config* user_cfg) {
    ctr_font12_config_default(&s_cfg);
    if (user_cfg) {
        if (user_cfg->cmdbuf_size > 0u)          s_cfg.cmdbuf_size = user_cfg->cmdbuf_size;
        if (user_cfg->max_quads_per_screen > 0u) s_cfg.max_quads_per_screen = user_cfg->max_quads_per_screen;
        if (user_cfg->top_clear_rgba != 0u)      s_cfg.top_clear_rgba = user_cfg->top_clear_rgba;
        if (user_cfg->bot_clear_rgba != 0u)      s_cfg.bot_clear_rgba = user_cfg->bot_clear_rgba;
        if (user_cfg->line_height > 0)           s_cfg.line_height = user_cfg->line_height;
        s_cfg.init_c3d = user_cfg->init_c3d;
    }

    /* Cap quad count so 16-bit vertex indices ((quads * 2 + 1) * 4) never overflow uint16_t */
    if (s_cfg.max_quads_per_screen > 8189u) {
        s_cfg.max_quads_per_screen = 8189u;
    }
    s_max_quads_screen = s_cfg.max_quads_per_screen;
    uint32_t max_quads_total = s_max_quads_screen * 2u;

    if (s_cfg.init_c3d) {
        if (!C3D_Init(s_cfg.cmdbuf_size)) {
            ctr_font12_exit();
            return false;
        }
        s_owns_c3d = true;
    }

    s_top_target = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, -1);
    s_bot_target = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, -1);
    if (!s_top_target || !s_bot_target) {
        ctr_font12_exit();
        return false;
    }
    C3D_RenderTargetSetOutput(s_top_target, GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
    C3D_RenderTargetSetOutput(s_bot_target, GFX_BOTTOM, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);

    s_dvlb = DVLB_ParseFile((u32*)(uintptr_t)ctr_font12_vshader_shbin,
                            ctr_font12_vshader_shbin_size);
    if (!s_dvlb) {
        ctr_font12_exit();
        return false;
    }
    shaderProgramInit(&s_program);
    shaderProgramSetVsh(&s_program, &s_dvlb->DVLE[0]);
    s_uloc_proj = shaderInstanceGetUniformLocation(s_program.vertexShader, "projection");

    Mtx_OrthoTilt(&s_proj_top, 0.0f, 400.0f, 240.0f, 0.0f, 0.0f, 1.0f, true);
    Mtx_OrthoTilt(&s_proj_bot, 0.0f, 320.0f, 240.0f, 0.0f, 0.0f, 1.0f, true);

    if (!C3D_TexInit(&s_atlas_tex, CTR_FONT12_ATLAS_W, CTR_FONT12_ATLAS_H, GPU_A4)) {
        ctr_font12_exit();
        return false;
    }
    C3D_TexSetFilter(&s_atlas_tex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_atlas_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);

    s_vbo = (CtrFont12Vertex*)linearAlloc((size_t)(max_quads_total + 1u) * 4u * sizeof(CtrFont12Vertex));
    s_ibo = (uint16_t*)linearAlloc((size_t)(max_quads_total + 1u) * 6u * sizeof(uint16_t));
    if (!s_vbo || !s_ibo) {
        ctr_font12_exit();
        return false;
    }

    for (uint32_t q = 0u; q <= max_quads_total; q++) {
        uint16_t base = (uint16_t)(q * 4u);
        uint32_t idx  = q * 6u;
        s_ibo[idx + 0u] = (uint16_t)(base + 0u);
        s_ibo[idx + 1u] = (uint16_t)(base + 1u);
        s_ibo[idx + 2u] = (uint16_t)(base + 2u);
        s_ibo[idx + 3u] = (uint16_t)(base + 2u);
        s_ibo[idx + 4u] = (uint16_t)(base + 1u);
        s_ibo[idx + 5u] = (uint16_t)(base + 3u);
    }
    GSPGPU_FlushDataCache(s_ibo, (u32)((size_t)(max_quads_total + 1u) * 6u * sizeof(uint16_t)));

    AttrInfo_Init(&s_attr_info);
    AttrInfo_AddLoader(&s_attr_info, 0, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&s_attr_info, 1, GPU_FLOAT, 2);
    AttrInfo_AddLoader(&s_attr_info, 2, GPU_UNSIGNED_BYTE, 4);

    BufInfo_Init(&s_buf_info);
    BufInfo_Add(&s_buf_info, s_vbo, sizeof(CtrFont12Vertex), 3, 0x210);

    ctr_font12_atlas_init(&s_atlas, (uint8_t*)s_atlas_tex.data, &s_blob);
    C3D_TexFlush(&s_atlas_tex);
    s_atlas_dirty = false;
    s_gpu_ready   = true;
    return true;
}

bool ctr_font12_init(const char* fnt12_path, const CtrFont12Config* cfg) {
    ctr_font12_exit();
    if (!ctr_font12_blob_load_file(&s_blob, fnt12_path)) {
        return false;
    }
    return init_gpu_with_loaded_blob(cfg);
}

bool ctr_font12_init_mem(const uint8_t* fnt12_data,
                         size_t fnt12_size,
                         bool copy_data,
                         const CtrFont12Config* cfg) {
    ctr_font12_exit();
    if (!ctr_font12_blob_load_mem(&s_blob, fnt12_data, fnt12_size, copy_data)) {
        return false;
    }
    return init_gpu_with_loaded_blob(cfg);
}

void ctr_font12_exit(void) {
    s_gpu_ready   = false;
    s_in_frame    = false;
    s_atlas_dirty = false;
    s_icon_active = false;
    s_icon_dirty  = false;

    if (s_vbo) { linearFree(s_vbo); s_vbo = NULL; }
    if (s_ibo) { linearFree(s_ibo); s_ibo = NULL; }
    if (s_icon_tex.data) {
        C3D_TexDelete(&s_icon_tex);
        memset(&s_icon_tex, 0, sizeof(s_icon_tex));
    }
    if (s_atlas_tex.data) {
        C3D_TexDelete(&s_atlas_tex);
        memset(&s_atlas_tex, 0, sizeof(s_atlas_tex));
    }
    if (s_dvlb) {
        shaderProgramFree(&s_program);
        DVLB_Free(s_dvlb);
        s_dvlb = NULL;
    }
    if (s_top_target) { C3D_RenderTargetDelete(s_top_target); s_top_target = NULL; }
    if (s_bot_target) { C3D_RenderTargetDelete(s_bot_target); s_bot_target = NULL; }
    if (s_owns_c3d) {
        C3D_Fini();
        s_owns_c3d = false;
    }

    memset(&s_atlas, 0, sizeof(s_atlas));
    ctr_font12_blob_free(&s_blob);
    s_max_quads_screen = 0u;
    s_top_quads = 0u;
    s_bot_quads = 0u;
}

void ctr_font12_set_clear_colors(uint32_t top_rgba, uint32_t bot_rgba) {
    s_cfg.top_clear_rgba = top_rgba;
    s_cfg.bot_clear_rgba = bot_rgba;
}

bool ctr_font12_has_glyph(uint32_t codepoint) {
    return ctr_font12_blob_has_glyph(&s_blob, codepoint);
}

const CtrFont12Blob* ctr_font12_get_blob(void) {
    return s_gpu_ready ? &s_blob : NULL;
}

bool ctr_font12_frame_begin(void) {
    if (!s_gpu_ready) return false;
    ctr_font12_atlas_next_frame(&s_atlas);
    s_top_quads   = 0u;
    s_bot_quads   = 0u;
    s_icon_active = false;
    s_in_frame    = true;
    return true;
}

static void draw_icon_quad(void) {
    uint32_t max_quads_total = s_max_quads_screen * 2u;
    C3D_TexBind(0, &s_icon_tex);
    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env0);
    C3D_TexEnvSrc(env0, C3D_RGB, GPU_TEXTURE0, 0, 0);
    C3D_TexEnvFunc(env0, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvSrc(env0, C3D_Alpha, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_Alpha, GPU_REPLACE);
    C3D_DrawElements(GPU_TRIANGLES, 6, C3D_UNSIGNED_SHORT, s_ibo + (max_quads_total * 6u));
    /* Restore atlas texture + TEV */
    C3D_TexBind(0, &s_atlas_tex);
    C3D_TexEnvInit(env0);
    C3D_TexEnvSrc(env0, C3D_RGB, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvSrc(env0, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_TEXTURE0, 0);
    C3D_TexEnvFunc(env0, C3D_Alpha, GPU_MODULATE);
}

void ctr_font12_frame_end(void) {
    if (!s_gpu_ready || !s_in_frame) return;
    s_in_frame = false;

    if (s_top_quads == 0u && s_bot_quads == 0u && !s_icon_active) return;

    uint32_t max_quads_total = s_max_quads_screen * 2u;
    if (s_atlas_dirty) {
        C3D_TexFlush(&s_atlas_tex);
        s_atlas_dirty = false;
    }
    if (s_icon_dirty && s_icon_tex.data) {
        C3D_TexFlush(&s_icon_tex);
        s_icon_dirty = false;
    }
    if (s_top_quads > 0u) {
        GSPGPU_FlushDataCache(s_vbo, (u32)(s_top_quads * 4u * sizeof(CtrFont12Vertex)));
    }
    if (s_bot_quads > 0u) {
        GSPGPU_FlushDataCache(s_vbo + (s_max_quads_screen * 4u),
                              (u32)(s_bot_quads * 4u * sizeof(CtrFont12Vertex)));
    }
    if (s_icon_active) {
        GSPGPU_FlushDataCache(s_vbo + (max_quads_total * 4u),
                              (u32)(4u * sizeof(CtrFont12Vertex)));
    }

    if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) return;
    bind_pipeline_state();

    if (s_top_quads > 0u || (s_icon_active && s_icon_screen == GFX_TOP)) {
        C3D_RenderTargetClear(s_top_target, C3D_CLEAR_COLOR, s_cfg.top_clear_rgba, 0);
        C3D_FrameDrawOn(s_top_target);
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, s_uloc_proj, &s_proj_top);
        if (s_top_quads > 0u) {
            C3D_DrawElements(GPU_TRIANGLES, (int)(s_top_quads * 6u), C3D_UNSIGNED_SHORT, s_ibo);
        }
        if (s_icon_active && s_icon_screen == GFX_TOP) {
            draw_icon_quad();
        }
    }

    if (s_bot_quads > 0u || (s_icon_active && s_icon_screen == GFX_BOTTOM)) {
        C3D_RenderTargetClear(s_bot_target, C3D_CLEAR_COLOR, s_cfg.bot_clear_rgba, 0);
        C3D_FrameDrawOn(s_bot_target);
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, s_uloc_proj, &s_proj_bot);
        if (s_bot_quads > 0u) {
            C3D_DrawElements(GPU_TRIANGLES, (int)(s_bot_quads * 6u), C3D_UNSIGNED_SHORT,
                             s_ibo + (s_max_quads_screen * 6u));
        }
        if (s_icon_active && s_icon_screen == GFX_BOTTOM) {
            draw_icon_quad();
        }
    }

    C3D_FrameEnd(0);
}

void ctr_font12_draw_smdh_icon(gfxScreen_t scr, int x, int y, const uint8_t* icon48_rgb565) {
    if (!s_gpu_ready || !s_vbo || !icon48_rgb565) return;

    if (!s_icon_tex.data) {
        if (!C3D_TexInit(&s_icon_tex, 64, 64, GPU_RGB565)) return;
        memset(s_icon_tex.data, 0, s_icon_tex.size);
        C3D_TexSetFilter(&s_icon_tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&s_icon_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    }

    /* 48x48 SMDH icon is 6x6 8x8 Morton RGB565 tiles (768 bytes per tile-row) */
    uint8_t* dst = (uint8_t*)s_icon_tex.data;
    for (int ty = 0; ty < 6; ty++) {
        memcpy(dst + (size_t)ty * 1024u, icon48_rgb565 + (size_t)ty * 768u, 768u);
    }
    s_icon_dirty  = true;
    s_icon_active = true;
    s_icon_screen = scr;

    const float x0 = (float)x, y0 = (float)y;
    const float x1 = (float)(x + 48), y1 = (float)(y + 48);
    const float u0 = 0.0f, u1 = 48.0f / 64.0f;
    const float v_top = 1.0f, v_bot = 1.0f - (48.0f / 64.0f);
    uint32_t max_quads_total = s_max_quads_screen * 2u;
    CtrFont12Vertex* v = s_vbo + (max_quads_total * 4u);
    v[0] = (CtrFont12Vertex){ x0, y0, u0, v_top, 255, 255, 255, 255 };
    v[1] = (CtrFont12Vertex){ x1, y0, u1, v_top, 255, 255, 255, 255 };
    v[2] = (CtrFont12Vertex){ x0, y1, u0, v_bot, 255, 255, 255, 255 };
    v[3] = (CtrFont12Vertex){ x1, y1, u1, v_bot, 255, 255, 255, 255 };
}

void ctr_font12_fill_rect(gfxScreen_t scr, int x, int y, int w, int h, uint32_t col) {
    if (w <= 0 || h <= 0) return;
    int sw = (scr == GFX_TOP) ? 400 : 320;
    int x0 = (x < 0) ? 0 : x;
    int y0 = (y < 0) ? 0 : y;
    int x1 = (x + w > sw) ? sw : (x + w);
    int y1 = (y + h > 240) ? 240 : (y + h);
    if (x0 >= x1 || y0 >= y1) return;

    const float wu = 4.0f / (float)CTR_FONT12_ATLAS_W;
    const float wv = 1.0f - (4.0f / (float)CTR_FONT12_ATLAS_H);
    push_quad(scr, (float)x0, (float)y0, (float)x1, (float)y1, wu, wu, wv, wv, col);
}

void ctr_font12_draw_rect_outline(gfxScreen_t scr, int x, int y, int w, int h, uint32_t col) {
    if (w <= 0 || h <= 0) return;
    ctr_font12_fill_rect(scr, x, y, w, 1, col);
    ctr_font12_fill_rect(scr, x, y + h - 1, w, 1, col);
    ctr_font12_fill_rect(scr, x, y, 1, h, col);
    ctr_font12_fill_rect(scr, x + w - 1, y, 1, h, col);
}

void ctr_font12_draw_progress(gfxScreen_t scr,
                              int x, int y, int w, int h,
                              float prog,
                              uint32_t fg, uint32_t bg, uint32_t bd) {
    if (prog < 0.0f) prog = 0.0f;
    if (prog > 1.0f) prog = 1.0f;
    ctr_font12_fill_rect(scr, x, y, w, h, bg);
    ctr_font12_draw_rect_outline(scr, x, y, w, h, bd);
    if (w > 4 && h > 4) {
        ctr_font12_fill_rect(scr, x + 2, y + 2, (int)((float)(w - 4) * prog), h - 4, fg);
    }
}

int ctr_font12_draw_text(gfxScreen_t scr,
                         int x, int y, int max_w,
                         uint32_t col,
                         const char* utf8) {
    if (!utf8 || !s_gpu_ready) return y;
    int sw = (scr == GFX_TOP) ? 400 : 320;
    if (x < 0) x = 0;
    if (max_w <= 0 || x + max_w > sw) max_w = sw - x;

    int lh = (s_cfg.line_height > 0) ? s_cfg.line_height : 15;
    int cx = x;
    int cy = y;
    const char* p = utf8;

    while (*p) {
        uint32_t cp = ctr_font12_next_utf8(&p);
        if (cp == 0u) break;
        if (cp == '\r') continue;
        if (cp == '\n') {
            cx = x;
            cy += lh;
            if (cy + 12 > 240) break;
            continue;
        }

        uint8_t adv_u8 = 6u;
        bool dirty = false;
        uint16_t slot = ctr_font12_atlas_acquire(&s_atlas, cp, false, &adv_u8, &dirty);
        if (dirty) s_atlas_dirty = true;
        int adv = (int)adv_u8;

        if (cx - x + adv > max_w) {
            cx = x;
            cy += lh;
            if (cy + 12 > 240) break;
        }

        if (cp != 0x20u && slot != 0u) {
            float u0, u1, v_top, v_bot;
            ctr_font12_atlas_slot_uv(slot, (uint32_t)adv, 12u, &u0, &u1, &v_top, &v_bot);
            push_quad(scr, (float)cx, (float)cy, (float)(cx + adv), (float)(cy + 12),
                      u0, u1, v_top, v_bot, col);
        }
        cx += adv;
    }

    return cy + lh;
}

int ctr_font12_measure_utf8(const char* utf8, int max_w, int* out_w, int* out_lines) {
    return ctr_font12_measure_text(&s_blob, utf8, max_w, s_cfg.line_height, out_w, out_lines);
}
