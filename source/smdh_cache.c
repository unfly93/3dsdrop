#include "smdh_cache.h"
#include "app_i18n.h"
#include "cia_install.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SMDH_CACHE_SLOTS 16
#define SMDH_TOTAL_SIZE  0x36C0u
#define SMDH_ICON_OFF    0x24C0u

struct smdh_cache_s {
    smdh_info_t slots[SMDH_CACHE_SLOTS];
    u32 clock;
    char langCode[16];
    u8 scratch[SMDH_TOTAL_SIZE];
};

static const u32 s_tmdSigSizes[6] = { 0x240, 0x140, 0x80, 0x240, 0x140, 0x80 };

static inline u64 align64_u64(u64 v) {
    return (v + 0x3FULL) & ~0x3FULL;
}

static Result make_u16_path(FS_Path* fsp, u16* buf, size_t cap, const char* utf8) {
    if(!utf8 || !utf8[0] || !buf || cap < 2) return -1;
    ssize_t n = utf8_to_utf16(buf, (const uint8_t*)utf8, strlen(utf8));
    if(n < 0 || (size_t)n + 1 > cap) return -2;
    buf[n] = 0;
    fsp->type = PATH_UTF16;
    fsp->size = ((u32)n + 1) * sizeof(u16);
    fsp->data = buf;
    return 0;
}

static void u16_to_utf8_trim(const u16* src, size_t maxUnits, char* dst, size_t dstSz) {
    if(!dst || dstSz == 0) return;
    dst[0] = '\0';
    if(!src) return;
    size_t len = 0;
    while(len < maxUnits && src[len] != 0) len++;
    if(len == 0) return;
    ssize_t out = utf16_to_utf8((uint8_t*)dst, src, dstSz - 1);
    if(out < 0) out = 0;
    dst[out] = '\0';
    for(char* p = dst; *p; p++) {
        if(*p == '\r' || *p == '\n') *p = ' ';
    }
}

static void pick_smdh_titles(const u8* smdh, const char* langCode, char* titleOut, size_t titleSz, char* pubOut, size_t pubSz) {
    titleOut[0] = '\0';
    pubOut[0] = '\0';

    int pref[4] = { 1, 0, 6, 11 }; /* EN, JP, ZH-CN, ZH-TW */
    if(langCode) {
        if(strncasecmp(langCode, "zh-TW", 5) == 0 || strncasecmp(langCode, "zh-HK", 5) == 0) {
            pref[0] = 11; pref[1] = 6; pref[2] = 1; pref[3] = 0;
        } else if(strncasecmp(langCode, "zh", 2) == 0) {
            pref[0] = 6; pref[1] = 11; pref[2] = 1; pref[3] = 0;
        } else if(strncasecmp(langCode, "ja", 2) == 0) {
            pref[0] = 0; pref[1] = 1; pref[2] = 6; pref[3] = 11;
        }
    }

    for(int i = 0; i < 4; i++) {
        int slot = pref[i];
        const u8* entry = smdh + 8 + (size_t)slot * 0x200u;
        u16_to_utf8_trim((const u16*)(entry + 0x000), 0x40, titleOut, titleSz);
        if(titleOut[0]) {
            u16_to_utf8_trim((const u16*)(entry + 0x180), 0x40, pubOut, pubSz);
            return;
        }
    }
    for(int slot = 0; slot < 12; slot++) {
        const u8* entry = smdh + 8 + (size_t)slot * 0x200u;
        u16_to_utf8_trim((const u16*)(entry + 0x000), 0x40, titleOut, titleSz);
        if(titleOut[0]) {
            u16_to_utf8_trim((const u16*)(entry + 0x180), 0x40, pubOut, pubSz);
            return;
        }
    }
}

smdh_cache_t* smdh_cache_create(void) {
    return (smdh_cache_t*)calloc(1, sizeof(smdh_cache_t));
}

void smdh_cache_destroy(smdh_cache_t* cache) {
    free(cache);
}

void smdh_cache_clear(smdh_cache_t* cache) {
    if(!cache) return;
    memset(cache->slots, 0, sizeof(cache->slots));
    cache->clock = 0;
}

void smdh_cache_invalidate(smdh_cache_t* cache, const char* path) {
    if(!cache || !path) return;
    for(int i = 0; i < SMDH_CACHE_SLOTS; i++) {
        if(cache->slots[i].path[0] && strcmp(cache->slots[i].path, path) == 0) {
            cache->slots[i].path[0] = '\0';
            cache->slots[i].valid = false;
        }
    }
}

static void ensure_lang(smdh_cache_t* cache, const char* langCode) {
    const char* lc = (langCode && langCode[0]) ? langCode : "en";
    if(strcmp(cache->langCode, lc) != 0) {
        smdh_cache_clear(cache);
        snprintf(cache->langCode, sizeof(cache->langCode), "%s", lc);
    }
}

const smdh_info_t* smdh_cache_lookup(smdh_cache_t* cache, const char* sdPath, const char* langCode) {
    if(!cache || !sdPath || !sdPath[0]) return NULL;
    ensure_lang(cache, langCode);
    for(int i = 0; i < SMDH_CACHE_SLOTS; i++) {
        if(cache->slots[i].path[0] && strcmp(cache->slots[i].path, sdPath) == 0) {
            cache->slots[i].lruStamp = ++cache->clock;
            return &cache->slots[i];
        }
    }
    return NULL;
}

const smdh_info_t* smdh_cache_load(smdh_cache_t* cache, FS_Archive arch, const char* sdPath, const char* langCode) {
    if(!cache || !arch || !sdPath || !sdPath[0]) return NULL;
    const smdh_info_t* hit = smdh_cache_lookup(cache, sdPath, langCode);
    if(hit) return hit;

    int victim = 0;
    u32 bestStamp = ~0u;
    for(int i = 0; i < SMDH_CACHE_SLOTS; i++) {
        if(!cache->slots[i].path[0]) { victim = i; break; }
        if(cache->slots[i].lruStamp < bestStamp) {
            bestStamp = cache->slots[i].lruStamp;
            victim = i;
        }
    }

    smdh_info_t* info = &cache->slots[victim];
    memset(info, 0, sizeof(*info));
    snprintf(info->path, sizeof(info->path), "%s", sdPath);
    info->lruStamp = ++cache->clock;

    u16 u16b[512];
    FS_Path fsp;
    Handle fh = 0;
    if(R_FAILED(make_u16_path(&fsp, u16b, 512, sdPath)) ||
       R_FAILED(FSUSER_OpenFile(&fh, arch, fsp, FS_OPEN_READ, 0))) {
        return info;
    }

    u64 fileSize = 0;
    FSFILE_GetSize(fh, &fileSize);

    u8 hdr[0x20];
    u32 rd = 0;
    if(R_SUCCEEDED(FSFILE_Read(fh, &rd, 0, hdr, sizeof(hdr))) && rd == sizeof(hdr) && *(const u16*)hdr == 0x2020) {
        u32 hdrSz = 0, certSz = 0, tikSz = 0, tmdSz = 0, metaSz = 0;
        u64 contentSz = 0;
        memcpy(&hdrSz,     &hdr[0x00], 4);
        memcpy(&certSz,    &hdr[0x08], 4);
        memcpy(&tikSz,     &hdr[0x0C], 4);
        memcpy(&tmdSz,     &hdr[0x10], 4);
        memcpy(&metaSz,    &hdr[0x14], 4);
        memcpy(&contentSz, &hdr[0x18], 8);

        u64 tmdOff = align64_u64(hdrSz) + align64_u64(certSz) + align64_u64(tikSz);
        u8 tmdBuf[0x340];
        u32 tmdRd = 0;
        if(tmdSz >= 0x100 && tmdOff + 0x100 <= fileSize &&
           R_SUCCEEDED(FSFILE_Read(fh, &tmdRd, tmdOff, tmdBuf, sizeof(tmdBuf))) && tmdRd >= 0x100) {
            u8 sigType = tmdBuf[3];
            if(sigType < 6) {
                u32 base = s_tmdSigSizes[sigType];
                if(base + 0xA0u <= tmdRd) {
                    u64 rawTid = 0;
                    u16 rawVer = 0;
                    memcpy(&rawTid, &tmdBuf[base + 0x4C], sizeof(u64));
                    memcpy(&rawVer, &tmdBuf[base + 0x9C], sizeof(u16));
                    info->titleId = __builtin_bswap64(rawTid);
                    info->ciaVersion = __builtin_bswap16(rawVer);
                    info->valid = true;
                }
            }
        }

        if(info->valid && info->titleId != 0) {
            FS_MediaType media = cia_get_destination(info->titleId);
            AM_TitleInfo amInfo;
            memset(&amInfo, 0, sizeof(amInfo));
            u64 tid = info->titleId;
            if(R_SUCCEEDED(AM_GetTitleInfo(media, 1, &tid, &amInfo)) &&
               amInfo.titleID == tid && amInfo.size > 0) {
                info->installed = true;
                info->installedVer = amInfo.version;
            }
        }

        if(metaSz >= 0x3AC0u) {
            u64 metaOff = tmdOff + align64_u64(tmdSz) + align64_u64(contentSz);
            u64 smdhOff = metaOff + 0x400ULL;
            u32 smdhRd = 0;
            if(smdhOff + SMDH_TOTAL_SIZE <= fileSize &&
               R_SUCCEEDED(FSFILE_Read(fh, &smdhRd, smdhOff, cache->scratch, SMDH_TOTAL_SIZE)) &&
               smdhRd == SMDH_TOTAL_SIZE && memcmp(cache->scratch, "SMDH", 4) == 0) {
                info->hasSmdh = true;
                pick_smdh_titles(cache->scratch, cache->langCode,
                                 info->title, sizeof(info->title),
                                 info->publisher, sizeof(info->publisher));
                memcpy(info->icon48, cache->scratch + SMDH_ICON_OFF, SMDH_ICON48_BYTES);
                info->hasIcon = true;
            }
        }
    }

    FSFILE_Close(fh);
    return info;
}

const char* smdh_category_label(u64 tid) {
    u16 plat = (u16)((tid >> 48) & 0xFFFF);
    u16 cat  = (u16)((tid >> 32) & 0xFFFF);
    if(plat == 0x0004) {
        if(cat == 0x0000) return TR(STR_SMDH_CAT_GAME);
        if(cat == 0x000E) return TR(STR_SMDH_CAT_UPDATE);
        if(cat == 0x008C) return TR(STR_SMDH_CAT_DLC);
        if(cat == 0x8004 || cat == 0x8005 || cat == 0x800F) return TR(STR_SMDH_CAT_DSIWARE);
        if((cat & 0x0010) != 0) return TR(STR_SMDH_CAT_SYSTEM);
    }
    return TR(STR_SMDH_CAT_TITLE);
}

void smdh_format_ver(u16 ver, char* out, size_t outSz) {
    if(!out || outSz == 0) return;
    unsigned maj = (unsigned)((ver >> 10) & 0x3Fu);
    unsigned min = (unsigned)((ver >> 4) & 0x3Fu);
    unsigned mic = (unsigned)(ver & 0x0Fu);
    snprintf(out, outSz, "v%u.%u.%u", maj, min, mic);
}
