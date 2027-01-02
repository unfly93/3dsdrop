#include "localsend_srv.h"
#include "app_i18n.h"
#include "cia_install.h"
#include "lcd_power.h"
#include "font12.h"
#include "sound.h"
#include "transfer_engine.h"
#include "http_stream.h"
#include "net_ui.h"
#include "settings.h"
#include "dir_picker.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <malloc.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define LS_PORT 53317
#define LS_MCAST_ADDR "224.0.0.167"
#define LS_MAX_FILES 256
#define LS_RX_BUF_SIZE (32 * 1024)
#define LS_CIA_HDR_MIN 0x2040
#define LS_CFG_PATH "sdmc:/3ds/localsend3ds_dir.txt"
#define LS_DIRS_FILE "sdmc:/3ds/localsend3ds_dirs.txt"
#define LS_MAX_DIRS 16

typedef struct { char id[64], name[256], token[32]; u64 size; bool isText; bool textHandled; char preview[512]; } ls_file_t;
typedef struct {
    volatile bool running; volatile bool cancelTransfer; volatile bool ciaInstallMode; Thread worker; int tcpSock, udpSock;
    ls_file_t files[LS_MAX_FILES]; int fileCount;
    char saveDir[256]; char ipStr[32], idleStatus[160];
    net_log_t log;
    u32 peakBps, avgBps, elapsedMs; u64 startMs;
    volatile int batchPending; volatile u64 batchLastMs;
    LightLock msgLock;
    char pendingUrl[512];
    volatile bool hasPendingUrl;
    char pullUrl[512];
    volatile bool pullRequested;
    te_telemetry_t tele;
} ls_ctx_t;

static void ls_log(ls_ctx_t* c, const char* msg) { net_log_add(&c->log, msg); }

static bool ls_extract_cia_url(const char* text, char* outUrl, size_t outSz) {
    if(!text || !outUrl || outSz < 16) return false;
    const char* p = text;
    while(*p) {
        const char* h1 = strstr(p, "http://");
        const char* h2 = strstr(p, "https://");
        const char* hit = NULL;
        if(h1 && h2) hit = (h1 < h2) ? h1 : h2;
        else hit = h1 ? h1 : h2;
        if(!hit) return false;

        size_t i = 0;
        const char* q = hit;
        while(*q && !isspace((unsigned char)*q) && *q != '"' && *q != '\'' && *q != '<' && *q != '>' && i + 1 < outSz) {
            outUrl[i++] = *q++;
        }
        outUrl[i] = '\0';

        /* Check if path portion (before ? or #) ends with .cia */
        const char* end = outUrl + i;
        const char* qm = strchr(outUrl, '?');
        const char* hs = strchr(outUrl, '#');
        if(qm && qm < end) end = qm;
        if(hs && hs < end) end = hs;
        size_t pathLen = (size_t)(end - outUrl);
        if(pathLen > 11 &&
           end[-4] == '.' &&
           (end[-3] == 'c' || end[-3] == 'C') &&
           (end[-2] == 'i' || end[-2] == 'I') &&
           (end[-1] == 'a' || end[-1] == 'A')) {
            return true;
        }
        p = q;
    }
    return false;
}

static void ls_on_text_message(ls_ctx_t* c, const char* txt) {
    if(!txt || !txt[0]) return;
    char clean[512];
    size_t j = 0;
    for(size_t i = 0; txt[i] && j + 1 < sizeof(clean); i++) {
        char ch = txt[i];
        clean[j++] = (ch == '\r' || ch == '\n') ? ' ' : ch;
    }
    clean[j] = '\0';

    char lmsg[88];
    snprintf(lmsg, sizeof(lmsg), TR(STR_LS_LOG_TEXT_FMT), clean);
    ls_log(c, lmsg);
    sound_play_ok();

    char foundUrl[512];
    if(ls_extract_cia_url(txt, foundUrl, sizeof(foundUrl))) {
        LightLock_Lock(&c->msgLock);
        snprintf(c->pendingUrl, sizeof(c->pendingUrl), "%s", foundUrl);
        c->hasPendingUrl = true;
        LightLock_Unlock(&c->msgLock);
    }
}

typedef struct {
    ls_ctx_t* ctx;
    te_session_t sess;
    bool sessStarted;
    u8* initBuf;
    u32 initLen;
    u32 initCap;
    u8* slotBuf;
    u32 slotIdx;
    u32 slotUsed;
    u32 sessBlk;
    u64 expectedTotal;
    u64 writtenTotal;
    u64 lastTime;
    u32 bytesSince;
    bool failed;
    char fileName[256];
    char errDetail[160];
} ls_pull_t;

static void ls_url_basename(const char* url, char* out, size_t outSz) {
    const char* end = url + strlen(url);
    const char* q = strchr(url, '?');
    const char* h = strchr(url, '#');
    if(q && q < end) end = q;
    if(h && h < end) end = h;
    const char* sl = end;
    while(sl > url && sl[-1] != '/') sl--;
    size_t len = (size_t)(end - sl);
    if(len == 0) { snprintf(out, outSz, "remote.cia"); return; }
    if(len >= outSz) len = outSz - 1;
    memcpy(out, sl, len);
    out[len] = '\0';
}

static bool ls_pull_start_session(ls_pull_t* p) {
    if(p->sessStarted) return true;
    if(p->initLen < LS_CIA_HDR_MIN || *(const u16*)p->initBuf != 0x2020) {
        p->failed = true;
        snprintf(p->errDetail, sizeof(p->errDetail), "%s", TR(STR_ERR_BAD_CIA));
        return false;
    }
    if(!te_session_begin_ex(&p->sess, &p->ctx->tele, p->fileName, p->ctx->saveDir,
                            p->expectedTotal, p->initBuf, p->initLen, true,
                            p->errDetail, sizeof(p->errDetail))) {
        p->failed = true;
        return false;
    }
    p->sessStarted = true;
    p->sessBlk = p->sess.blockSize ? p->sess.blockSize : te_get_block_size();
    p->writtenTotal = p->initLen;
    p->bytesSince = p->initLen;
    p->ctx->tele.processed = p->writtenTotal;
    if(p->ctx->tele.total < p->writtenTotal) p->ctx->tele.total = p->writtenTotal;
    return true;
}

static size_t ls_pull_write_cb(char* ptr, size_t sz, size_t nm, void* ud) {
    ls_pull_t* p = (ls_pull_t*)ud;
    ls_ctx_t* c = p->ctx;
    size_t n = sz * nm;
    if(n == 0) return 0;
    if(!c->running || c->cancelTransfer) {
        p->failed = true;
        snprintf(p->errDetail, sizeof(p->errDetail), "%s", TR(STR_ST_CANCELED));
        return 0;
    }

    const u8* src = (const u8*)ptr;
    size_t rem = n;
    if(!p->sessStarted) {
        size_t need = p->initCap - p->initLen;
        size_t take = (rem < need) ? rem : need;
        memcpy(p->initBuf + p->initLen, src, take);
        p->initLen += (u32)take;
        src += take;
        rem -= take;
        if(p->initLen >= p->initCap) {
            if(!ls_pull_start_session(p)) return 0;
        }
    }

    while(rem > 0) {
        if(!p->slotBuf) {
            if(!te_session_acquire_slot(&p->sess, &p->slotBuf, &p->slotIdx, &c->running, p->errDetail, sizeof(p->errDetail))) {
                p->failed = true;
                return 0;
            }
            p->slotUsed = 0;
        }
        size_t avail = p->sessBlk - p->slotUsed;
        size_t take = (rem < avail) ? rem : avail;
        memcpy(p->slotBuf + p->slotUsed, src, take);
        p->slotUsed += (u32)take;
        src += take;
        rem -= take;
        if(p->slotUsed >= p->sessBlk) {
            if(!te_session_commit_slot(&p->sess, p->slotIdx, p->slotUsed, p->errDetail, sizeof(p->errDetail))) {
                p->failed = true;
                return 0;
            }
            p->writtenTotal += p->slotUsed;
            p->bytesSince += p->slotUsed;
            p->slotBuf = NULL;
            p->slotUsed = 0;
            c->tele.processed = p->writtenTotal;
            if(c->tele.total < p->writtenTotal) c->tele.total = p->writtenTotal;
            u64 now = osGetTime();
            u64 dt = (now >= p->lastTime) ? (now - p->lastTime) : 0;
            if(dt >= 1000 && p->bytesSince >= 128 * 1024) {
                u32 curB = (u32)((u64)p->bytesSince * 1000ULL / dt);
                c->tele.bytesPerSec = curB;
                if((now - c->startMs) >= 2000 && curB <= 4 * 1048576U && curB > c->peakBps) c->peakBps = curB;
                if(now > c->startMs) c->avgBps = (u32)((p->writtenTotal * 1000ULL) / (now - c->startMs));
                p->bytesSince = 0;
                p->lastTime = now;
            }
        }
    }
    return n;
}

static int ls_pull_xfer_cb(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    (void)dlnow; (void)ultotal; (void)ulnow;
    ls_pull_t* p = (ls_pull_t*)clientp;
    if(dltotal > 0) {
        if(p->expectedTotal == 0) p->expectedTotal = (u64)dltotal;
        if(p->ctx->tele.total < (u64)dltotal) p->ctx->tele.total = (u64)dltotal;
    }
    return (!p->ctx->running || p->ctx->cancelTransfer) ? 1 : 0;
}

static void ls_pull_url_cia(ls_ctx_t* c, const char* url) {
    ls_pull_t p;
    memset(&p, 0, sizeof(p));
    p.ctx = c;
    p.initCap = 32 * 1024;
    ls_url_basename(url, p.fileName, sizeof(p.fileName));
    snprintf(p.errDetail, sizeof(p.errDetail), "%s", TR(STR_ST_TRANSFER_FAILED));

    p.initBuf = (u8*)memalign(0x1000, p.initCap);
    if(!p.initBuf) {
        ls_log(c, TR(STR_ERR_OOM));
        sound_play_err();
        return;
    }

    c->cancelTransfer = false;
    c->peakBps = 0; c->avgBps = 0; c->elapsedMs = 0;
    c->startMs = osGetTime();
    p.lastTime = c->startMs;
    snprintf(c->tele.currentFile, sizeof(c->tele.currentFile), "%s", p.fileName);
    snprintf(c->tele.statusText, sizeof(c->tele.statusText), "%s", TR(STR_LS_PULLING_URL));
    c->tele.processed = 0; c->tele.total = 0; c->tele.bytesPerSec = 0;
    c->tele.active = true;

    CURL* curl = curl_easy_init();
    CURLcode cc = CURLE_FAILED_INIT;
    long httpCode = 0;
    if(curl) {
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 20L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, ls_pull_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &p);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ls_pull_xfer_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &p);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        cc = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
        curl_easy_cleanup(curl);
    }

    bool wasCanceled = c->cancelTransfer;
    bool ok = (!wasCanceled && !p.failed && cc == CURLE_OK && httpCode == 200);
    if(ok && !p.sessStarted) ok = ls_pull_start_session(&p);
    if(ok && p.slotBuf && p.slotUsed > 0) {
        if(!te_session_commit_slot(&p.sess, p.slotIdx, p.slotUsed, p.errDetail, sizeof(p.errDetail))) ok = false;
        else { p.writtenTotal += p.slotUsed; c->tele.processed = p.writtenTotal; }
        p.slotBuf = NULL;
    }
    if(p.sessStarted) {
        ok = te_session_end(&p.sess, ok, p.expectedTotal, p.errDetail, sizeof(p.errDetail));
    } else {
        c->tele.active = false;
    }
    free(p.initBuf);
    c->cancelTransfer = false;
    c->elapsedMs = (u32)(osGetTime() - c->startMs);

    char lmsg[88];
    if(ok) {
        snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_ST_IDLE));
        sound_play_ok();
        snprintf(lmsg, sizeof(lmsg), "[%s] %.60s", TR(STR_LS_TAG_URL_CIA), p.fileName);
        ls_log(c, lmsg);
    } else {
        if(!wasCanceled) sound_play_err();
        if(!wasCanceled && httpCode != 200 && httpCode != 0) snprintf(p.errDetail, sizeof(p.errDetail), "HTTP %ld", httpCode);
        snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", wasCanceled ? TR(STR_ST_TRANSFER_CANCELED) : p.errDetail);
        snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", wasCanceled ? TR(STR_TAG_CANCELED) : TR(STR_TAG_FAILED), p.fileName);
        ls_log(c, lmsg);
    }
}

static void san_rel(const char* in, char* out, size_t sz) {
    size_t j = 0;
    for(size_t i = 0; in[i] && j + 1 < sz; i++) {
        char ch = in[i]=='\\' ? '/' : in[i];
        if(ch=='/' && (j==0 || out[j-1]=='/')) continue;
        if(ch=='.' && in[i+1]=='.') { i++; continue; }
        out[j++] = ch;
    }
    out[j] = '\0'; if(!j) snprintf(out, sz, "unnamed.bin");
}
static void send_resp(int sock, int code, const char* st, const char* ct, const char* body) {
    char h[512]; size_t bl = body ? strlen(body) : 0;
    int n = snprintf(h, sizeof(h), "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n", code, st, ct, (unsigned)bl);
    if(n > 0) te_send_all(sock, h, (size_t)n);
    if(body && bl) te_send_all(sock, body, bl);
    shutdown(sock, SHUT_WR);
    svcSleepThread(20 * 1000000LL);
}
static void send_ann_ip(int udp, u32 ipNet, bool ann) {
    char p[512];
    snprintf(p, sizeof(p), "{\"alias\":\"Nintendo 3DS (3DSDrop)\",\"version\":\"2.1\",\"deviceModel\":\"Nintendo 3DS\",\"deviceType\":\"handheld\",\"fingerprint\":\"3ds-3dsdrop-001\",\"port\":%d,\"protocol\":\"http\",\"download\":false,\"announce\":%s}", LS_PORT, ann?"true":"false");
    struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(LS_PORT); a.sin_addr.s_addr = ipNet;
    sendto(udp, p, strlen(p), 0, (struct sockaddr*)&a, sizeof(a));
}
static void broadcast_announce(ls_ctx_t* c, bool ann) {
    if(c->udpSock < 0) return;
    send_ann_ip(c->udpSock, inet_addr(LS_MCAST_ADDR), ann);
    send_ann_ip(c->udpSock, htonl(INADDR_BROADCAST), ann);
    u32 lip = inet_addr(c->ipStr);
    if(lip != INADDR_NONE && lip != 0) {
        send_ann_ip(c->udpSock, (lip & htonl(0xFFFFFF00U)) | htonl(0x000000FFU), ann);
        if(strncmp(c->ipStr, "172.20.10.", 10) == 0) send_ann_ip(c->udpSock, inet_addr("172.20.10.15"), ann);
    }
}
static void get_q(const char* path, const char* k, char* out, size_t sz) {
    out[0] = '\0'; const char* q = strchr(path, '?'); if(!q) return; q++; size_t kl = strlen(k);
    while(*q) {
        if(strncmp(q, k, kl)==0 && q[kl]=='=') { q += kl + 1; size_t i = 0; while(*q && *q!='&' && i+1<sz) out[i++]=*q++; out[i]='\0'; return; }
        q = strchr(q, '&'); if(!q) break; q++;
    }
}

static void handle_client(ls_ctx_t* c, int sock) {
    te_configure_client_socket(sock);
    char hdr[4096]; int hdrLen = 0; char* bodyStart = NULL; u64 t0 = osGetTime();
    while(hdrLen < (int)sizeof(hdr) - 1 && c->running) {
        if(osGetTime() - t0 >= 5000) break;
        int r = recv(sock, (u8*)hdr + hdrLen, sizeof(hdr) - 1 - hdrLen, 0);
        if(r > 0) {
            hdrLen += r; hdr[hdrLen] = '\0';
            if(hdrLen >= 1 && (u8)hdr[0] == 0x16) break;
            bodyStart = strstr(hdr, "\r\n\r\n"); if(bodyStart) break;
        } else if(r == 0) break;
        else if(errno != EAGAIN && errno != EWOULDBLOCK) break;
        else { struct pollfd pfd = { .fd = sock, .events = POLLIN }; poll(&pfd, 1, 50); }
    }
    if(!bodyStart) { close(sock); return; }

    int hdrBytes = (int)(bodyStart - hdr) + 4;
    char method[16] = {0}, path[512] = {0};
    sscanf(hdr, "%15s %511s", method, path);
    u64 contentLen = 0; bool hasCL = http_hdr_get_content_length(hdr, bodyStart, &contentLen), isChunked = http_hdr_is_chunked(hdr, bodyStart);

    int rxCap = (int)settings_get_ls_rx_buf_bytes();
    u8* rxBuf = (u8*)malloc((size_t)rxCap);
    if(!rxBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); close(sock); return; }

    http_stream_t br;
    http_stream_init(&br, sock, &c->running, &c->cancelTransfer, (const u8*)(hdr + hdrBytes), hdrLen - hdrBytes, rxBuf, rxCap, isChunked, hasCL, contentLen);

    const char* infoJson = "{\"alias\":\"Nintendo 3DS (3DSDrop)\",\"version\":\"2.1\",\"deviceModel\":\"Nintendo 3DS\",\"deviceType\":\"handheld\",\"fingerprint\":\"3ds-3dsdrop-001\",\"port\":53317,\"protocol\":\"http\",\"download\":false}";
    if(strncmp(path, "/api/localsend/v2/info", 22)==0 || strncmp(path, "/api/localsend/v2/register", 26)==0) {
        u8 drain[512]; while((hasCL || isChunked) && !br.eof && !br.err && c->running) { if(http_stream_read(&br, drain, sizeof(drain)) <= 0) break; }
        send_resp(sock, 200, "OK", "application/json", infoJson); free(rxBuf); close(sock); return;
    }
    if(strncmp(path, "/api/localsend/v2/cancel", 24)==0) {
        c->batchPending = 0;
        snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_ST_PEER_CANCELED));
        ls_log(c, TR(STR_LOG_PEER_CANCEL_STOP));
        send_resp(sock, 200, "OK", "application/json", "{}"); free(rxBuf); close(sock); return;
    }
    if(strncmp(path, "/api/localsend/v2/prepare-upload", 32)==0) {
        if(hasCL && contentLen > 256 * 1024) { send_resp(sock, 413, "Payload Too Large", "text/plain", "JSON too large"); free(rxBuf); close(sock); return; }
        size_t cap = hasCL ? (size_t)contentLen + 1 : 65536;
        char* jbuf = (char*)calloc(1, cap);
        if(!jbuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
        size_t used = 0;
        while(used + 1 < cap && c->running) { int n = http_stream_read(&br, (u8*)jbuf + used, (u32)(cap - 1 - used)); if(n > 0) used += (size_t)n; else break; }
        jbuf[used] = '\0';
        json_error_t jerr; json_t* root = json_loads(jbuf, 0, &jerr); free(jbuf);
        if(!root) { send_resp(sock, 400, "Bad Request", "text/plain", "Invalid JSON"); free(rxBuf); close(sock); return; }
        c->fileCount = 0; json_t* filesObj = json_object_get(root, "files"); json_t* respFiles = json_object();
        const char* key; json_t* val;
        json_object_foreach(filesObj, key, val) {
            if(c->fileCount >= LS_MAX_FILES) break;
            ls_file_t* f = &c->files[c->fileCount];
            memset(f, 0, sizeof(*f));
            snprintf(f->id, sizeof(f->id), "%s", key);
            const char* fn = json_string_value(json_object_get(val, "fileName"));
            const char* ft = json_string_value(json_object_get(val, "fileType"));
            const char* pv = json_string_value(json_object_get(val, "preview"));
            san_rel(fn ? fn : key, f->name, sizeof(f->name));
            f->size = (u64)json_integer_value(json_object_get(val, "size"));
            f->isText = (ft && (strncasecmp(ft, "text/", 5) == 0 || strcasecmp(ft, "text") == 0));
            if(pv && pv[0]) snprintf(f->preview, sizeof(f->preview), "%s", pv);
            if(f->isText && f->preview[0]) {
                ls_on_text_message(c, f->preview);
                f->textHandled = true;
            }
            snprintf(f->token, sizeof(f->token), "tok-%d", c->fileCount);
            json_object_set_new(respFiles, f->id, json_string(f->token));
            c->fileCount++;
        }
        json_t* resp = json_object();
        json_object_set_new(resp, "sessionId", json_string("3ds-lite-session"));
        json_object_set_new(resp, "files", respFiles);
        c->batchPending = c->fileCount; c->batchLastMs = osGetTime();
        char* rs = json_dumps(resp, JSON_COMPACT);
        send_resp(sock, 200, "OK", "application/json", rs);
        free(rs); json_decref(resp); json_decref(root); free(rxBuf); close(sock); return;
    }
    if(strncmp(path, "/api/localsend/v2/upload", 24)==0) {
        char fileId[64]; get_q(path, "fileId", fileId, sizeof(fileId));
        ls_file_t* target = NULL;
        for(int i = 0; i < c->fileCount; i++) if(strcmp(c->files[i].id, fileId)==0) { target = &c->files[i]; break; }
        if(!target) { send_resp(sock, 404, "Not Found", "text/plain", "Unknown fileId"); free(rxBuf); close(sock); return; }

        if(target->isText) {
            char tbuf[4096];
            size_t tlen = 0;
            while(tlen + 1 < sizeof(tbuf) && c->running) {
                int r = http_stream_read(&br, (u8*)tbuf + tlen, (u32)(sizeof(tbuf) - 1 - tlen));
                if(r > 0) tlen += (size_t)r;
                else break;
            }
            tbuf[tlen] = '\0';
            if(tlen > 0 && !(target->textHandled && strcmp(target->preview, tbuf) == 0)) {
                ls_on_text_message(c, tbuf);
            }
            if(c->batchPending > 0) c->batchPending--;
            c->batchLastMs = osGetTime();
            send_resp(sock, 200, "OK", "text/plain", "");
            free(rxBuf); close(sock); return;
        }

        c->cancelTransfer = false;
        u64 totalSize = hasCL ? contentLen : target->size;
        bool isCia = c->ciaInstallMode && cia_ends_with_ext(target->name), ok = true, peerCanceled = false;
        u8* initBuf = NULL; u32 initLen = 0; char errDetail[160];
        snprintf(errDetail, sizeof(errDetail), "%s", TR(STR_ST_TRANSFER_FAILED));

        u32 reqBlk = te_get_block_size();
        u32 initCap = 32 * 1024;
        u64 initRecvTicks = 0;
        if(isCia) {
            initBuf = (u8*)memalign(0x1000, initCap);
            if(!initBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
            while(initLen < initCap && c->running) {
                u64 _rk0 = svcGetSystemTick();
                int r = http_stream_read(&br, initBuf + initLen, initCap - initLen);
                initRecvTicks += (svcGetSystemTick() - _rk0);
                if(r > 0) initLen += (u32)r; else if(r == 0) break;
                else { ok = false; snprintf(errDetail, sizeof(errDetail), "Recv CIA hdr failed"); break; }
            }
            if(ok && (initLen < LS_CIA_HDR_MIN || *(u16*)initBuf != 0x2020)) {
                ok = false; snprintf(errDetail, sizeof(errDetail), "Bad CIA magic (%02X %02X)", initBuf[0], initBuf[1]);
            }
        }

        c->peakBps = 0; c->avgBps = 0; c->tele.processed = 0; c->tele.total = 0; c->tele.bytesPerSec = 0; c->elapsedMs = 0; c->startMs = osGetTime();
        te_session_t sess = {0};
        if(ok) ok = te_session_begin_ex(&sess, &c->tele, target->name, c->saveDir, totalSize, initBuf, initLen, isCia, errDetail, sizeof(errDetail));
        if(ok) c->tele.recvTicks += initRecvTicks;
        free(initBuf);

        u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;
       
        u64 writtenTotal = initLen, lastTime = c->startMs; u32 bytesSince = initLen;
        while(ok && c->running && !c->cancelTransfer) {
            u8* slotBuf = NULL; u32 slotIdx = 0;
            if(c->cancelTransfer) { ok = false; snprintf(errDetail, sizeof(errDetail), "%s", TR(STR_ST_CANCELED)); break; }
            if(!te_session_acquire_slot(&sess, &slotBuf, &slotIdx, &c->running, errDetail, sizeof(errDetail))) { ok = false; snprintf(errDetail, sizeof(errDetail), "%s", c->cancelTransfer ? TR(STR_ST_CANCELED) : TR(STR_ST_QUEUE_ERR)); break; }
            u32 chunkLen = 0; bool hitEof = false;
            while(chunkLen < sessBlk && c->running && !c->cancelTransfer) {
                u64 _rk0 = svcGetSystemTick();
                int r = http_stream_read(&br, slotBuf + chunkLen, sessBlk - chunkLen);
                c->tele.recvTicks += (svcGetSystemTick() - _rk0);
                if(r > 0) chunkLen += (u32)r; else if(r == 0) { hitEof = true; break; }
                else {
                    ok = false;
                    bool peerStop = (!c->cancelTransfer && (errno == ECONNRESET || errno == EPIPE || errno == ECONNABORTED));
                    if(peerStop) peerCanceled = true;
                    if(c->cancelTransfer) snprintf(errDetail, sizeof(errDetail), "%s", TR(STR_ST_CANCELED));
                    else if(peerStop) snprintf(errDetail, sizeof(errDetail), "%s", TR(STR_ST_PEER_CANCELED));
                    else snprintf(errDetail, sizeof(errDetail), TR(STR_ST_READ_ERR_FMT), errno);
                    break;
                }
            }
            if(!ok) break;
            if(chunkLen == 0) {
                if(hitEof) {
                    if(hasCL && contentLen > 0 && writtenTotal < contentLen) {
                        ok = false;
                        peerCanceled = true;
                        snprintf(errDetail, sizeof(errDetail), "%s", TR(STR_ST_PEER_CANCELED));
                    }
                    break;
                }
                continue;
            }
            if(!te_session_commit_slot(&sess, slotIdx, chunkLen, errDetail, sizeof(errDetail))) { ok = false; break; }
            writtenTotal += chunkLen; c->tele.processed = writtenTotal;
            if(c->tele.total < writtenTotal) c->tele.total = writtenTotal;
            bytesSince += chunkLen;
            u64 now = osGetTime();
            u64 dtMs = (now >= lastTime) ? (now - lastTime) : 0;
            if(dtMs >= 1000 && bytesSince >= 256 * 1024) {
                u32 curB = (u32)((u64)bytesSince * 1000ULL / dtMs);
                c->tele.bytesPerSec = curB;
                if((now - c->startMs) >= 2000 && curB <= 4 * 1048576U && curB > c->peakBps) c->peakBps = curB;
                if(now > c->startMs) c->avgBps = (u32)((writtenTotal * 1000ULL) / (now - c->startMs));
                bytesSince = 0; lastTime = now;
            }
        }
        bool wasCanceled = c->cancelTransfer;
        c->cancelTransfer = false;
        if(sess.tele) ok = te_session_end(&sess, ok, totalSize, errDetail, sizeof(errDetail));
        if(ok && c->batchPending > 0) c->batchPending--; else if(!ok) c->batchPending = 0;
        c->batchLastMs = osGetTime();
        c->elapsedMs = (u32)(osGetTime() - c->startMs);
        free(rxBuf);
        char lmsg[88];
        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), TR(STR_LOG_DEGRADE_FMT), c->tele.degradeReport); ls_log(c, lmsg); }
        if(g_settings.netPerfDebug) {
            snprintf(lmsg, sizeof(lmsg), TR(STR_LOG_PERF_FMT),
                c->elapsedMs / 1000.0,
                (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
            ls_log(c, lmsg);
        }
        if(ok) {
            send_resp(sock, 200, "OK", "text/plain", "");
            snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_ST_IDLE));
            sound_play_ok();
            snprintf(lmsg, sizeof(lmsg), "[%s] %.60s", isCia ? TR(STR_TAG_INSTALL_CIA) : TR(STR_TAG_SAVE_FILE), target->name);
            ls_log(c, lmsg);
        } else {
            bool isPeer = (!wasCanceled && peerCanceled);
            if(!wasCanceled) sound_play_err();
            send_resp(sock, 500, "Internal Server Error", "text/plain", errDetail);
            snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", wasCanceled ? TR(STR_ST_TRANSFER_CANCELED) : errDetail);
            snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", wasCanceled ? TR(STR_TAG_CANCELED) : (isPeer ? TR(STR_TAG_PEER_CANCEL) : TR(STR_TAG_FAILED)), target->name);
            ls_log(c, lmsg);
        }
        close(sock); return;
    }
    send_resp(sock, 404, "Not Found", "text/plain", "Not Found"); free(rxBuf); close(sock);
}

static void worker_fn(void* arg) {
    ls_ctx_t* c = (ls_ctx_t*)arg; u64 lastAnn = 0;
    broadcast_announce(c, true); lastAnn = osGetTime();
    while(c->running) {
        u64 now = osGetTime();
        if(c->batchPending > 0 && !c->tele.active && (now - c->batchLastMs >= 15000)) c->batchPending = 0;
        bool udpPaused = c->tele.active || (c->batchPending > 0);
        if(!udpPaused) {
            if(c->udpSock >= 0) {
                char rx[512]; struct sockaddr_in from; socklen_t fl = sizeof(from);
                while(recvfrom(c->udpSock, rx, sizeof(rx)-1, 0, (struct sockaddr*)&from, &fl) > 0) {
                    const char* fip = inet_ntoa(from.sin_addr);
                    if(strcmp(fip, c->ipStr)!=0 && strcmp(fip, "0.0.0.0")!=0) send_ann_ip(c->udpSock, from.sin_addr.s_addr, false);
                    fl = sizeof(from);
                }
            }
            if(now - lastAnn >= 1500) { broadcast_announce(c, true); lastAnn = now; }
        }
        if(c->pullRequested && !c->tele.active) {
            char reqUrl[512];
            LightLock_Lock(&c->msgLock);
            snprintf(reqUrl, sizeof(reqUrl), "%s", c->pullUrl);
            c->pullRequested = false;
            LightLock_Unlock(&c->msgLock);
            if(reqUrl[0]) ls_pull_url_cia(c, reqUrl);
            continue;
        }
        if(c->tcpSock >= 0) { struct sockaddr_in ca; socklen_t cl = sizeof(ca); int cs = accept(c->tcpSock, (struct sockaddr*)&ca, &cl); if(cs >= 0) { handle_client(c, cs); continue; } }
        svcSleepThread(15 * 1000 * 1000LL);
    }
}

void localsend_srv_run(const char* ipStr) {
    ls_ctx_t* c = (ls_ctx_t*)calloc(1, sizeof(ls_ctx_t)); if(!c) return;
    net_log_init(&c->log);
    LightLock_Init(&c->msgLock);
    c->running = true; c->ciaInstallMode = (g_settings.ciaInstallMode != 0); c->tcpSock = c->udpSock = -1;
    snprintf(c->ipStr, sizeof(c->ipStr), "%s", ipStr);
    snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_LS_WAIT));
    dir_picker_load_current(c->saveDir, sizeof(c->saveDir));

    c->tcpSock = socket(AF_INET, SOCK_STREAM, 0);
    if(c->tcpSock >= 0) {
        te_configure_listen_socket(c->tcpSock);
        struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(LS_PORT); a.sin_addr.s_addr = INADDR_ANY;
        if(bind(c->tcpSock, (struct sockaddr*)&a, sizeof(a)) == 0) listen(c->tcpSock, 4);
        else { close(c->tcpSock); c->tcpSock = -1; snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_LS_BIND_FAIL)); }
    }
    c->udpSock = socket(AF_INET, SOCK_DGRAM, 0);
    if(c->udpSock >= 0) {
        int yes = 1, ttl = 2;
        fcntl(c->udpSock, F_SETFL, fcntl(c->udpSock, F_GETFL, 0) | O_NONBLOCK);
        setsockopt(c->udpSock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        setsockopt(c->udpSock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
        setsockopt(c->udpSock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        struct sockaddr_in ua = {0}; ua.sin_family = AF_INET; ua.sin_port = htons(LS_PORT); ua.sin_addr.s_addr = INADDR_ANY;
        bind(c->udpSock, (struct sockaddr*)&ua, sizeof(ua));
        struct ip_mreq mr = {0}; mr.imr_multiaddr.s_addr = inet_addr(LS_MCAST_ADDR); mr.imr_interface.s_addr = htonl(INADDR_ANY);
        setsockopt(c->udpSock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mr, sizeof(mr));
    }

    int core = 1; bool n3ds = false;
    if(R_SUCCEEDED(APT_CheckNew3DS(&n3ds)) && n3ds) core = 2;
    c->worker = threadCreate(worker_fn, c, 0x10000, 0x18, core, false);
    if(!c->worker && core == 2) c->worker = threadCreate(worker_fn, c, 0x10000, 0x18, 1, false);

    bool needDraw = true, prevAct = false, prevPrompt = false;
    u64 prevP = ~0ULL, prevS = ~0ULL, lastDraw = 0; u32 prevLog = ~0U;
    char prevF[256] = {0}, prevSt[160] = {0}, prevId[160] = {0};
    while(aptMainLoop()) {
        hidScanInput(); u32 down = hidKeysDown(), held = hidKeysHeld();
        if(lcd_power_handle_wake(down, held)) { down = 0; needDraw = true; }
        if(prevAct && !c->tele.active) { lcd_power_wake(); needDraw = true; }
        bool showUrlPrompt = (!c->tele.active && c->hasPendingUrl);
        if(showUrlPrompt && !prevPrompt) { lcd_power_wake(); needDraw = true; }
        prevPrompt = showUrlPrompt;

        if(showUrlPrompt) {
            if(down & KEY_A) {
                LightLock_Lock(&c->msgLock);
                snprintf(c->pullUrl, sizeof(c->pullUrl), "%s", c->pendingUrl);
                c->hasPendingUrl = false;
                c->pullRequested = true;
                LightLock_Unlock(&c->msgLock);
                needDraw = true;
                down = 0;
            } else if(down & KEY_B) {
                LightLock_Lock(&c->msgLock);
                c->hasPendingUrl = false;
                c->pendingUrl[0] = '\0';
                LightLock_Unlock(&c->msgLock);
                needDraw = true;
                down = 0;
            }
        }
        if(down & KEY_L) { lcd_power_toggle(); if(!lcd_power_is_off()) needDraw = true; down = 0; }
        if(down & KEY_START) break;
        if(down & KEY_B) {
            if(c->tele.active && !c->cancelTransfer) { c->cancelTransfer = true; needDraw = true; }
            else if(!c->tele.active) break;
        }
        if(!c->tele.active && !showUrlPrompt) {
            if(down & KEY_Y) { c->ciaInstallMode = !c->ciaInstallMode; g_settings.ciaInstallMode = c->ciaInstallMode ? 1 : 0; settings_save(); ls_log(c, c->ciaInstallMode ? TR(STR_LOG_MODE_AUTO) : TR(STR_LOG_MODE_SAVE)); needDraw = true; }
            else if(down & KEY_X) { dir_picker_run(c->saveDir, sizeof(c->saveDir)); needDraw = true; }
            else if(down & KEY_SELECT) {
                settings_menu_run();
                if(c->log.count == 0) snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", c->tcpSock >= 0 ? TR(STR_LS_WAIT) : TR(STR_LS_BIND_FAIL));
                needDraw = true;
            }
        }
        u64 nowMs = osGetTime();
        if(down || c->tele.active != prevAct || c->log.seq != prevLog || strcmp(c->tele.currentFile, prevF) != 0 || strcmp(c->tele.statusText, prevSt) != 0 || strcmp(c->idleStatus, prevId) != 0) needDraw = true;
        else if((c->tele.processed != prevP || c->tele.bytesPerSec != prevS) && (nowMs - lastDraw >= 1000)) needDraw = true;
        if(needDraw && !lcd_power_is_off()) {
            u64 _dk0 = svcGetSystemTick();
            needDraw = false; lastDraw = nowMs;
            prevAct = c->tele.active; prevP = c->tele.processed; prevS = c->tele.bytesPerSec; prevLog = c->log.seq;
            snprintf(prevF, sizeof(prevF), "%s", c->tele.currentFile);
            snprintf(prevSt, sizeof(prevSt), "%s", c->tele.statusText);
            snprintf(prevId, sizeof(prevId), "%s", c->idleStatus);
            char l1[320], l2[256];
            snprintf(l1, sizeof(l1), TR(STR_LS_ADDR_FMT), c->ipStr, LS_PORT, c->saveDir);
            snprintf(l2, sizeof(l2), TR(STR_LS_STATE_FMT), c->tele.active ? c->tele.statusText : c->idleStatus, c->ciaInstallMode ? TR(STR_CIA_MODE_AUTO) : TR(STR_CIA_MODE_SAVE));
            if(ui_frame_begin()) {
                net_ui_draw_top(TR(STR_LS_TITLE), RGB8(32, 82, 136), l1, l2, &c->tele, c->peakBps, c->avgBps, c->startMs, c->elapsedMs, NULL);
                net_ui_draw_bottom(&c->log, RGB8(140, 190, 255), TR(STR_LS_HINT));
                if(showUrlPrompt) {
                    char urlSnap[512];
                    LightLock_Lock(&c->msgLock);
                    snprintf(urlSnap, sizeof(urlSnap), "%s", c->pendingUrl);
                    LightLock_Unlock(&c->msgLock);
                    fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGBA8(8, 12, 20, 185));
                    fb_fill_rect(GFX_BOTTOM, 14, 52, 292, 136, RGB8(28, 34, 48));
                    fb_draw_rect_outline(GFX_BOTTOM, 14, 52, 292, 136, RGB8(59, 130, 246));
                    font12_draw_text(GFX_BOTTOM, 24, 62, 272, RGB8(147, 197, 253), TR(STR_LS_URL_TITLE));
                    font12_draw_text(GFX_BOTTOM, 24, 84, 272, RGB8(230, 236, 245), urlSnap);
                    font12_draw_text(GFX_BOTTOM, 24, 162, 272, RGB8(134, 239, 172), TR(STR_LS_URL_HINT));
                }
                ui_frame_end();
            }
            if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);
        } else {
            prevAct = c->tele.active;
            gspWaitForVBlank();
        }
    }
    lcd_power_wake();
    c->running = false;
    if(c->tcpSock >= 0) { close(c->tcpSock); c->tcpSock = -1; }
    if(c->udpSock >= 0) { close(c->udpSock); c->udpSock = -1; }
    if(c->worker) { threadJoin(c->worker, U64_MAX); threadFree(c->worker); }
    free(c);
}
