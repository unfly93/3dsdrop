#include "cia_install.h"
#include "ctr_err.h"
#include "ctr_transfer_cia.h"
#include "settings.h"
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>

bool cia_ends_with_ext(const char* name) {
    return ctr_cia_has_ext(name);
}

Result cia_parse_title_id(u64* outTitleId, const u8* buf, size_t size) {
    return (Result)ctr_cia_parse_title_id(outTitleId, buf, size);
}

FS_MediaType cia_get_destination(u64 titleId) {
    return ctr_cia_get_media_type(titleId);
}

typedef struct { u8 buf[16]; size_t got; } seed_dl_t;

static size_t seed_cb(char* ptr, size_t sz, size_t nm, void* ud) {
    seed_dl_t* s = (seed_dl_t*)ud;
    size_t n = sz * nm;
    size_t tk = (16u - s->got < n) ? (16u - s->got) : n;
    if(tk > 0u) {
        memcpy(s->buf + s->got, ptr, tk);
        s->got += tk;
    }
    return n;
}

bool cia_seed_http_cb(const char* url, uint8_t outSeed[16], void* userCtx) {
    (void)userCtx;
    if(!url || !outSeed) return false;
    CURL* curl = curl_easy_init();
    if(!curl) return false;

    seed_dl_t dl = {{0}, 0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 2L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, seed_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &dl);

    CURLcode cc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);

    if(cc == CURLE_OK && code == 200 && dl.got == 16u) {
        memcpy(outSeed, dl.buf, 16u);
        return true;
    }
    return false;
}

Result cia_prepare_and_start(const u8* hdrBuf, size_t hdrSize, u64* outTitleId, Handle* outHandle, char* errOut, size_t errSize) {
    return cia_prepare_and_start_ex(hdrBuf, hdrSize, 0, outTitleId, outHandle, errOut, errSize);
}

Result cia_prepare_and_start_ex(const u8* hdrBuf, size_t hdrSize, u64 expectedSize, u64* outTitleId, Handle* outHandle, char* errOut, size_t errSize) {
    CtrTransferError err = CTR_TR_OK;
    Result res = 0;
    if(ctr_cia_start_install(hdrBuf, hdrSize, expectedSize, outTitleId, outHandle, &err, &res)) {
        return 0;
    }
    if(err == CTR_TR_ERR_BAD_CIA_HDR) {
        if(errOut && errSize > 0) snprintf(errOut, errSize, "Invalid CIA hdr (%ld)", (long)res);
        return res;
    }
    if(err == CTR_TR_ERR_NO_SPACE) {
        (void)ctr_check_sd_space(expectedSize, errOut, errSize);
        return -6;
    }
    ctr_err_format(res, "AM_Start", errOut, errSize);
    return R_FAILED(res) ? res : -1;
}

Result cia_finish_and_seed(Handle h, u64 tid, char* errOut, size_t errSize) {
    CtrTransferError err = CTR_TR_OK;
    Result res = 0;
    CtrSeedHttpGetFn httpCb = g_settings.onlineSeedFetch ? cia_seed_http_cb : NULL;
    if(ctr_cia_finish_install(h, tid, httpCb, NULL, &err, &res)) {
        return 0;
    }
    ctr_err_format(res, "AM_Finish", errOut, errSize);
    return R_FAILED(res) ? res : -1;
}
