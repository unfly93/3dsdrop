#include "web_srv.h"
#include "cia_install.h"
#include "font12.h"
#include "transfer_engine.h"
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
#define WEB_SEND_CHUNK (16 * 1024)
#define WEB_FIRST_BYTE_MS 10000
#define WEB_IDLE_MS 30000

typedef struct {
    volatile bool running;
    volatile bool cancelTransfer;
    Thread worker;
    int tcpSock;
    char ipStr[32];
    char idleStatus[160];
    char lastReq[160];
    char logs[8][88]; int logCnt; u32 logSeq;
    u32 peakBps, avgBps, elapsedMs; u64 startMs;
    FS_Archive sdmcArch;
    te_telemetry_t tele;
} web_ctx_t;

static void web_log(web_ctx_t* c, const char* msg) {
    if(c->logCnt < 8) { snprintf(c->logs[c->logCnt++], 88, "%s", msg); }
    else { memmove(c->logs[0], c->logs[1], sizeof(c->logs[0]) * 7); snprintf(c->logs[7], 88, "%s", msg); }
    c->logSeq++;
}
typedef struct _web_dummy_ignore {
int _d; } _web_dummy_t;

static void sock_close_gentle(int sock) {
    if(sock >= 0) {
        shutdown(sock, SHUT_WR);
        svcSleepThread(30 * 1000000LL);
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

static void send_r(web_ctx_t* c, int sock, int code, const char* st, const char* ct, const void* body, size_t blen) {
    char h[512];
    int n = snprintf(h, sizeof(h),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %u\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: keep-alive\r\nKeep-Alive: timeout=15, max=100\r\n\r\n",
        code, st, ct, (unsigned)blen);
    if(n > 0 && sock_send_all(sock, h, (size_t)n, &c->running, NULL)) {
        if(body && blen > 0) sock_send_all(sock, body, blen, &c->running, NULL);
    }
}

static void send_romfs(web_ctx_t* c, int sock, const char* path, const char* ct, bool cache) {
    FILE* fp = fopen(path, "rb");
    if(!fp) { send_r(c, sock, 404, "Not Found", "text/plain", "Not Found", 9); return; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if(sz < 0) { fclose(fp); send_r(c, sock, 500, "Error", "text/plain", "Err", 3); return; }
    char h[512];
    int n = snprintf(h, sizeof(h),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %ld\r\n"
        "Cache-Control: %s\r\n"
        "Connection: keep-alive\r\nKeep-Alive: timeout=15, max=100\r\n\r\n",
        ct, sz, cache ? "max-age=3600" : "no-store");
    if(n > 0 && sock_send_all(sock, h, (size_t)n, &c->running, NULL)) {
        u8* buf = (u8*)malloc(16 * 1024);
        if(buf) {
            size_t r;
            while(c->running && (r = fread(buf, 1, 16 * 1024, fp)) > 0) {
                if(!sock_send_all(sock, buf, r, &c->running, NULL)) break;
            }
            free(buf);
        }
    }
    fclose(fp);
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

static void handle_web(web_ctx_t* c, int sock) {
    te_configure_client_socket(sock);
    for(int ka = 0; ka < 100 && c->running; ka++) {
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
    char method[16] = {0}, url[768] = {0}, path[512] = {0};
    sscanf(hdr, "%15s %767s", method, url);
    const char* qmark = strchr(url, '?');
    size_t plen = qmark ? (size_t)(qmark - url) : strlen(url);
    if(plen >= sizeof(path)) plen = sizeof(path) - 1;
    memcpy(path, url, plen);
    path[plen] = '\0';
    snprintf(c->lastReq, sizeof(c->lastReq), "%s %s", method, url);

    bool keepAlive = true;
    u64 contentLen = 0;
    for(const char* p = hdr; *p; ) {
        if(strncasecmp(p, "Content-Length:", 15) == 0) contentLen = strtoull(p + 15, NULL, 10);
        else if(strncasecmp(p, "Connection:", 11) == 0 && (strstr(p, "close") || strstr(p, "Close"))) keepAlive = false;
        const char* nl = strstr(p, "\r\n");
        if(!nl) break;
        p = nl + 2;
    }

    if(strcmp(method, "GET") == 0) {
        if(strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
            send_romfs(c, sock, "romfs:/web/index.html", "text/html; charset=utf-8", false);
        }
        else if(strcmp(path, "/font.ttf") == 0) {
            send_romfs(c, sock, "romfs:/web/PixelifySans.ttf", "font/ttf", true);
        }
        else if(strcmp(path, "/icons.png") == 0) {
            send_romfs(c, sock, "romfs:/icons32.png", "image/png", true);
        }
        else if(strcmp(path, "/icons.js") == 0) {
            send_romfs(c, sock, "romfs:/web/icons.js", "text/javascript; charset=utf-8", true);
        }
        else if(strcmp(path, "/lang/zh.json") == 0) {
            send_romfs(c, sock, "romfs:/web/lang/zh.json", "application/json; charset=utf-8", true);
        }
        else if(strcmp(path, "/theme.json") == 0) {
            const char* th = "{\"theme\":\"pixel\",\"night\":true,\"pixel\":true,\"radius\":0,\"radiusSmall\":0,\"border\":2,\"colors\":{\"background\":\"#12161f\",\"surface\":\"#1b2230\",\"border\":\"#2d374b\",\"text\":\"#e6ecf5\",\"muted\":\"#94a3b8\",\"success\":\"#22c55e\",\"danger\":\"#ef4444\",\"warning\":\"#f59e0b\",\"accent\":\"#3b82f6\",\"onAccent\":\"#ffffff\",\"accentSoft\":\"#1e3a8a\"}}";
            send_r(c, sock, 200, "OK", "application/json", th, strlen(th));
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
            json_object_set_new(o, "version", json_string("lite-1.0"));
            json_object_set_new(o, "free", json_integer((json_int_t)freeB));
            json_object_set_new(o, "total", json_integer((json_int_t)totB));
            json_object_set_new(o, "battery", json_integer(bat));
            json_object_set_new(o, "charging", json_boolean(chg));
            json_object_set_new(o, "active", json_boolean(c->tele.active));
            json_object_set_new(o, "speed", json_integer(c->tele.bytesPerSec));
            json_object_set_new(o, "installed", json_integer(c->tele.installedCount));
            json_object_set_new(o, "saved", json_integer(c->tele.savedCount));
            char* s = json_dumps(o, JSON_COMPACT);
            send_r(c, sock, 200, "OK", "application/json", s, strlen(s));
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
            send_r(c, sock, 200, "OK", "application/json", s, strlen(s));
            free(s); json_decref(root);
        }
        else if(strcmp(path, "/api/file") == 0) {
            char rawP[512], p[512];
            get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
            FS_Archive arch = 0; Handle fh = 0; u64 fsz = 0; u16 u16b[512]; FS_Path fsp;
            if(R_FAILED(FSUSER_OpenArchive(&arch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))) ||
               R_FAILED(make_u16(&fsp, u16b, 512, p)) || R_FAILED(FSUSER_OpenFile(&fh, arch, fsp, FS_OPEN_READ, 0)) ||
               R_FAILED(FSFILE_GetSize(fh, &fsz))) {
                if(fh) FSFILE_Close(fh);
                if(arch)             aptSetSleepAllowed(true);
                else { send_r(c, sock, 404, "Not Found", "text/plain", "Not Found", 9); }
            }
            char rh[256];
            int hn = snprintf(rh, sizeof(rh), "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %llu\r\nConnection: keep-alive\r\n\r\n", (unsigned long long)fsz);
            if(hn > 0 && sock_send_all(sock, rh, (size_t)hn, &c->running, &c->cancelTransfer)) {
                u8* db = (u8*)memalign(0x1000, 32 * 1024);
                if(db) {
                    u64 off = 0;
                    while(off < fsz && c->running) {
                        u32 w = (fsz - off > 32*1024) ? 32*1024 : (u32)(fsz - off), g = 0;
                        if(R_FAILED(FSFILE_Read(fh, &g, off, db, w)) || !g) break;
                        if(!sock_send_all(sock, db, g, &c->running, &c->cancelTransfer)) break;
                        off += g;
                    }
                    free(db);
                }
            }
            FSFILE_Close(fh); FSUSER_CloseArchive(arch);
        }
        else { send_r(c, sock, 404, "Not Found", "text/plain", "Not Found", 9); }
    }

    else if(strcmp(method, "PUT") == 0 && strcmp(path, "/api/file") == 0) {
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
        u64 rem = contentLen; int prePos = 0; bool ok = true; char errD[160] = "传输失败";
        u32 reqBlk = te_get_block_size();
        u8* initBuf = NULL; u32 initLen = 0;
        u64 initRecvTicks = 0, _irk0 = svcGetSystemTick();
        if(isCia) {
            while(reqBlk >= 128 * 1024 && !initBuf) {
                initBuf = (u8*)memalign(0x1000, reqBlk);
                if(!initBuf) reqBlk /= 2;
            }
            if(!initBuf) { send_r(c, sock, 500, "Error", "text/plain", "OOM", 3); break; }
            while(initLen < reqBlk && rem > 0 && c->running && !c->cancelTransfer) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = reqBlk - initLen; if(av < tk) tk = av; if(rem < tk) tk = (u32)rem; memcpy(initBuf + initLen, preBody + prePos, tk); prePos += (int)tk; initLen += tk; rem -= tk; }
                else { u32 w = reqBlk - initLen; if(rem < w) w = (u32)rem; int r = sock_recv_timeout(sock, initBuf + initLen, (size_t)w, WEB_IDLE_MS, &c->running, &c->cancelTransfer); if(r > 0) { initLen += (u32)r; rem -= (u64)r; } else { ok = false; bool peer = (!c->cancelTransfer && (r == 0 || errno == ECONNRESET || errno == ECONNABORTED || errno == EPIPE)); snprintf(errD, sizeof(errD), c->cancelTransfer ? "已取消" : (peer ? "对方已取消" : (errno == ETIMEDOUT ? "接收超时" : "CIA头错误 %d")), errno); break; } }
            }
            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "已取消"); }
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
            if(c->cancelTransfer || !te_session_acquire_slot(&sess, &sb, &si, &c->running, errD, sizeof(errD))) { ok = false; snprintf(errD, sizeof(errD), "已取消"); break; }
            u32 tc = (rem < sessBlk) ? (u32)rem : sessBlk, clen = 0;
            u64 _rk0 = svcGetSystemTick();
            while(clen < tc && c->running && !c->cancelTransfer) {
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = tc - clen; if(av < tk) tk = av; memcpy(sb + clen, preBody + prePos, tk); prePos += (int)tk; clen += tk; }
                else { int r = sock_recv_timeout(sock, sb + clen, (size_t)(tc - clen), WEB_IDLE_MS, &c->running, &c->cancelTransfer); if(r > 0) clen += (u32)r; else { ok = false; bool peer = (!c->cancelTransfer && (r == 0 || errno == ECONNRESET || errno == ECONNABORTED || errno == EPIPE)); snprintf(errD, sizeof(errD), c->cancelTransfer ? "已取消" : (peer ? "对方已取消" : (errno == ETIMEDOUT ? "接收超时" : "接收错误 %d")), errno); break; } }
            }
            c->tele.recvTicks += (svcGetSystemTick() - _rk0);
            if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "已取消"); }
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
        if(!ok) keepAlive = false;
        if(!ok && !isCia) {
            FS_Archive da = 0;
            if(R_SUCCEEDED(FSUSER_OpenArchive(&da, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) {
                u16 du[512]; FS_Path df; if(R_SUCCEEDED(make_u16(&df, du, 512, p))) FSUSER_DeleteFile(da, df);
                FSUSER_CloseArchive(da);
            }
        }
        char lmsg[88];
        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); web_log(c, lmsg); }
        if(g_settings.netPerfDebug) {
            snprintf(lmsg, sizeof(lmsg), "[打点] %.1fs 收:%.2f 写:%.2f 等:%.2f 刷:%.2f",
                c->elapsedMs / 1000.0,
                (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
            web_log(c, lmsg);
        }
        if(ok) {
            send_r(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11);
            snprintf(c->idleStatus, sizeof(c->idleStatus), "空闲");
            snprintf(lmsg, sizeof(lmsg), "[%s] %.60s", isCia ? "安装CIA" : "保存文件", baseName);
            web_log(c, lmsg);
        } else {
            send_r(c, sock, 500, "Error", "text/plain", errD, strlen(errD));
            snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", c->cancelTransfer ? "已取消传输" : errD);
            snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", c->cancelTransfer ? "已取消" : (strstr(errD, "对方已取消") ? "对方取消" : "失败"), baseName);
            web_log(c, lmsg);
        }
    }

    else if(strcmp(method, "POST") == 0 && strcmp(path, "/api/mkdir") == 0) {
        char rawP[512], p[512]; get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
        FS_Archive arch = c->sdmcArch;
        if(arch) {
            u16 u16b[512]; FS_Path fsp; if(R_SUCCEEDED(make_u16(&fsp, u16b, 512, p))) FSUSER_CreateDirectory(arch, fsp, 0);
                        char lmsg[88]; snprintf(lmsg, sizeof(lmsg), "[新建目录] %.60s", p); web_log(c, lmsg);
        }
        send_r(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11);
    }

    else if(strcmp(method, "POST") == 0 && strcmp(path, "/api/rename") == 0) {
        char rawP[512], rawT[512], p[512], t[512];
        get_qdec(url, "path", rawP, sizeof(rawP)); get_qdec(url, "to", rawT, sizeof(rawT));
        san_sd(rawP, p, sizeof(p)); san_sd(rawT, t, sizeof(t));
        FS_Archive arch = c->sdmcArch;
        if(arch) {
            u16 u1[512], u2[512]; FS_Path f1, f2;
            if(R_SUCCEEDED(make_u16(&f1, u1, 512, p)) && R_SUCCEEDED(make_u16(&f2, u2, 512, t))) {
                if(R_FAILED(FSUSER_RenameFile(arch, f1, arch, f2))) FSUSER_RenameDirectory(arch, f1, arch, f2);
            }
                        char lmsg[88]; snprintf(lmsg, sizeof(lmsg), "[改名/移动] %.58s", t); web_log(c, lmsg);
        }
        send_r(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11);
    }

    else if(strcmp(method, "DELETE") == 0 && strcmp(path, "/api/file") == 0) {
        char rawP[512], p[512]; get_qdec(url, "path", rawP, sizeof(rawP)); san_sd(rawP, p, sizeof(p));
        if(strcmp(p, "/") != 0) {
            FS_Archive arch = c->sdmcArch;
            if(arch) {
                u16 u16b[512]; FS_Path fsp;
                if(R_SUCCEEDED(make_u16(&fsp, u16b, 512, p))) {
                    if(R_FAILED(FSUSER_DeleteFile(arch, fsp))) FSUSER_DeleteDirectoryRecursively(arch, fsp);
                }
                                char lmsg[88]; snprintf(lmsg, sizeof(lmsg), "[已删除] %.60s", p); web_log(c, lmsg);
            }
        }
        send_r(c, sock, 200, "OK", "application/json", "{\"ok\":true}", 11);
    }

    send_r(c, sock, 404, "Not Found", "text/plain", "Not Found", 9);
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

void web_srv_run(const char* ipStr) {
    web_ctx_t* c = (web_ctx_t*)calloc(1, sizeof(web_ctx_t)); if(!c) return;
    c->running = true; c->tcpSock = -1;
    snprintf(c->ipStr, sizeof(c->ipStr), "%s", ipStr);
    snprintf(c->idleStatus, sizeof(c->idleStatus), "等待浏览器访问...");
    FSUSER_OpenArchive(&c->sdmcArch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""));
    c->tcpSock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if(c->tcpSock >= 0) {
        te_configure_listen_socket(c->tcpSock);
        struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(WEB_PORT); a.sin_addr.s_addr = INADDR_ANY;
        if(bind(c->tcpSock, (struct sockaddr*)&a, sizeof(a)) == 0) listen(c->tcpSock, 8);
        else { sock_close_gentle(c->tcpSock); c->tcpSock = -1; snprintf(c->idleStatus, sizeof(c->idleStatus), "端口 8080 绑定失败"); }
    }
    int core = 1; bool n3ds = false;
    if(R_SUCCEEDED(APT_CheckNew3DS(&n3ds)) && n3ds) core = 2;
    c->worker = threadCreate(web_worker, c, 0x14000, 0x18, core, false);
    if(!c->worker && core == 2) c->worker = threadCreate(web_worker, c, 0x14000, 0x18, 1, false);

    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);
    bool needDraw = true, prevAct = false; int botSync = 2;
    u64 prevP = ~0ULL, prevS = ~0ULL, lastDraw = 0; u32 prevLog = ~0U;
    char prevF[256] = {0}, prevSt[160] = {0}, prevId[160] = {0};
    while(aptMainLoop()) {
        hidScanInput(); u32 down = hidKeysDown();
        if(down & KEY_START) break;
        if(down & KEY_B) {
            if(c->tele.active && !c->cancelTransfer) { c->cancelTransfer = true; needDraw = true; }
            else if(!c->tele.active) break;
        }
        if(!c->tele.active && (down & KEY_SELECT)) { settings_menu_run(); needDraw = true; botSync = 2; }
        u64 nowMs = osGetTime();
        if(c->logSeq != prevLog) botSync = 2;
        if(botSync > 0) needDraw = true;
        if(down || c->tele.active != prevAct || c->logSeq != prevLog || strcmp(c->tele.currentFile, prevF) != 0 || strcmp(c->tele.statusText, prevSt) != 0 || strcmp(c->idleStatus, prevId) != 0) needDraw = true;
        else if((c->tele.processed != prevP || c->tele.bytesPerSec != prevS) && (nowMs - lastDraw >= 1000)) needDraw = true;
        if(needDraw) {
            u64 _dk0 = svcGetSystemTick();
            needDraw = false; lastDraw = nowMs;
            prevAct = c->tele.active; prevP = c->tele.processed; prevS = c->tele.bytesPerSec; prevLog = c->logSeq;
            snprintf(prevF, sizeof(prevF), "%s", c->tele.currentFile);
            snprintf(prevSt, sizeof(prevSt), "%s", c->tele.statusText);
            snprintf(prevId, sizeof(prevId), "%s", c->idleStatus);
            fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
            fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(28, 118, 92));
            font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), "Web 文件服务器"); fb_draw_topbar_status();
            u32 _hu = 0, _hf = 0; settings_get_heap_mem(&_hu, &_hf, NULL);
            char t[1024];
            snprintf(t, sizeof(t),
                "地址: http://%s:%d/\n"
                "状态: %s\n"
                "文件: %s\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu\n"
                "块:%luK 缓冲:%luK  内存:用%.1f/剩%.1fM\n"
                "请求: %.42s",
                c->ipStr, WEB_PORT,
                c->tele.active ? c->tele.statusText : c->idleStatus,
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                ((c->tele.active && c->startMs > 0 && osGetTime() >= c->startMs) ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount,
                (unsigned long)(te_get_block_size() / 1024), (unsigned long)(te_get_sock_buf_size() / 1024),
                _hu / 1048576.0, _hf / 1048576.0,
                c->lastReq[0] ? c->lastReq : "-");
            int _ty = font12_draw_text(GFX_TOP, 12, 30, 376, RGB8(230, 236, 245), t);
            if(g_settings.netPerfDebug) {
                char _pl[128];
                snprintf(_pl, sizeof(_pl), "打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs",
                    (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
                    (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
                    (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
                    (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
                font12_draw_text(GFX_TOP, 12, _ty + 2, 376, RGB8(147, 197, 253), _pl);
            }
            fb_draw_progress(GFX_TOP, 12, 206, 376, 18, c->tele.total ? (float)c->tele.processed/(float)c->tele.total : 0.0f, RGB8(52, 199, 89), RGB8(34, 40, 52), RGB8(90, 105, 130));

            if(botSync > 0) {
            botSync--;
            fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
            font12_draw_text(GFX_BOTTOM, 12, 12, 296, RGB8(130, 230, 190), "操作日志:");
            int ly = 32;
            for(int i = 0; i < c->logCnt && ly < 194; i++) ly = font12_draw_text(GFX_BOTTOM, 12, ly, 296, RGB8(220, 230, 242), c->logs[i]);
            font12_draw_text(GFX_BOTTOM, 12, 214, 296, RGB8(148, 163, 184), "[SEL]设置   [B]取消/返回   [START]退出");
            }
            gfxFlushBuffers();
            gfxSwapBuffers();
            if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);
        }
        gspWaitForVBlank();
    }
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    c->running = false;
    if(c->tcpSock >= 0) { sock_close_gentle(c->tcpSock); c->tcpSock = -1; }
    if(c->worker) { threadJoin(c->worker, U64_MAX); threadFree(c->worker); }
    if(c->sdmcArch) FSUSER_CloseArchive(c->sdmcArch);
    free(c);
}
