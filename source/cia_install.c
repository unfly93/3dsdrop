#include "cia_install.h"
#include "ctr_err.h"
#include "settings.h"
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>

static const u32 s_sigSizes[6] = {0x240, 0x140, 0x80, 0x240, 0x140, 0x80};

bool cia_ends_with_ext(const char* name) {
    if(!name) return false;
    size_t len = strlen(name);
    if(len < 4) return false;
    const char* e = name + len - 4;
    return e[0]=='.' && (e[1]=='c'||e[1]=='C') && (e[2]=='i'||e[2]=='I') && (e[3]=='a'||e[3]=='A');
}

Result cia_parse_title_id(u64* outTitleId, const u8* buf, size_t size) {
    if(!buf || size < 0x20) return -1;
    if(*(const u16*)buf != 0x2020) return -2;
    u32 hdrSize = ((*(const u32*)&buf[0x00]) + 0x3F) & ~0x3F;
    u32 certSize = ((*(const u32*)&buf[0x08]) + 0x3F) & ~0x3F;
    u32 ticketSize = ((*(const u32*)&buf[0x0C]) + 0x3F) & ~0x3F;
    u32 tmdOff = hdrSize + certSize + ticketSize;
    if(tmdOff + 4 > size) return -3;
    u8 sigType = buf[tmdOff + 3];
    if(sigType >= 6) return -4;
    u32 tidOff = tmdOff + s_sigSizes[sigType] + 0x4C;
    if(tidOff + sizeof(u64) > size) return -5;
    if(outTitleId) {
        u64 raw = 0;
        memcpy(&raw, &buf[tidOff], sizeof(u64));
        *outTitleId = __builtin_bswap64(raw);
    }
    return 0;
}
FS_MediaType cia_get_destination(u64 titleId) {
    u16 plat = (u16)((titleId >> 48) & 0xFFFF);
    u16 cat = (u16)((titleId >> 32) & 0xFFFF);
    u8 var = (u8)(titleId & 0xFF);
    return (plat == 0x0003 || (plat == 0x0004 && ((cat & 0x8011) != 0 || (cat == 0x0000 && var == 0x02))))
           ? MEDIATYPE_NAND : MEDIATYPE_SD;
}

Result cia_prepare_and_start(const u8* hdrBuf, size_t hdrSize, u64* outTitleId, Handle* outHandle, char* errOut, size_t errSize) {
    return cia_prepare_and_start_ex(hdrBuf, hdrSize, 0, outTitleId, outHandle, errOut, errSize);
}

Result cia_prepare_and_start_ex(const u8* hdrBuf, size_t hdrSize, u64 expectedSize, u64* outTitleId, Handle* outHandle, char* errOut, size_t errSize) {
    u64 tid = 0;
    Result res = cia_parse_title_id(&tid, hdrBuf, hdrSize);
    if(R_FAILED(res)) { snprintf(errOut, errSize, "Invalid CIA hdr (%ld)", (long)res); return res; }
    FS_MediaType dest = cia_get_destination(tid);
    u64 currTid = 0; FS_MediaType currMedia = MEDIATYPE_NAND;
    if(envIsHomebrew() || R_FAILED(APT_GetAppletInfo((NS_APPID)envGetAptAppId(), &currTid, (u8*)&currMedia, NULL, NULL, NULL)) || tid != currTid || dest != currMedia) {
        AM_DeleteTitle(dest, tid);
        AM_DeleteTicket(tid);
        if(dest == MEDIATYPE_SD) AM_QueryAvailableExternalTitleDatabase(NULL);
    }
    if(dest == MEDIATYPE_SD && expectedSize > 0) {
        if(!ctr_check_sd_space(expectedSize, errOut, errSize)) return -6;
    }
    Handle h = 0;
    res = AM_StartCiaInstall(dest, &h);
    if(R_FAILED(res)) { ctr_err_format(res, "AM_Start", errOut, errSize); return res; }
    *outTitleId = tid; *outHandle = h;
    return 0;
}

typedef struct { u8 buf[16]; size_t got; } seed_dl_t;
static size_t seed_cb(char* ptr, size_t sz, size_t nm, void* ud) {
    seed_dl_t* s = (seed_dl_t*)ud;
    size_t n = sz * nm, tk = (16 - s->got < n) ? (16 - s->got) : n;
    if(tk > 0) { memcpy(s->buf + s->got, ptr, tk); s->got += tk; }
    return n;
}

static Result fs_add_seed(u64 tid, const u8 seed[16]) {
    u32* cb = getThreadCommandBuffer();
    cb[0] = 0x087A0180; cb[1] = (u32)(tid & 0xFFFFFFFF); cb[2] = (u32)(tid >> 32);
    memcpy(&cb[3], seed, 16);
    Result ret = svcSendSyncRequest(*fsGetSessionHandle());
    return R_FAILED(ret) ? ret : (Result)cb[1];
}

typedef struct __attribute__((packed)) {
    u64 titleId;
    u8  seed[16];
    u8  reserved[8];
} seeddb_entry_t;

static bool lookup_seeddb_file(const char* path, u64 tid, u8 outSeed[16]) {
    FILE* fp = fopen(path, "rb");
    if(!fp) return false;
    u32 count = 0;
    u8 hdr[16];
    bool found = false;
    if(fread(hdr, 1, sizeof(hdr), fp) == sizeof(hdr)) {
        memcpy(&count, hdr, sizeof(count));
        if(count > 0 && count <= 65536u) {
            seeddb_entry_t batch[128];
            u32 left = count;
            while(left > 0) {
                u32 chunk = (left > 128u) ? 128u : left;
                size_t got = fread(batch, sizeof(seeddb_entry_t), chunk, fp);
                if(got == 0) break;
                for(size_t i = 0; i < got; i++) {
                    if(batch[i].titleId == tid) {
                        memcpy(outSeed, batch[i].seed, 16);
                        found = true;
                        break;
                    }
                }
                if(found) break;
                left -= (u32)got;
            }
        }
    }
    fclose(fp);
    return found;
}

static void dl_import_seed(u64 tid) {
    if(!tid) return;
    /* 1. 优先读取本地 /fbi/seed/<tid>.dat，离线零等待 */
    char localPath[64];
    snprintf(localPath, sizeof(localPath), "sdmc:/fbi/seed/%016llX.dat", tid);
    FILE* fp = fopen(localPath, "rb");
    if(fp) {
        u8 localSeed[16];
        size_t got = fread(localSeed, 1, sizeof(localSeed), fp);
        fclose(fp);
        if(got == sizeof(localSeed)) {
            fs_add_seed(tid, localSeed);
            return;
        }
    }
    /* 2. 离线检索 GodMode9 / 3ds 的 seeddb.bin */
    {
        u8 dbSeed[16];
        if(lookup_seeddb_file("sdmc:/gm9/support/seeddb.bin", tid, dbSeed) ||
           lookup_seeddb_file("sdmc:/3ds/seeddb.bin", tid, dbSeed)) {
            fs_add_seed(tid, dbSeed);
            return;
        }
    }
    /* 3. 若允许联网拉取且为标准游戏本体 (00040000) 并已连 Wi-Fi，则从 CDN 获取 */
    if(!g_settings.onlineSeedFetch) return;
    if((tid >> 32) != 0x00040000ULL) return;
    u32 wifiSt = 0;
    if(R_FAILED(ACU_GetWifiStatus(&wifiSt)) || wifiSt == 0) return;

    u8 reg = CFG_REGION_USA; CFGU_SecureInfoGetRegion(&reg);
    if(reg > CFG_REGION_TWN) return;
    static const char* regs[] = {"JP","US","GB","GB","HK","KR","TW"};
    char url[160];
    snprintf(url, sizeof(url), "https://kagiya-ctr.cdn.nintendo.net/title/0x%016llX/ext_key?country=%s", tid, regs[reg]);
    CURL* curl = curl_easy_init(); if(!curl) return;
    seed_dl_t dl = {{0}, 0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 2L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, seed_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &dl);
    CURLcode cc = curl_easy_perform(curl);
    long code = 0; curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if(cc == CURLE_OK && code == 200 && dl.got == 16) fs_add_seed(tid, dl.buf);
}

Result cia_finish_and_seed(Handle h, u64 tid, char* errOut, size_t errSize) {
    Result res = AM_FinishCiaInstall(h);
    if(R_FAILED(res)) { AM_CancelCIAInstall(h); ctr_err_format(res, "AM_Finish", errOut, errSize); return res; }
    dl_import_seed(tid);
    if(tid == 0x0004013800000002ULL || tid == 0x0004013820000002ULL) AM_InstallFirm(tid);
    return 0;
}
