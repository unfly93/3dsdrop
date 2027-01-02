#pragma once

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

#define SMDH_ICON48_BYTES (48 * 48 * 2)

typedef struct {
    char path[512];
    u64  titleId;
    u16  ciaVersion;
    bool valid;
    bool hasSmdh;
    bool hasIcon;
    bool installed;
    u16  installedVer;
    char title[96];
    char publisher[64];
    u8   icon48[SMDH_ICON48_BYTES];
    u32  lruStamp;
} smdh_info_t;

typedef struct smdh_cache_s smdh_cache_t;

smdh_cache_t* smdh_cache_create(void);
void smdh_cache_destroy(smdh_cache_t* cache);
void smdh_cache_invalidate(smdh_cache_t* cache, const char* path);
void smdh_cache_clear(smdh_cache_t* cache);

const smdh_info_t* smdh_cache_lookup(smdh_cache_t* cache, const char* sdPath, const char* langCode);
const smdh_info_t* smdh_cache_load(smdh_cache_t* cache, FS_Archive arch, const char* sdPath, const char* langCode);

const char* smdh_category_label(u64 titleId);
void smdh_format_ver(u16 ver, char* out, size_t outSz);
