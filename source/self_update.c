#include "self_update.h"
#include "app_i18n.h"
#include "cia_install.h"
#include "ctr_err.h"
#include "font12.h"
#include "sound.h"
#include "version.h"
#include <curl/curl.h>
#include <jansson.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define UPD_API_URL     "https://api.github.com/repos/unfly93/3dsdrop/releases/latest"
#define UPD_USER_AGENT  "3DSDrop/" APP_VERSION
#define UPD_DEF_3DSX    "sdmc:/3ds/3dsdrop/3dsdrop.3dsx"
#define UPD_JSON_MAX    (128 * 1024)
#define UPD_CIA_INIT    (32 * 1024)

static char s_execPath[512] = UPD_DEF_3DSX;

void self_update_set_exec_path(const char* argv0) {
    if(argv0 && strncmp(argv0, "sdmc:", 5) == 0 && strlen(argv0) > 10 && strlen(argv0) < sizeof(s_execPath)) {
        snprintf(s_execPath, sizeof(s_execPath), "%.511s", argv0);
    } else if(argv0 && argv0[0] == '/' && strlen(argv0) > 5 && strlen(argv0) + 5 < sizeof(s_execPath)) {
        snprintf(s_execPath, sizeof(s_execPath), "sdmc:%.506s", argv0);
    } else {
        snprintf(s_execPath, sizeof(s_execPath), "%s", UPD_DEF_3DSX);
    }
}

static void parse_semver(const char* s, int out[3], bool* isPre) {
    out[0] = out[1] = out[2] = 0;
    *isPre = false;
    if(!s) return;
    if(*s == 'v' || *s == 'V') s++;
    sscanf(s, "%d.%d.%d", &out[0], &out[1], &out[2]);
    if(strchr(s, '-') != NULL) *isPre = true;
}

static int compare_versions(const char* a, const char* b) {
    int va[3], vb[3];
    bool pa = false, pb = false;
    parse_semver(a, va, &pa);
    parse_semver(b, vb, &pb);
    for(int i = 0; i < 3; i++) {
        if(va[i] != vb[i]) return (va[i] > vb[i]) ? 1 : -1;
    }
    if(pa != pb) return pa ? -1 : 1;
    return 0;
}

static void upd_draw_ui(const char* stage, const char* detail, float prog, const char* bottomHint) {
    if(!ui_frame_begin()) return;
    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(16, 20, 28));
    fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(36, 78, 130));
    font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), TR(STR_UPD_TITLE));
    fb_draw_topbar_status();

    font12_draw_text(GFX_TOP, 14, 38, 372, RGB8(147, 197, 253), stage ? stage : "");
    if(detail && detail[0]) {
        font12_draw_text(GFX_TOP, 14, 62, 372, RGB8(230, 236, 245), detail);
    }
    if(prog >= 0.0f) {
        fb_draw_progress(GFX_TOP, 14, 196, 372, 20, prog,
                         RGB8(52, 199, 89), RGB8(34, 40, 52), RGB8(90, 105, 130));
    }

    fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));
    char info[160];
    snprintf(info, sizeof(info), TR(STR_UPD_ENV_FMT),
             APP_VERSION, envIsHomebrew() ? ".3dsx" : ".cia");
    font12_draw_text(GFX_BOTTOM, 14, 24, 292, RGB8(147, 197, 253), info);
    if(envIsHomebrew()) {
        font12_draw_text(GFX_BOTTOM, 14, 58, 292, RGB8(148, 163, 184), s_execPath);
    }
    font12_draw_text(GFX_BOTTOM, 14, 174, 292, RGB8(215, 226, 240), bottomHint ? bottomHint : "");
    ui_frame_end();
}

typedef struct {
    char* buf;
    size_t len;
    size_t cap;
} mem_dl_t;

static size_t mem_write_cb(char* ptr, size_t sz, size_t nm, void* ud) {
    mem_dl_t* m = (mem_dl_t*)ud;
    size_t n = sz * nm;
    if(m->len + n >= m->cap) return 0;
    memcpy(m->buf + m->len, ptr, n);
    m->len += n;
    m->buf[m->len] = '\0';
    return n;
}

typedef struct {
    bool isCia;
    bool canceled;
    bool failed;
    char err[160];
    u64 expectedTotal;
    u64 downloaded;
    u64 startMs;
    u64 lastDrawMs;
    const char* assetName;

    /* .3dsx mode */
    FILE* fp;

    /* .cia mode */
    u8* initBuf;
    u32 initLen;
    bool ciaStarted;
    Handle amHandle;
    u64 titleId;
    u64 amOffset;
} upd_stream_t;

static bool upd_check_cancel(upd_stream_t* st) {
    hidScanInput();
    if(!aptMainLoop() || ((hidKeysDown() | hidKeysHeld()) & KEY_B)) {
        st->canceled = true;
        snprintf(st->err, sizeof(st->err), "%s", TR(STR_ST_CANCELED));
        return true;
    }
    return false;
}

static void upd_maybe_draw_progress(upd_stream_t* st, bool force) {
    u64 now = osGetTime();
    if(!force && (now - st->lastDrawMs) < 300) return;
    st->lastDrawMs = now;
    double sec = (now > st->startMs) ? ((double)(now - st->startMs) / 1000.0) : 0.001;
    double spd = ((double)st->downloaded / 1048576.0) / sec;
    float prog = (st->expectedTotal > 0) ? (float)((double)st->downloaded / (double)st->expectedTotal) : 0.0f;
    char det[256];
    snprintf(det, sizeof(det), TR(STR_UPD_DL_FMT),
             st->assetName,
             (double)st->downloaded / 1048576.0,
             (double)st->expectedTotal / 1048576.0,
             spd);
    upd_draw_ui(TR(STR_UPD_DOWNLOADING), det, prog, TR(STR_UPD_HINT_CANCEL));
}

static bool upd_cia_flush_init(upd_stream_t* st) {
    if(st->ciaStarted) return true;
    if(st->initLen < 0x2040) {
        st->failed = true;
        snprintf(st->err, sizeof(st->err), "%s", TR(STR_ERR_BAD_CIA));
        return false;
    }
    if(R_FAILED(cia_prepare_and_start_ex(st->initBuf, st->initLen, st->expectedTotal,
                                         &st->titleId, &st->amHandle, st->err, sizeof(st->err)))) {
        st->failed = true;
        return false;
    }
    st->ciaStarted = true;
    u32 wr = 0;
    Result wrRes = FSFILE_Write(st->amHandle, &wr, 0, st->initBuf, st->initLen, 0);
    if(R_FAILED(wrRes) || wr != st->initLen) {
        st->failed = true;
        ctr_err_format(wrRes, TR(STR_ERR_WRITE_PREFIX), st->err, sizeof(st->err));
        return false;
    }
    st->amOffset = wr;
    return true;
}

static size_t upd_stream_cb(char* ptr, size_t sz, size_t nm, void* ud) {
    upd_stream_t* st = (upd_stream_t*)ud;
    size_t n = sz * nm;
    if(n == 0) return 0;
    if(upd_check_cancel(st)) return 0;

    if(!st->isCia) {
        if(fwrite(ptr, 1, n, st->fp) != n) {
            st->failed = true;
            snprintf(st->err, sizeof(st->err), "%s", TR(STR_ERR_WRITE_PREFIX));
            return 0;
        }
    } else {
        const u8* p = (const u8*)ptr;
        size_t rem = n;
        if(!st->ciaStarted) {
            size_t need = UPD_CIA_INIT - st->initLen;
            size_t take = (rem < need) ? rem : need;
            memcpy(st->initBuf + st->initLen, p, take);
            st->initLen += (u32)take;
            p += take;
            rem -= take;
            if(st->initLen >= UPD_CIA_INIT) {
                if(!upd_cia_flush_init(st)) return 0;
            }
        }
        if(rem > 0) {
            u32 wr = 0;
            Result wrRes = FSFILE_Write(st->amHandle, &wr, st->amOffset, p, (u32)rem, 0);
            if(R_FAILED(wrRes) || wr != (u32)rem) {
                st->failed = true;
                ctr_err_format(wrRes, TR(STR_ERR_WRITE_PREFIX), st->err, sizeof(st->err));
                return 0;
            }
            st->amOffset += wr;
        }
    }

    st->downloaded += n;
    upd_maybe_draw_progress(st, false);
    return n;
}

static int upd_xfer_cb(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    (void)dlnow; (void)ultotal; (void)ulnow;
    upd_stream_t* st = (upd_stream_t*)clientp;
    if(dltotal > 0 && st->expectedTotal == 0) st->expectedTotal = (u64)dltotal;
    if(upd_check_cancel(st)) return 1;
    upd_maybe_draw_progress(st, false);
    return 0;
}

static void upd_wait_close(void) {
    while(aptMainLoop()) {
        hidScanInput();
        u32 d = hidKeysDown();
        if(d & (KEY_A | KEY_B | KEY_START)) break;
        gspWaitForVBlank();
    }
}

void self_update_run_ui(void) {
    u32 wifiSt = 0;
    if(R_FAILED(ACU_GetWifiStatus(&wifiSt)) || wifiSt == 0) {
        upd_draw_ui(TR(STR_UPD_ERR_OFFLINE), "", -1.0f, TR(STR_UPD_HINT_CLOSE));
        sound_play_err();
        upd_wait_close();
        return;
    }

    upd_draw_ui(TR(STR_UPD_CHECKING), UPD_API_URL, -1.0f, "");

    mem_dl_t body = { (char*)calloc(1, UPD_JSON_MAX), 0, UPD_JSON_MAX };
    if(!body.buf) {
        upd_draw_ui(TR(STR_ERR_OOM), "", -1.0f, TR(STR_UPD_HINT_CLOSE));
        sound_play_err();
        upd_wait_close();
        return;
    }

    CURL* curl = curl_easy_init();
    if(!curl) {
        free(body.buf);
        upd_draw_ui(TR(STR_UPD_ERR_NET), "", -1.0f, TR(STR_UPD_HINT_CLOSE));
        sound_play_err();
        upd_wait_close();
        return;
    }

    struct curl_slist* hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Accept: application/vnd.github+json");
    curl_easy_setopt(curl, CURLOPT_URL, UPD_API_URL);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, UPD_USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 6L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);

    CURLcode cc = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);

    if(cc != CURLE_OK || httpCode != 200 || body.len == 0) {
        free(body.buf);
        char emsg[96];
        snprintf(emsg, sizeof(emsg), "HTTP %ld (curl %d)", httpCode, (int)cc);
        upd_draw_ui(TR(STR_UPD_ERR_NET), emsg, -1.0f, TR(STR_UPD_HINT_CLOSE));
        sound_play_err();
        upd_wait_close();
        return;
    }

    json_error_t jerr;
    json_t* root = json_loads(body.buf, 0, &jerr);
    free(body.buf);
    if(!root) {
        upd_draw_ui(TR(STR_UPD_ERR_PARSE), "", -1.0f, TR(STR_UPD_HINT_CLOSE));
        sound_play_err();
        upd_wait_close();
        return;
    }

    const char* tagName = json_string_value(json_object_get(root, "tag_name"));
    bool isHbx = envIsHomebrew();
    const char* wantAsset = isHbx ? "3dsdrop.3dsx" : "3dsdrop.cia";
    char dlUrl[512] = {0};
    u64 assetSize = 0;

    json_t* assets = json_object_get(root, "assets");
    if(json_is_array(assets)) {
        size_t n = json_array_size(assets);
        for(size_t i = 0; i < n; i++) {
            json_t* a = json_array_get(assets, i);
            const char* aname = json_string_value(json_object_get(a, "name"));
            const char* aurl  = json_string_value(json_object_get(a, "browser_download_url"));
            if(aname && aurl && strcasecmp(aname, wantAsset) == 0) {
                snprintf(dlUrl, sizeof(dlUrl), "%s", aurl);
                assetSize = (u64)json_integer_value(json_object_get(a, "size"));
                break;
            }
        }
    }

    char latestTag[48] = {0};
    if(tagName) snprintf(latestTag, sizeof(latestTag), "%s", tagName);
    json_decref(root);

    if(!latestTag[0] || !dlUrl[0]) {
        upd_draw_ui(TR(STR_UPD_ERR_NO_ASSET), wantAsset, -1.0f, TR(STR_UPD_HINT_CLOSE));
        sound_play_err();
        upd_wait_close();
        return;
    }

    if(compare_versions(latestTag, APP_VERSION) <= 0) {
        char det[128];
        snprintf(det, sizeof(det), TR(STR_UPD_UPTODATE_FMT), APP_VERSION, latestTag);
        upd_draw_ui(TR(STR_UPD_UPTODATE), det, -1.0f, TR(STR_UPD_HINT_CLOSE));
        sound_play_ok();
        upd_wait_close();
        return;
    }

    char prompt[256];
    snprintf(prompt, sizeof(prompt), TR(STR_UPD_AVAIL_FMT),
             APP_VERSION, latestTag, wantAsset, (double)assetSize / 1048576.0);
    upd_draw_ui(TR(STR_UPD_AVAIL_TITLE), prompt, -1.0f, TR(STR_UPD_HINT_CONFIRM));

    bool confirm = false;
    while(aptMainLoop()) {
        hidScanInput();
        u32 d = hidKeysDown();
        if(d & KEY_A) { confirm = true; break; }
        if(d & (KEY_B | KEY_START)) break;
        gspWaitForVBlank();
    }
    if(!confirm) return;

    upd_stream_t st;
    memset(&st, 0, sizeof(st));
    st.isCia = !isHbx;
    st.expectedTotal = assetSize;
    st.assetName = wantAsset;
    st.startMs = osGetTime();

    char partPath[528] = {0};
    if(!st.isCia) {
        if(!ctr_check_sd_space(assetSize, st.err, sizeof(st.err))) {
            upd_draw_ui(TR(STR_UPD_FAILED), st.err, -1.0f, TR(STR_UPD_HINT_CLOSE));
            sound_play_err();
            upd_wait_close();
            return;
        }
        mkdir("sdmc:/3ds", 0777);
        mkdir("sdmc:/3ds/3dsdrop", 0777);
        snprintf(partPath, sizeof(partPath), "%s.part", s_execPath);
        st.fp = fopen(partPath, "wb");
        if(!st.fp) {
            upd_draw_ui(TR(STR_UPD_FAILED), partPath, -1.0f, TR(STR_UPD_HINT_CLOSE));
            sound_play_err();
            upd_wait_close();
            return;
        }
    } else {
        st.initBuf = (u8*)memalign(0x1000, UPD_CIA_INIT);
        if(!st.initBuf) {
            upd_draw_ui(TR(STR_UPD_FAILED), TR(STR_ERR_OOM), -1.0f, TR(STR_UPD_HINT_CLOSE));
            sound_play_err();
            upd_wait_close();
            return;
        }
    }

    aptSetSleepAllowed(false);
    upd_maybe_draw_progress(&st, true);

    CURL* dl = curl_easy_init();
    CURLcode dlcc = CURLE_FAILED_INIT;
    long dlHttp = 0;
    if(dl) {
        curl_easy_setopt(dl, CURLOPT_URL, dlUrl);
        curl_easy_setopt(dl, CURLOPT_USERAGENT, UPD_USER_AGENT);
        curl_easy_setopt(dl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(dl, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(dl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(dl, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(dl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(dl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        curl_easy_setopt(dl, CURLOPT_LOW_SPEED_TIME, 20L);
        curl_easy_setopt(dl, CURLOPT_WRITEFUNCTION, upd_stream_cb);
        curl_easy_setopt(dl, CURLOPT_WRITEDATA, &st);
        curl_easy_setopt(dl, CURLOPT_XFERINFOFUNCTION, upd_xfer_cb);
        curl_easy_setopt(dl, CURLOPT_XFERINFODATA, &st);
        curl_easy_setopt(dl, CURLOPT_NOPROGRESS, 0L);
        dlcc = curl_easy_perform(dl);
        curl_easy_getinfo(dl, CURLINFO_RESPONSE_CODE, &dlHttp);
        curl_easy_cleanup(dl);
    }

    bool ok = (!st.canceled && !st.failed && dlcc == CURLE_OK && dlHttp == 200 && st.downloaded > 0);
    if(!ok && !st.err[0]) {
        snprintf(st.err, sizeof(st.err), "HTTP %ld (curl %d)", dlHttp, (int)dlcc);
    }

    if(!st.isCia) {
        if(st.fp) { fclose(st.fp); st.fp = NULL; }
        if(ok) {
            remove(s_execPath);
            if(rename(partPath, s_execPath) != 0) {
                ok = false;
                snprintf(st.err, sizeof(st.err), "%s", TR(STR_ERR_RENAME_PREFIX));
                remove(partPath);
            }
        } else {
            remove(partPath);
        }
    } else {
        if(ok && !st.ciaStarted) ok = upd_cia_flush_init(&st);
        if(st.ciaStarted) {
            if(ok) {
                upd_draw_ui(TR(STR_CB_STAGE_FINISHING), wantAsset, 1.0f, "");
                if(R_FAILED(cia_finish_and_seed(st.amHandle, st.titleId, st.err, sizeof(st.err)))) ok = false;
            } else {
                AM_CancelCIAInstall(st.amHandle);
            }
            st.ciaStarted = false;
        }
        free(st.initBuf);
        st.initBuf = NULL;
    }

    aptSetSleepAllowed(true);

    if(ok) {
        sound_play_ok();
        upd_draw_ui(TR(STR_UPD_DONE), latestTag, 1.0f, TR(STR_UPD_HINT_DONE));
    } else {
        if(!st.canceled) sound_play_err();
        upd_draw_ui(st.canceled ? TR(STR_ST_CANCELED) : TR(STR_UPD_FAILED), st.err, -1.0f, TR(STR_UPD_HINT_CLOSE));
    }
    upd_wait_close();
}
