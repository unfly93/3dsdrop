#include "web_srv.h"
#include "app_i18n.h"
#include "cia_install.h"
#include "ctr_err.h"
#include "lcd_power.h"
#include "qrencode.h"
#include "sound.h"
#include "version.h"
#include "font12.h"
#include "transfer_engine.h"
#include "net_ui.h"
#include "settings.h"
#include <arpa/inet.h>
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
#include <unistd.h>

#define WEB_PORT 8080
#define WEB_SEND_CHUNK (32 * 1024)
#define WEB_FIRST_BYTE_MS 1500
#define WEB_KEEPALIVE_MS 15000
#define WEB_IDLE_MS 30000

typedef struct {
    volatile bool running;
    volatile bool cancelTransfer;
    Thread worker;
    int tcpSock;
    char ipStr[32];
    char idleStatus[160];
    char lastReq[160];
    net_log_t log;
    u32 peakBps, avgBps, elapsedMs; u64 startMs;
    FS_Archive sdmcArch;
    te_telemetry_t tele;

    LightLock opLock;
    volatile bool remoteInstalling;
    volatile bool remoteInstallOk;
    volatile bool remoteInstallDone;
    Thread installThread;
    char remoteInstallPath[512];
    char remoteInstallErr[160];
} web_ctx_t;

static void web_log(web_ctx_t* c, const char* msg) { net_log_add(&c->log, msg); }

static bool web_is_busy(const web_ctx_t* c) {
    return c->tele.active || c->remoteInstalling;
}

static const char* web_mime_for_path(const char* p) {
    if(!p) return "application/octet-stream";
    const char* dot = strrchr(p, '.');
    if(!dot) return "application/octet-stream";
    if(strcasecmp(dot, ".png") == 0) return "image/png";
    if(strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
    if(strcasecmp(dot, ".gif") == 0) return "image/gif";
    if(strcasecmp(dot, ".webp") == 0) return "image/webp";
    if(strcasecmp(dot, ".bmp") == 0) return "image/bmp";
    return "application/octet-stream";
}

static void sock_close_gentle(int sock) {
    if(sock >= 0) {
        shutdown(sock, SHUT_WR);
        u64 t0 = osGetTime();
        char drain[64];
        while(osGetTime() - t0 < 50) {
            struct pollfd pfd = { .fd = sock, .events = POLLIN };
            int r = poll(&pfd, 1, 10);
            if(r > 0) {
                if(recv(sock, drain, sizeof(drain), 0) <= 0) break;
            } else if(r < 0) break;
        }
        close(sock);
    }
}

static bool sock_wait(int sock, short events, int timeoutMs, volatile bool* running, volatile bool* cancelFlag) {
    u64 start = osGetTime();
    while(*running) {
        if(cancelFlag && *cancelFlag) return false;
        int w = 50;
        if(timeoutMs > 0) {
            u64 el = osGetTime() - start;
            if(el >= (u64)timeoutMs) return false;
            int rem = (int)((u64)timeoutMs - el);
            if(rem < w) w = rem;
        }
        struct pollfd p = { .fd = sock, .events = events, .revents = 0 };
        int r = poll(&p, 1, w);
        if(r > 0) return (p.revents & (events | POLLHUP | POLLERR)) != 0;
        if(r < 0 && errno != EINTR) return false;
    }
    return false;
}

static int sock_recv_timeout(int sock, void* dst, size_t len, int timeoutMs, volatile bool* running, volatile bool* cancelFlag) {
    size_t maxChunk = te_get_sock_buf_size();
    if(len > maxChunk) len = maxChunk;
    u64 deadline = osGetTime() + (u64)timeoutMs;
    for(;;) {
        if(!*running || (cancelFlag && *cancelFlag)) { errno = ECANCELED; return -1; }
        ssize_t n = recv(sock, dst, len, 0);
        if(n > 0) return (int)n;
        if(n == 0) return 0;
        if(errno == EINTR) continue;
        if(errno != EAGAIN && errno != EWOULDBLOCK) return -1;
        s64 rem = (s64)deadline - (s64)osGetTime();
        if(rem <= 0) { errno = ETIMEDOUT; return -1; }
        struct pollfd p = { .fd = sock, .events = POLLIN, .revents = 0 };
        int r = poll(&p, 1, rem > 50 ? 50 : (int)rem);
        if(r < 0 && errno != EINTR) return -1;
    }
}

static bool sock_send_all(int sock, const void* data, size_t len, volatile bool* running, volatile bool* cancelFlag) {
    const u8* p = (const u8*)data;
    size_t left = len;
    while(left > 0 && *running) {
        if(cancelFlag && *cancelFlag) return false;
        if(!sock_wait(sock, POLLOUT, WEB_IDLE_MS, running, cancelFlag)) return false;
        size_t chunk = left > WEB_SEND_CHUNK ? WEB_SEND_CHUNK : left;
        ssize_t w = send(sock, p, chunk, 0);
        if(w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if(w <= 0) return false;
        p += (size_t)w;
        left -= (size_t)w;
    }
    return left == 0;
}

static int hval(char c) {
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if(c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void udec(const char* src, char* dst, size_t sz) {
    size_t j = 0;
    for(size_t i = 0; src[i] && j + 1 < sz; i++) {
        if(src[i] == '%' && src[i+1] && src[i+2]) {
            int a = hval(src[i+1]), b = hval(src[i+2]);
            if(a >= 0 && b >= 0) { dst[j++] = (char)((a << 4) | b); i += 2; continue; }
        } else if(src[i] == '+') { dst[j++] = ' '; continue; }
        dst[j++] = src[i];
    }
    dst[j] = '\0';
}

static void get_qdec(const char* url, const char* key, char* out, size_t sz) {
    out[0] = '\0';
    const char* q = strchr(url, '?');
    if(!q) return;
    q++;
    size_t kl = strlen(key);
    while(*q) {
        if(strncmp(q, key, kl) == 0 && q[kl] == '=') {
            q += kl + 1;
            char raw[512];
            size_t i = 0;
            while(*q && *q != '&' && i + 1 < sizeof(raw)) raw[i++] = *q++;
            raw[i] = '\0';
            udec(raw, out, sz);
            return;
        }
        q = strchr(q, '&');
        if(!q) break;
        q++;
    }
}

static void san_sd(const char* in, char* out, size_t sz) {
    char tmp[512];
    size_t j = 0;
    tmp[j++] = '/';
    for(size_t i = 0; in[i] && j + 1 < sizeof(tmp); i++) {
        char ch = in[i] == '\\' ? '/' : in[i];
        if(ch == '/' && tmp[j-1] == '/') continue;
        if(ch == '.' && in[i+1] == '.') { i++; continue; }
        tmp[j++] = ch;
    }
    while(j > 1 && tmp[j-1] == '/') j--;
    tmp[j] = '\0';
    snprintf(out, sz, "%s", tmp);
}

static bool sock_wait_keepalive(int clientSock, int listenSock, int timeoutMs, volatile bool* running) {
    u64 start = osGetTime();
    while(*running) {
        u64 el = osGetTime() - start;
        if(el >= (u64)timeoutMs) return false;
        int w = 50;
        int rem = (int)((u64)timeoutMs - el);
        if(rem < w) w = rem;
        struct pollfd pfds[2];
        int nfds = 1;
        pfds[0].fd = clientSock; pfds[0].events = POLLIN; pfds[0].revents = 0;
        if(listenSock >= 0) {
            pfds[1].fd = listenSock; pfds[1].events = POLLIN; pfds[1].revents = 0;
            nfds = 2;
        }
        int r = poll(pfds, (nfds_t)nfds, w);
        if(r > 0) {
            if(pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) return true;
            if(nfds == 2 && (pfds[1].revents & POLLIN)) return false;
        } else if(r < 0 && errno != EINTR) {
            return false;
        }
    }
    return false;
}

static bool send_r_ex(web_ctx_t* c, int sock, int code, const char* st, const char* ct, const void* body, size_t blen, bool keepAlive) {
    char h[512];
    int n = snprintf(h, sizeof(h),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %u\r\n"
        "Cache-Control: no-store\r\n"
        "%s\r\n",
        code, st, ct, (unsigned)blen,
        keepAlive ? "Connection: keep-alive\r\nKeep-Alive: timeout=15, max=100\r\n" : "Connection: close\r\n");
    if(n <= 0 || !sock_send_all(sock, h, (size_t)n, &c->running, NULL)) return false;
    if(body && blen > 0 && !sock_send_all(sock, body, blen, &c->running, NULL)) return false;
    return true;
}

static bool send_romfs(web_ctx_t* c, int sock, const char* path, const char* ct, bool cache, bool keepAlive) {
    FILE* fp = fopen(path, "rb");
    if(!fp) { send_r_ex(c, sock, 404, "Not Found", "text/plain", "Not Found", 9, keepAlive); return true; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if(sz < 0) { fclose(fp); send_r_ex(c, sock, 500, "Error", "text/plain", "Err", 3, false); return false; }
    char h[512];
    int n = snprintf(h, sizeof(h),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %ld\r\n"
        "Cache-Control: %s\r\n"
        "%s\r\n",
        ct, sz, cache ? "max-age=3600" : "no-store",
        keepAlive ? "Connection: keep-alive\r\nKeep-Alive: timeout=15, max=100\r\n" : "Connection: close\r\n");
    bool ok = (n > 0 && sock_send_all(sock, h, (size_t)n, &c->running, NULL));
    if(ok) {
        u8* buf = (u8*)malloc(32 * 1024);
        if(buf) {
            size_t r;
            long sent = 0;
            while(c->running && (r = fread(buf, 1, 32 * 1024, fp)) > 0) {
                if(!sock_send_all(sock, buf, r, &c->running, NULL)) { ok = false; break; }
                sent += (long)r;
            }
            if(sent != sz) ok = false;
            free(buf);
        } else {
            ok = false;
        }
    }
    fclose(fp);
    return ok;
}

static Result make_u16(FS_Path* fsp, u16* buf, size_t cap, const char* utf8) {
    size_t len = strlen(utf8);
    if(len + 1 > cap) return -1;
    ssize_t u16l = utf8_to_utf16(buf, (const uint8_t*)utf8, len);
    if(u16l < 0 || (size_t)u16l + 1 > cap) return -2;
    buf[u16l] = 0;
    fsp->type = PATH_UTF16;
    fsp->size = ((u32)u16l + 1) * sizeof(u16);
    fsp->data = buf;
    return 0;
}

static void web_remote_install_fn(void* arg) {
    web_ctx_t* c = (web_ctx_t*)arg;
    char path[512];
    LightLock_Lock(&c->opLock);
    snprintf(path, sizeof(path), "%s", c->remoteInstallPath);
    LightLock_Unlock(&c->opLock);
    const char* base = strrchr(path, '/');
    base = (base && base[1]) ? (base + 1) : path;

    char err[160] = {0};
    bool ok = false, canceled = false;
    FS_Archive arch = 0;
    Handle fh = 0, amh = 0;
    u64 fsz = 0, tid = 0, off = 0;
    c->startMs = 0;

    u32 blkSz = 256 * 1024;
    u8* buf = (u8*)memalign(0x1000, blkSz);
    if(!buf) { blkSz = 128 * 1024; buf = (u8*)memalign(0x1000, blkSz); }
    if(!buf) {
        snprintf(err, sizeof(err), "%s", TR(STR_ERR_OOM));
        goto done;
    }

    u16 u16b[512]; FS_Path fsp;
    Result r = FSUSER_OpenArchive(&arch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""));
    if(R_FAILED(r) || R_FAILED(r = make_u16(&fsp, u16b, 512, path)) ||
       R_FAILED(r = FSUSER_OpenFile(&fh, arch, fsp, FS_OPEN_READ, 0)) ||
       R_FAILED(r = FSFILE_GetSize(fh, &fsz))) {
        ctr_err_format(r, TR(STR_ERR_OPEN_PREFIX), err, sizeof(err));
        goto done;
    }

    u32 initWant = (fsz < blkSz) ? (u32)fsz : blkSz;
    u32 got = 0;
    r = FSFILE_Read(fh, &got, 0, buf, initWant);
    if(R_FAILED(r) || got == 0) {
        ctr_err_format(r, TR(STR_ERR_FIRST_READ_PREFIX), err, sizeof(err));
        goto done;
    }

    if(R_FAILED(cia_prepare_and_start_ex(buf, got, fsz, &tid, &amh, err, sizeof(err)))) {
        goto done;
    }

    aptSetSleepAllowed(false);
    c->cancelTransfer = false;
    c->peakBps = 0; c->avgBps = 0; c->elapsedMs = 0;
    c->startMs = osGetTime();
    snprintf(c->tele.currentFile, sizeof(c->tele.currentFile), "%s", base);
    snprintf(c->tele.statusText, sizeof(c->tele.statusText), "%s", TR(STR_WEB_ST_REMOTE_INST));
    c->tele.degradeReport[0] = '\0';
    c->tele.processed = 0; c->tele.total = fsz; c->tele.bytesPerSec = 0;
    c->tele.queueUsed = 0; c->tele.queueSlots = 0; c->tele.waitFullCount = 0;
    c->tele.active = true;

    ok = true;
    u64 tLast = c->startMs;
    u32 bSince = 0;
    while(ok && off < fsz && c->running) {
        if(c->cancelTransfer) {
            ok = false; canceled = true;
            snprintf(err, sizeof(err), "%s", TR(STR_ST_CANCELED));
            break;
        }
        u32 wr = 0;
        Result wrRes = FSFILE_Write(amh, &wr, off, buf, got, 0);
        if(R_FAILED(wrRes) || wr != got) {
            ok = false;
            ctr_err_format(wrRes, TR(STR_ERR_WRITE_PREFIX), err, sizeof(err));
            break;
        }
        off += wr;
        bSince += wr;
        c->tele.processed = off;
        u64 now = osGetTime();
        u64 dt = (now >= tLast) ? (now - tLast) : 0;
        if(dt >= 1000 && bSince >= 128 * 1024) {
            u32 curB = (u32)((u64)bSince * 1000ULL / dt);
            c->tele.bytesPerSec = curB;
            if((now - c->startMs) >= 2000 && curB <= 8 * 1048576U && curB > c->peakBps) c->peakBps = curB;
            if(now > c->startMs) c->avgBps = (u32)((off * 1000ULL) / (now - c->startMs));
            bSince = 0; tLast = now;
        }
        if(off >= fsz) break;
        u32 want = ((fsz - off) < blkSz) ? (u32)(fsz - off) : blkSz;
        Result rdRes = FSFILE_Read(fh, &got, off, buf, want);
        if(R_FAILED(rdRes) || got == 0) {
            ok = false;
            ctr_err_format(rdRes, TR(STR_ERR_READ_PREFIX), err, sizeof(err));
            break;
        }
    }

    if(ok) {
        snprintf(c->tele.statusText, sizeof(c->tele.statusText), "%s", TR(STR_CB_STAGE_FINISHING));
        if(R_FAILED(cia_finish_and_seed(amh, tid, err, sizeof(err)))) ok = false;
        else c->tele.installedCount++;
    } else {
        AM_CancelCIAInstall(amh);
    }
    aptSetSleepAllowed(true);

done:
    if(fh) FSFILE_Close(fh);
    if(arch) FSUSER_CloseArchive(arch);
    free(buf);
    c->elapsedMs = (c->startMs > 0) ? (u32)(osGetTime() - c->startMs) : 0;
    c->tele.active = false;
    c->cancelTransfer = false;

    char lmsg[88];
    if(ok) {
        snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_ST_IDLE));
        snprintf(lmsg, sizeof(lmsg), TR(STR_WEB_LOG_REMOTE_INST_FMT), base);
        web_log(c, lmsg);
        sound_play_ok();
    } else {
        snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", canceled ? TR(STR_ST_TRANSFER_CANCELED) : err);
        snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", canceled ? TR(STR_TAG_CANCELED) : TR(STR_TAG_FAILED), base);
        web_log(c, lmsg);
        if(!canceled) sound_play_err();
    }

    LightLock_Lock(&c->opLock);
    c->remoteInstallOk = ok;
    snprintf(c->remoteInstallErr, sizeof(c->remoteInstallErr), "%s", ok ? "" : err);
    c->remoteInstallDone = true;
    c->remoteInstalling = false;
    LightLock_Unlock(&c->opLock);
}

static void handle_web(web_ctx_t* c, int sock) {
    te_configure_client_socket(sock);
    for(int ka = 0; ka < 100 && c->running; ka++) {
    if(ka > 0 && !sock_wait_keepalive(sock, c->tcpSock, WEB_KEEPALIVE_MS, &c->running)) break;
    char hdr[4096];
    int hdrLen = 0;
    char* bodyStart = NULL;
    while(hdrLen < (int)sizeof(hdr) - 1 && c->running) {
        int waitMs = hdrLen == 0 ? (WEB_FIRST_BYTE_MS) : WEB_IDLE_MS;
        int r = sock_recv_timeout(sock, hdr + hdrLen, (size_t)(sizeof(hdr) - 1 - hdrLen), waitMs, &c->running, NULL);
        if(r <= 0) break;
        hdrLen += r;
        hdr[hdrLen] = '\0';
        if(hdrLen >= 1 && ((u8)hdr[0] == 0x16 || (u8)hdr[0] == 0x80)) { bodyStart = NULL; break; }
        bodyStart = strstr(hdr, "\r\n\r\n");
        if(bodyStart) break;
    }
    if(!bodyStart) break;

    int hdrBytes = (int)(bodyStart - hdr) + 4;
    u8* preBody = (u8*)(hdr + hdrBytes);
    int preLen = hdrLen - hdrBytes;
    char method[16] = {0}, url[768] = {0}, ver[16] = {0}, path[512] = {0};
    sscanf(hdr, "%15s %767s %15s", method, url, ver);
    const char* qmark = strchr(url, '?');
    size_t plen = qmark ? (size_t)(qmark - url) : strlen(url);
    if(plen >= sizeof(path)) plen = sizeof(path) - 1;
    memcpy(path, url, plen);
    path[plen] = '\0';
    snprintf(c->lastReq, sizeof(c->lastReq), "%s %s", method, url);

    bool keepAlive = (strncmp(ver, "HTTP/1.1", 8) == 0);
    u64 contentLen = 0;
    for(const char* p = hdr; p < bodyStart; ) {
        const char* nl = strstr(p, "\r\n");
        const char* lineEnd = (nl && nl < bodyStart) ? nl : bodyStart;
        if(strncasecmp(p, "Content-Length:", 15) == 0) {
            contentLen = strtoull(p + 15, NULL, 10);
        } else if(strncasecmp(p, "Connection:", 11) == 0) {
            for(const char* s = p + 11; s < lineEnd; s++) {
                if(s + 5 <= lineEnd && strncasecmp(s, "close", 5) == 0) { keepAlive = false; break; }
                if(s + 10 <= lineEnd && strncasecmp(s, "keep-alive", 10) == 0) { keepAlive = true; }
            }
        }
        if(!nl || nl >= bodyStart) break;
        p = nl + 2;
    }

    if(strcmp(method, "GET") == 0) {
        if(strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
            if(!send_romfs(c, sock, "romfs:/web/index.html", "text/html; charset=utf-8", false, keepAlive)) keepAlive = false;
        }
        else if(strcmp(path, "/icons.png") == 0) {
            if(!send_romfs(c, sock, "romfs:/icons32.png", "image/png", true, keepAlive)) keepAlive = false;
        }
        else if(strcmp(path, "/icons.js") == 0) {
            if(!send_romfs(c, sock, "romfs:/web/icons.js", "text/javascript; charset=utf-8", true, keepAlive)) keepAlive = false;
        }
        else if(strcmp(path, "/theme.json") == 0) {
            const char* th = "{\"theme\":\"pixel\",\"night\":true,\"pixel\":true,\"radius\":0,\"radiusSmall\":0,\"border\":2,\"colors\":{\"background\":\"#12161f\",\"surface\":\"#1b2230\",\"border\":\"#2d374b\",\"text\":\"#e6ecf5\",\"muted\":\"#94a3b8\",\"success\":\"#22c55e\",\"danger\":\"#ef4444\",\"warning\":\"#f59e0b\",\"accent\":\"#3b82f6\",\"onAccent\":\"#ffffff\",\"accentSoft\":\"#1e3a8a\"}}";
            if(!send_r_ex(c, sock, 200, "OK", "application/json", th, strlen(th), keepAlive)) keepAlive = false;
        }
        else if(strcmp(path, "/api/info") == 0) {
            FS_ArchiveResource ri = {0};
            u64 freeB = 0, totB = 0;
            if(R_SUCCEEDED(FSUSER_GetArchiveResource(&ri, SYSTEM_MEDIATYPE_SD))) {
                freeB = (u64)ri.freeClusters * (u64)ri.clusterSize;
                totB = (u64)ri.totalClusters * (u64)ri.clusterSize;
            }
            u8 bat = 5; bool chg = false;
            MCUHWC_GetBatteryLevel(&bat);
            MCURTC_GetChargingState(&chg);
            json_t* o = json_object();
            json_object_set_new(o, "ok", json_true());
            json_object_set_new(o, "console", json_string("Nintendo 3DS"));
            json_object_set_new(o, "version", json_string(APP_VERSION));
            json_object_set_new(o, "lang", json_string(ctr_i18n_active_code()));
            json_object_set_new(o, "free", json_integer((json_int_t)freeB));
            json_object_set_new(o, "total", json_integer((json_int_t)totB));
            json_object_set_new(o, "battery", json_integer(bat));
            json_object_set_new(o, "charging", json_boolean(chg));
            json_object_set_new(o, "active", json_boolean(c->tele.active));
            json_object_set_new(o, "installing", json_boolean(c->remoteInstalling));
            json_object_set_new(o, "file", json_string(c->tele.currentFile));
            json_object_set_new(o, "status", json_string(c->tele.active ? c->tele.statusText : c->idleStatus));
            json_object_set_new(o, "processed", json_integer((json_int_t)c->tele.processed));
            json_object_set_new(o, "total", json_integer((json_int_t)c->tele.total));
            json_object_set_new(o, "speed", json_integer(c->tele.bytesPerSec));
            json_object_set_new(o, "installed", json_integer(c->tele.installedCount));
            json_object_set_new(o, "saved", json_integer(c->tele.savedCount));
            LightLock_Lock(&c->opLock);
            json_object_set_new(o, "lastInstallOk", json_boolean(c->remoteInstallOk));
            json_object_set_new(o, "lastInstallErr", json_string(c->remoteInstallErr));
            LightLock_Unlock(&c->opLock);
            char* s = json_dumps(o, JSON_COMPACT);
            if(!send_r_ex(c, sock, 200, "OK", "application/json", s, strlen(s), keepAlive)) keepAlive = false;
            free(s); json_decref(o);
        }
        else if(strcmp(path, "/api/logs") == 0) {
            json_t* arr = json_array();
            u32 seq = 0;
            LightLock_Lock(&c->log.lock);
            seq = c->log.seq;
            for(int i = 0; i < c->log.count; i++) {
                json_array_append_new(arr, json_string(c->log.lines[i]));
            }
            LightLock_Unlock(&c->log.lock);
            json_t* o = json_object();
            json_object_set_new(o, "ok", json_true());
            json_object_set_new(o, "seq", json_integer(seq));
            json_object_set_new(o, "lines", arr);
            char* s = json_dumps(o, JSON_COMPACT);
            if(!send_r_ex(c, sock, 200, "OK", "application/json", s, strlen(s), keepAlive)) keepAlive = false;
            free(s); json_decref(o);
        }
        else if(strcmp(path, "/api/settings") == 0) {
            json_t* o = json_object();
            json_object_set_new(o, "ok", json_true());
            json_object_set_new(o, "lang", json_string(g_settings.lang));
            json_object_set_new(o, "activeLang", json_string(ctr_i18n_active_code()));
            json_object_set_new(o, "localPerfDebug", json_integer(g_settings.localPerfDebug));
            json_object_set_new(o, "localBlkIdx", json_integer(g_settings.localBlkIdx));
            json_object_set_new(o, "localDblBuf", json_integer(g_settings.localDblBuf));
            json_object_set_new(o, "localPrefetch", json_integer(g_settings.localPrefetch));
            json_object_set_new(o, "localPrefetchSlots", json_integer(g_settings.localPrefetchSlots));
            json_object_set_new(o, "localFsPrioIdx", json_integer(g_settings.localFsPrioIdx));
            json_object_set_new(o, "localRefreshIdx", json_integer(g_settings.localRefreshIdx));
            json_object_set_new(o, "ciaInstallMode", json_integer(g_settings.ciaInstallMode));
            json_object_set_new(o, "onlineSeedFetch", json_integer(g_settings.onlineSeedFetch));
            json_object_set_new(o, "netPerfDebug", json_integer(g_settings.netPerfDebug));
            json_object_set_new(o, "netSocBufIdx", json_integer(g_settings.netSocBufIdx));
            json_object_set_new(o, "netSockBufIdx", json_integer(g_settings.netSockBufIdx));
            json_object_set_new(o, "netLsRxBufIdx", json_integer(g_settings.netLsRxBufIdx));
            json_object_set_new(o, "netBlkIdx", json_integer(g_settings.netBlkIdx));
            json_object_set_new(o, "netSlotsIdx", json_integer(g_settings.netSlotsIdx));
            json_object_set_new(o, "netBatchIdx", json_integer(g_settings.netBatchIdx));
            json_object_set_new(o, "netBridgeZlib", json_integer(g_settings.netBridgeZlib));
            json_object_set_new(o, "netZlibInIdx", json_integer(g_settings.netZlibInIdx));
            json_object_set_new(o, "netZlibLevelIdx", json_integer(g_settings.netZlibLevelIdx));
            char* s = json_dumps(o, JSON_COMPACT);
            if(!send_r_ex(c, sock, 200, "OK", "application/json", s, strlen(s), keepAlive)) keepAlive = false;
            free(s); json_decref(o);
        }
        else if(strcmp(path, "/api/list") == 0) {
            char rawP[512], p[512];
            get_qdec(url, "path", rawP, sizeof(rawP));
            san_sd(rawP[0] ? rawP : "/", p, sizeof(p));
            json_t* arr = json_array();
            FS_Archive arch = c->sdmcArch;
            if(arch) {
                u16 u16b[512]; FS_Path fsp; Handle dh = 0;
                if(R_SUCCEEDED(make_u16(&fsp, u16b, 512, p)) && R_SUCCEEDED(FSUSER_OpenDirectory(&dh, arch, fsp))) {
                    FS_DirectoryEntry ents[64]; u32 cnt = 0;
                    while(R_SUCCEEDED(FSDIR_Read(dh, &cnt, 64, ents)) && cnt > 0) {
                        for(u32 i = 0; i < cnt; i++) {
                            char nm[260] = {0};
                            ssize_t l = utf16_to_utf8((uint8_t*)nm, ents[i].name, sizeof(nm)-1);
                            if(l <= 0) continue;
                            nm[l] = '\0';
                            json_t* it = json_object();
                            json_object_set_new(it, "name", json_string(nm));
                            json_object_set_new(it, "dir", json_boolean((ents[i].attributes & FS_ATTRIBUTE_DIRECTORY) != 0));
                            json_object_set_new(it, "size", json_integer((json_int_t)ents[i].fileSize));
                            json_object_set_new(it, "mtime", json_integer(0));
                            json_array_append_new(arr, it);
                        }
                    }
                    FSDIR_Close(dh);
                }
            }
            json_t* root = json_object();
            json_object_set_new(root, "ok", json_true());
            json_object_set_new(root, "files", arr);
            char* s = json_dumps(root, JSON_COMPACT);
            if(!send_r_ex(c, sock, 200, "OK", "application/json", s, strlen(s), keepAlive)) keepAlive = false;
            free(s); json_decref(root);
        }
        else if(strcmp(path, "/api/file") == 0) {
            char rawP[512], p[512];
            get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
            FS_Archive arch = c->sdmcArch;
            bool ownArch = false;
            if(!arch && R_SUCCEEDED(FSUSER_OpenArchive(&arch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) {
                ownArch = true;
            }
            Handle fh = 0; u64 fsz = 0; u16 u16b[512]; FS_Path fsp;
            if(!arch ||
               R_FAILED(make_u16(&fsp, u16b, 512, p)) || R_FAILED(FSUSER_OpenFile(&fh, arch, fsp, FS_OPEN_READ, 0)) ||
               R_FAILED(FSFILE_GetSize(fh, &fsz))) {
                if(fh) FSFILE_Close(fh);
                if(ownArch && arch) FSUSER_CloseArchive(arch);
                if(!send_r_ex(c, sock, 404, "Not Found", "text/plain", "Not Found", 9, keepAlive)) keepAlive = false;
            } else {
                char rh[256];
                int hn = snprintf(rh, sizeof(rh),
                    "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %llu\r\n%s\r\n",
                    web_mime_for_path(p), (unsigned long long)fsz,
                    keepAlive ? "Connection: keep-alive\r\nKeep-Alive: timeout=15, max=100\r\n" : "Connection: close\r\n");
                u64 off = 0;
                if(hn > 0 && sock_send_all(sock, rh, (size_t)hn, &c->running, NULL)) {
                    u32 dbCap = 256 * 1024;
                    u8* db = (u8*)memalign(0x1000, dbCap);
                    if(!db) { dbCap = 128 * 1024; db = (u8*)memalign(0x1000, dbCap); }
                    if(!db) { dbCap = 32 * 1024;  db = (u8*)memalign(0x1000, dbCap); }
                    if(db) {
                        while(off < fsz && c->running) {
                            u32 w = (fsz - off > dbCap) ? dbCap : (u32)(fsz - off), g = 0;
                            if(R_FAILED(FSFILE_Read(fh, &g, off, db, w)) || !g) break;
                            if(!sock_send_all(sock, db, g, &c->running, NULL)) break;
                            off += g;
                        }
                        free(db);
                    }
                }
                if(off < fsz) keepAlive = false;
                FSFILE_Close(fh);
                if(ownArch && arch) FSUSER_CloseArchive(arch);
            }
        }
        else { if(!send_r_ex(c, sock, 404, "Not Found", "text/plain", "Not Found", 9, keepAlive)) keepAlive = false; }
    }

    else if(strcmp(method, "PUT") == 0 && strcmp(path, "/api/file") == 0) {
        if(web_is_busy(c)) {
            const char* b = "{\"ok\":false,\"error\":\"3DS busy\"}";
            send_r_ex(c, sock, 409, "Conflict", "application/json", b, strlen(b), false);
            keepAlive = false;
            break;
        }
        char rawP[512], p[512];
        get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
        const char* sl = strrchr(p, '/');
        char dirPart[512] = "/", baseName[256] = "upload.bin";
        if(sl) {
            if(sl == p) strcpy(dirPart, "/");
            else { size_t dl = (size_t)(sl - p); if(dl >= sizeof(dirPart)) dl = sizeof(dirPart)-1; memcpy(dirPart, p, dl); dirPart[dl] = '\0'; }
            snprintf(baseName, sizeof(baseName), "%s", sl + 1);
        }
        char saveBase[520]; snprintf(saveBase, sizeof(saveBase), "sdmc:%s", dirPart);
        c->cancelTransfer = false;
        char instQ[16] = {0};
        get_qdec(url, "install", instQ, sizeof(instQ));
        bool wantInstall = (strcmp(instQ, "1") == 0);
        bool isCia = wantInstall && cia_ends_with_ext(baseName);
        u64 rem = contentLen; int prePos = 0; bool ok = true, peerCanceled = false; char errD[160];
        snprintf(errD, sizeof(errD), "%s", TR(STR_ST_TRANSFER_FAILED));
        u32 reqBlk = te_get_block_size();
        u32 initCap = 32 * 1024;
        u8* initBuf = NULL; u32 initLen = 0;
        u64 initRecvTicks = 0, _irk0 = svcGetSystemTick();
        if(isCia) {
            initBuf = (u8*)memalign(0x1000, initCap);
            if(!initBuf) { send_r_ex(c, sock, 500, "Error", "text/plain", "OOM", 3, false); break; }
            while(initLen < initCap && rem > 0 && c->running && !c->cancelTransfer) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = initCap - initLen; if(av < tk) tk = av; if(rem < tk) tk = (u32)rem; memcpy(initBuf + initLen, preBody + prePos, tk); prePos += (int)tk; initLen += tk; rem -= tk; }
                else {
                    u32 w = initCap - initLen; if(rem < w) w = (u32)rem;
                    int r = sock_recv_timeout(sock, initBuf + initLen, (size_t)w, WEB_IDLE_MS, &c->running, &c->cancelTransfer);
                    if(r > 0) { initLen += (u32)r; rem -= (u64)r; }
                    else {
                        ok = false;
                        bool peer = (!c->cancelTransfer && (r == 0 || errno == ECONNRESET || errno == ECONNABORTED || errno == EPIPE));
                        if(peer) peerCanceled = true;
                        if(c->cancelTransfer) snprintf(errD, sizeof(errD), "%s", TR(STR_ST_CANCELED));
                        else if(peer) snprintf(errD, sizeof(errD), "%s", TR(STR_ST_PEER_CANCELED));
                        else if(errno == ETIMEDOUT) snprintf(errD, sizeof(errD), "%s", TR(STR_WEB_ERR_TIMEOUT));
                        else snprintf(errD, sizeof(errD), TR(STR_WEB_ERR_CIA_HDR_FMT), errno);
                        break;
                    }
                }
            }
            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "%s", TR(STR_ST_CANCELED)); }
        }
            te_session_t sess = {0};
        if(isCia) initRecvTicks = svcGetSystemTick() - _irk0;
        c->peakBps = 0; c->avgBps = 0; c->tele.processed = 0; c->tele.total = 0; c->tele.bytesPerSec = 0; c->elapsedMs = 0; c->startMs = osGetTime();
                if(ok) ok = te_session_begin_ex(&sess, &c->tele, baseName, saveBase, contentLen, initBuf, initLen, isCia, errD, sizeof(errD));
        if(ok) c->tele.recvTicks += initRecvTicks;
        free(initBuf);
        u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;
        u64 wTot = initLen, tLast = c->startMs; u32 bSince = initLen;
        while(ok && rem > 0 && c->running && !c->cancelTransfer) {
            u8* sb = NULL; u32 si = 0;
            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "%s", TR(STR_ST_CANCELED)); break; }
            if(!te_session_acquire_slot(&sess, &sb, &si, &c->running, errD, sizeof(errD))) { ok = false; if(c->cancelTransfer) snprintf(errD, sizeof(errD), "%s", TR(STR_ST_CANCELED)); break; }
            u32 tc = (rem < sessBlk) ? (u32)rem : sessBlk, clen = 0;
            u64 _rk0 = svcGetSystemTick();
            while(clen < tc && c->running && !c->cancelTransfer) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = tc - clen; if(av < tk) tk = av; memcpy(sb + clen, preBody + prePos, tk); prePos += (int)tk; clen += tk; }
                else {
                    int r = sock_recv_timeout(sock, sb + clen, (size_t)(tc - clen), WEB_IDLE_MS, &c->running, &c->cancelTransfer);
                    if(r > 0) clen += (u32)r;
                    else {
                        ok = false;
                        bool peer = (!c->cancelTransfer && (r == 0 || errno == ECONNRESET || errno == ECONNABORTED || errno == EPIPE));
                        if(peer) peerCanceled = true;
                        if(c->cancelTransfer) snprintf(errD, sizeof(errD), "%s", TR(STR_ST_CANCELED));
                        else if(peer) snprintf(errD, sizeof(errD), "%s", TR(STR_ST_PEER_CANCELED));
                        else if(errno == ETIMEDOUT) snprintf(errD, sizeof(errD), "%s", TR(STR_WEB_ERR_TIMEOUT));
                        else snprintf(errD, sizeof(errD), TR(STR_WEB_ERR_RECV_FMT), errno);
                        break;
                    }
                }
            }
            c->tele.recvTicks += (svcGetSystemTick() - _rk0);
            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "%s", TR(STR_ST_CANCELED)); }
            if(!ok) break;
            if(!te_session_commit_slot(&sess, si, clen, errD, sizeof(errD))) { ok = false; break; }
            rem -= clen; wTot += clen; c->tele.processed = wTot; bSince += clen;
            u64 now = osGetTime();
            u64 dtMs = (now >= tLast) ? (now - tLast) : 0;
            if(dtMs >= 1000 && bSince >= 256 * 1024) {
                u32 curB = (u32)((u64)bSince * 1000ULL / dtMs);
                c->tele.bytesPerSec = curB;
                if((now - c->startMs) >= 2000 && curB <= 4 * 1048576U && curB > c->peakBps) c->peakBps = curB;
                if(now > c->startMs) c->avgBps = (u32)((wTot * 1000ULL) / (now - c->startMs));
                bSince = 0; tLast = now;
            }
        }
        if(sess.tele) ok = te_session_end(&sess, ok, contentLen, errD, sizeof(errD));
        c->elapsedMs = (u32)(osGetTime() - c->startMs);
        if(!ok || rem > 0 || prePos < preLen) keepAlive = false;
        char lmsg[88];
        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), TR(STR_LOG_DEGRADE_FMT), c->tele.degradeReport); web_log(c, lmsg); }
        if(g_settings.netPerfDebug) {
            snprintf(lmsg, sizeof(lmsg), TR(STR_LOG_PERF_FMT),
                c->elapsedMs / 1000.0,
                (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
            web_log(c, lmsg);
        }
        if(ok) {
            if(!send_r_ex(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11, keepAlive)) keepAlive = false;
            snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_ST_IDLE));
            snprintf(lmsg, sizeof(lmsg), "[%s] %.60s", isCia ? TR(STR_TAG_INSTALL_CIA) : TR(STR_TAG_SAVE_FILE), baseName);
            web_log(c, lmsg);
        } else {
            send_r_ex(c, sock, 500, "Error", "text/plain", errD, strlen(errD), false);
            snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", c->cancelTransfer ? TR(STR_ST_TRANSFER_CANCELED) : errD);
            snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", c->cancelTransfer ? TR(STR_TAG_CANCELED) : (peerCanceled ? TR(STR_TAG_PEER_CANCEL) : TR(STR_TAG_FAILED)), baseName);
            web_log(c, lmsg);
        }
    }

    else if(strcmp(method, "POST") == 0 && strcmp(path, "/api/install") == 0) {
        if(web_is_busy(c)) {
            const char* b = "{\"ok\":false,\"error\":\"3DS busy\"}";
            if(!send_r_ex(c, sock, 409, "Conflict", "application/json", b, strlen(b), keepAlive)) keepAlive = false;
        } else {
            char rawP[512], p[512];
            get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
            if(!cia_ends_with_ext(p)) {
                const char* b = "{\"ok\":false,\"error\":\"Not a CIA file\"}";
                if(!send_r_ex(c, sock, 400, "Bad Request", "application/json", b, strlen(b), keepAlive)) keepAlive = false;
            } else {
                if(c->installThread) {
                    threadJoin(c->installThread, U64_MAX);
                    threadFree(c->installThread);
                    c->installThread = NULL;
                }
                LightLock_Lock(&c->opLock);
                snprintf(c->remoteInstallPath, sizeof(c->remoteInstallPath), "%s", p);
                c->remoteInstallErr[0] = '\0';
                c->remoteInstallOk = false;
                c->remoteInstallDone = false;
                c->remoteInstalling = true;
                LightLock_Unlock(&c->opLock);

                c->installThread = threadCreate(web_remote_install_fn, c, 0x10000, 0x1E, 0, false);
                if(!c->installThread) {
                    LightLock_Lock(&c->opLock);
                    c->remoteInstalling = false;
                    LightLock_Unlock(&c->opLock);
                    const char* b = "{\"ok\":false,\"error\":\"Thread failed\"}";
                    if(!send_r_ex(c, sock, 500, "Error", "application/json", b, strlen(b), keepAlive)) keepAlive = false;
                } else {
                    if(!send_r_ex(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11, keepAlive)) keepAlive = false;
                }
            }
        }
    }

    else if(strcmp(method, "POST") == 0 && strcmp(path, "/api/settings") == 0) {
        if(web_is_busy(c)) {
            const char* b = "{\"ok\":false,\"error\":\"3DS busy\"}";
            send_r_ex(c, sock, 409, "Conflict", "application/json", b, strlen(b), false);
            keepAlive = false;
            break;
        }
        size_t want = (contentLen > 4095) ? 4095 : (size_t)contentLen;
        if(contentLen > 4095) keepAlive = false;
        char jbuf[4096];
        size_t got = 0;
        if(preLen > 0) {
            size_t tk = ((size_t)preLen < want) ? (size_t)preLen : want;
            memcpy(jbuf, preBody, tk);
            got = tk;
        }
        while(got < want && c->running) {
            int r = sock_recv_timeout(sock, jbuf + got, want - got, WEB_IDLE_MS, &c->running, NULL);
            if(r > 0) got += (size_t)r;
            else break;
        }
        if(got < want) keepAlive = false;
        jbuf[got] = '\0';
        json_error_t jerr;
        json_t* root = json_loads(jbuf, 0, &jerr);
        if(!root || !json_is_object(root)) {
            if(root) json_decref(root);
            const char* b = "{\"ok\":false,\"error\":\"Invalid JSON\"}";
            if(!send_r_ex(c, sock, 400, "Bad Request", "application/json", b, strlen(b), keepAlive)) keepAlive = false;
        } else {
            json_t* v;
            if((v = json_object_get(root, "lang")) && json_is_string(v))
                snprintf(g_settings.lang, sizeof(g_settings.lang), "%s", json_string_value(v));
            if((v = json_object_get(root, "localPerfDebug")) && json_is_integer(v)) g_settings.localPerfDebug = (u8)json_integer_value(v);
            if((v = json_object_get(root, "localBlkIdx")) && json_is_integer(v)) g_settings.localBlkIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "localDblBuf")) && json_is_integer(v)) g_settings.localDblBuf = (u8)json_integer_value(v);
            if((v = json_object_get(root, "localPrefetch")) && json_is_integer(v)) g_settings.localPrefetch = (u8)json_integer_value(v);
            if((v = json_object_get(root, "localPrefetchSlots")) && json_is_integer(v)) g_settings.localPrefetchSlots = (u8)json_integer_value(v);
            if((v = json_object_get(root, "localFsPrioIdx")) && json_is_integer(v)) g_settings.localFsPrioIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "localRefreshIdx")) && json_is_integer(v)) g_settings.localRefreshIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "ciaInstallMode")) && json_is_integer(v)) g_settings.ciaInstallMode = (u8)json_integer_value(v);
            if((v = json_object_get(root, "onlineSeedFetch")) && json_is_integer(v)) g_settings.onlineSeedFetch = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netPerfDebug")) && json_is_integer(v)) g_settings.netPerfDebug = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netSocBufIdx")) && json_is_integer(v)) g_settings.netSocBufIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netSockBufIdx")) && json_is_integer(v)) g_settings.netSockBufIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netLsRxBufIdx")) && json_is_integer(v)) g_settings.netLsRxBufIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netBlkIdx")) && json_is_integer(v)) g_settings.netBlkIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netSlotsIdx")) && json_is_integer(v)) g_settings.netSlotsIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netBatchIdx")) && json_is_integer(v)) g_settings.netBatchIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netBridgeZlib")) && json_is_integer(v)) g_settings.netBridgeZlib = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netZlibInIdx")) && json_is_integer(v)) g_settings.netZlibInIdx = (u8)json_integer_value(v);
            if((v = json_object_get(root, "netZlibLevelIdx")) && json_is_integer(v)) g_settings.netZlibLevelIdx = (u8)json_integer_value(v);
            json_decref(root);

            settings_clamp(&g_settings);
            settings_save();
            app_i18n_apply(g_settings.lang);
            web_log(c, TR(STR_WEB_LOG_SETTINGS_SAVED));

            char resp[96];
            snprintf(resp, sizeof(resp), "{\"ok\":true,\"lang\":\"%s\"}", ctr_i18n_active_code());
            if(!send_r_ex(c, sock, 200, "OK", "application/json", resp, strlen(resp), keepAlive)) keepAlive = false;
        }
    }

    else if(strcmp(method, "POST") == 0 && strcmp(path, "/api/mkdir") == 0) {
        if(web_is_busy(c)) {
            const char* b = "{\"ok\":false,\"error\":\"3DS busy\"}";
            if(!send_r_ex(c, sock, 409, "Conflict", "application/json", b, strlen(b), keepAlive)) keepAlive = false;
        } else {
            char rawP[512], p[512]; get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
            FS_Archive arch = c->sdmcArch;
            if(arch) {
                u16 u16b[512]; FS_Path fsp; if(R_SUCCEEDED(make_u16(&fsp, u16b, 512, p))) FSUSER_CreateDirectory(arch, fsp, 0);
                char lmsg[88]; snprintf(lmsg, sizeof(lmsg), TR(STR_WEB_LOG_MKDIR_FMT), p); web_log(c, lmsg);
            }
            if(!send_r_ex(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11, keepAlive)) keepAlive = false;
        }
    }

    else if(strcmp(method, "POST") == 0 && strcmp(path, "/api/rename") == 0) {
        if(web_is_busy(c)) {
            const char* b = "{\"ok\":false,\"error\":\"3DS busy\"}";
            if(!send_r_ex(c, sock, 409, "Conflict", "application/json", b, strlen(b), keepAlive)) keepAlive = false;
        } else {
            char rawP[512], rawT[512], p[512], t[512];
            get_qdec(url, "path", rawP, sizeof(rawP)); get_qdec(url, "to", rawT, sizeof(rawT));
            san_sd(rawP, p, sizeof(p)); san_sd(rawT, t, sizeof(t));
            FS_Archive arch = c->sdmcArch;
            if(arch) {
                u16 u1[512], u2[512]; FS_Path f1, f2;
                if(R_SUCCEEDED(make_u16(&f1, u1, 512, p)) && R_SUCCEEDED(make_u16(&f2, u2, 512, t))) {
                    if(R_FAILED(FSUSER_RenameFile(arch, f1, arch, f2))) FSUSER_RenameDirectory(arch, f1, arch, f2);
                }
                char lmsg[88]; snprintf(lmsg, sizeof(lmsg), TR(STR_WEB_LOG_RENAME_FMT), t); web_log(c, lmsg);
            }
            if(!send_r_ex(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11, keepAlive)) keepAlive = false;
        }
    }

    else if(strcmp(method, "DELETE") == 0 && strcmp(path, "/api/file") == 0) {
        if(web_is_busy(c)) {
            const char* b = "{\"ok\":false,\"error\":\"3DS busy\"}";
            if(!send_r_ex(c, sock, 409, "Conflict", "application/json", b, strlen(b), keepAlive)) keepAlive = false;
        } else {
            char rawP[512], p[512]; get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
            if(strcmp(p, "/") != 0) {
                FS_Archive arch = c->sdmcArch;
                if(arch) {
                    u16 u16b[512]; FS_Path fsp;
                    if(R_SUCCEEDED(make_u16(&fsp, u16b, 512, p))) {
                        if(R_FAILED(FSUSER_DeleteFile(arch, fsp))) FSUSER_DeleteDirectoryRecursively(arch, fsp);
                    }
                    char lmsg[88]; snprintf(lmsg, sizeof(lmsg), TR(STR_WEB_LOG_DEL_FMT), p); web_log(c, lmsg);
                }
            }
            if(!send_r_ex(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11, keepAlive)) keepAlive = false;
        }
    }

    else {
        if(!send_r_ex(c, sock, 404, "Not Found", "text/plain", "Not Found", 9, keepAlive)) keepAlive = false;
    }
    if(!keepAlive) break;
    }
    sock_close_gentle(sock);
}

static void web_worker(void* arg) {
    web_ctx_t* c = (web_ctx_t*)arg;
    while(c->running) {
        if(c->tcpSock >= 0) {
            if(sock_wait(c->tcpSock, POLLIN, 100, &c->running, NULL)) {
                struct sockaddr_in ca; socklen_t cl = sizeof(ca);
                int cs = accept(c->tcpSock, (struct sockaddr*)&ca, &cl);
                if(cs >= 0) handle_web(c, cs);
            }
            continue;
        }
        svcSleepThread(20 * 1000 * 1000LL);
    }
}

static void web_draw_qr_bottom(const qr_code* qr, bool qrReady, const char* urlStr) {
    fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
    font12_draw_text(GFX_BOTTOM, 12, 8, 296, RGB8(130, 230, 190), TR(STR_WEB_QR_TITLE));
    if(qrReady && qr && qr->size > 0) {
        int scale = 140 / qr->size;
        if(scale < 2) scale = 2;
        if(scale > 6) scale = 6;
        int qrPx = qr->size * scale;
        int quiet = scale * 2;
        int box = qrPx + quiet * 2;
        int bx = (320 - box) / 2;
        int by = 26 + (152 - box) / 2;
        if(by < 26) by = 26;
        fb_fill_rect(GFX_BOTTOM, bx, by, box, box, RGB8(255, 255, 255));
        int ox = bx + quiet;
        int oy = by + quiet;
        /* Merge horizontal runs of dark modules to minimize GPU quads */
        for(int y = 0; y < qr->size; y++) {
            int x = 0;
            while(x < qr->size) {
                while(x < qr->size && !qr_dark(qr, x, y)) x++;
                int start = x;
                while(x < qr->size && qr_dark(qr, x, y)) x++;
                if(x > start) {
                    fb_fill_rect(GFX_BOTTOM, ox + start * scale, oy + y * scale,
                                 (x - start) * scale, scale, RGB8(12, 16, 24));
                }
            }
        }
        font12_draw_text(GFX_BOTTOM, 12, 184, 296, RGB8(147, 197, 253), urlStr);
    } else {
        font12_draw_text(GFX_BOTTOM, 12, 88, 296, RGB8(251, 191, 36), TR(STR_WEB_QR_OFFLINE));
    }
    font12_draw_text(GFX_BOTTOM, 12, 206, 296, RGB8(148, 163, 184), TR(STR_WEB_HINT));
}

void web_srv_run(const char* ipStr) {
    web_ctx_t* c = (web_ctx_t*)calloc(1, sizeof(web_ctx_t)); if(!c) return;
    net_log_init(&c->log);
    LightLock_Init(&c->opLock);
    c->running = true; c->tcpSock = -1;
    snprintf(c->ipStr, sizeof(c->ipStr), "%s", ipStr);
    snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_WEB_WAIT));
    FSUSER_OpenArchive(&c->sdmcArch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""));
    c->tcpSock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if(c->tcpSock >= 0) {
        te_configure_listen_socket(c->tcpSock);
        struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(WEB_PORT); a.sin_addr.s_addr = INADDR_ANY;
        if(bind(c->tcpSock, (struct sockaddr*)&a, sizeof(a)) == 0) listen(c->tcpSock, 8);
        else { sock_close_gentle(c->tcpSock); c->tcpSock = -1; snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_WEB_BIND_FAIL)); }
    }
    int core = 1; bool n3ds = false;
    if(R_SUCCEEDED(APT_CheckNew3DS(&n3ds)) && n3ds) core = 2;
    c->worker = threadCreate(web_worker, c, 0x14000, 0x18, core, false);
    if(!c->worker && core == 2) c->worker = threadCreate(web_worker, c, 0x14000, 0x18, 1, false);

    qr_code qr;
    char urlStr[96];
    snprintf(urlStr, sizeof(urlStr), "http://%s:%d/", c->ipStr, WEB_PORT);
    bool qrReady = (strcmp(c->ipStr, "0.0.0.0") != 0) && qr_encode(urlStr, &qr);
    bool showQr = qrReady;

    bool needDraw = true, prevAct = false;
    u64 prevP = ~0ULL, prevS = ~0ULL, lastDraw = 0; u32 prevLog = ~0U;
    char prevF[256] = {0}, prevSt[160] = {0}, prevId[160] = {0};
    while(aptMainLoop()) {
        hidScanInput(); u32 down = hidKeysDown(), held = hidKeysHeld();
        if(lcd_power_handle_wake(down, held)) { down = 0; needDraw = true; }
        if(prevAct && !c->tele.active) { lcd_power_wake(); needDraw = true; }
        if(down & KEY_L) { lcd_power_toggle(); if(!lcd_power_is_off()) needDraw = true; down = 0; }
        if(down & KEY_START) break;
        if(down & KEY_X) { showQr = !showQr; needDraw = true; }
        if(down & KEY_B) {
            if(c->tele.active && !c->cancelTransfer) { c->cancelTransfer = true; needDraw = true; }
            else if(!c->tele.active) break;
        }
        if(!c->tele.active && (down & KEY_SELECT)) {
            settings_menu_run();
            if(c->log.count == 0) snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", c->tcpSock >= 0 ? TR(STR_WEB_WAIT) : TR(STR_WEB_BIND_FAIL));
            needDraw = true;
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
            char l1[128], l2[256], lReq[96];
            snprintf(l1, sizeof(l1), TR(STR_WEB_ADDR_FMT), c->ipStr, WEB_PORT);
            snprintf(l2, sizeof(l2), TR(STR_WEB_STATE_FMT), c->tele.active ? c->tele.statusText : c->idleStatus);
            snprintf(lReq, sizeof(lReq), TR(STR_WEB_REQ_FMT), c->lastReq[0] ? c->lastReq : "-");
            if(ui_frame_begin()) {
                net_ui_draw_top(TR(STR_WEB_TITLE), RGB8(28, 118, 92), l1, l2, &c->tele, c->peakBps, c->avgBps, c->startMs, c->elapsedMs, lReq);
                if(showQr) web_draw_qr_bottom(&qr, qrReady, urlStr);
                else net_ui_draw_bottom(&c->log, RGB8(130, 230, 190), TR(STR_WEB_HINT));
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
    c->cancelTransfer = true;
    if(c->tcpSock >= 0) { sock_close_gentle(c->tcpSock); c->tcpSock = -1; }
    if(c->worker) { threadJoin(c->worker, U64_MAX); threadFree(c->worker); }
    if(c->installThread) { threadJoin(c->installThread, U64_MAX); threadFree(c->installThread); }
    if(c->sdmcArch) FSUSER_CloseArchive(c->sdmcArch);
    free(c);
}
