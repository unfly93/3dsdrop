#include "localsend_srv.h"
#include "cia_install.h"
#include "font12.h"
#include "sound.h"
#include "transfer_engine.h"
#include "settings.h"
#include "dir_picker.h"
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

static const char* const LS_DIRS[] = {"sdmc:/LocalSend","sdmc:/","sdmc:/3ds","sdmc:/roms","sdmc:/luma/titles"};
#define LS_DIR_CNT (sizeof(LS_DIRS)/sizeof(LS_DIRS[0]))

typedef struct { char id[64], name[256], token[32]; u64 size; } ls_file_t;
typedef struct {
    volatile bool running; volatile bool cancelTransfer; volatile bool ciaInstallMode; Thread worker; int tcpSock, udpSock;
    ls_file_t files[LS_MAX_FILES]; int fileCount;
    char dirs[LS_MAX_DIRS][256]; int dirCount;
    char saveDir[256]; int presetIdx; char ipStr[32], idleStatus[160];
    char logs[8][88]; int logCnt; u32 logSeq;
    u32 peakBps, avgBps, elapsedMs; u64 startMs;
    volatile int batchPending; volatile u64 batchLastMs;
    te_telemetry_t tele;
} ls_ctx_t;

static void ls_log(ls_ctx_t* c, const char* msg) {
    if(c->logCnt < 8) { snprintf(c->logs[c->logCnt++], 88, "%s", msg); }
    else { memmove(c->logs[0], c->logs[1], sizeof(c->logs[0]) * 7); snprintf(c->logs[7], 88, "%s", msg); }
    c->logSeq++;
}

static void norm_dir(char* d) {
    if(!d[0]) { strcpy(d, "sdmc:/LocalSend"); return; }
    if(strncmp(d, "sdmc:/", 6) != 0) { char t[256]; snprintf(t, sizeof(t), d[0]=='/'?"sdmc:%s":"sdmc:/%s", d); snprintf(d, 256, "%s", t); }
    size_t l = strlen(d); while(l > 6 && d[l-1] == '/') d[--l] = '\0';
}
static void save_dir(const char* d) { mkdir("sdmc:/3ds", 0777); FILE* fp = fopen(LS_CFG_PATH, "w"); if(fp) { fprintf(fp, "%s\n", d); fclose(fp); } }
static void save_dirs(ls_ctx_t* c) {
    mkdir("sdmc:/3ds", 0777);
    FILE* fp = fopen(LS_DIRS_FILE, "w");
    if(fp) { for(int i = 0; i < c->dirCount; i++) fprintf(fp, "%s\n", c->dirs[i]); fclose(fp); }
    save_dir(c->saveDir);
}
static void load_dir(ls_ctx_t* c) {
    c->dirCount = 0;
    FILE* fp = fopen(LS_DIRS_FILE, "r");
    if(fp) {
        char line[256];
        while(c->dirCount < LS_MAX_DIRS && fgets(line, sizeof(line), fp)) {
            char* nl = strpbrk(line, "\r\n"); if(nl) *nl = '\0';
            if(!line[0]) continue;
            norm_dir(line);
            snprintf(c->dirs[c->dirCount++], 256, "%s", line);
        }
        fclose(fp);
    }
    if(c->dirCount == 0) {
        for(int i = 0; i < (int)LS_DIR_CNT && c->dirCount < LS_MAX_DIRS; i++)
            snprintf(c->dirs[c->dirCount++], 256, "%s", LS_DIRS[i]);
    }
    snprintf(c->saveDir, sizeof(c->saveDir), "%s", c->dirs[0]);
    c->presetIdx = 0;
    FILE* cf = fopen(LS_CFG_PATH, "r");
    if(cf) {
        char cur[256] = {0};
        if(fgets(cur, sizeof(cur), cf)) {
            char* nl = strpbrk(cur, "\r\n"); if(nl) *nl = '\0';
            if(cur[0]) {
                norm_dir(cur);
                snprintf(c->saveDir, sizeof(c->saveDir), "%s", cur);
                for(int i = 0; i < c->dirCount; i++) if(strcmp(c->dirs[i], cur) == 0) { c->presetIdx = i; break; }
            }
        }
        fclose(cf);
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
    snprintf(p, sizeof(p), "{\"alias\":\"Nintendo 3DS (Lite)\",\"version\":\"2.1\",\"deviceModel\":\"Nintendo 3DS\",\"deviceType\":\"handheld\",\"fingerprint\":\"3ds-localsend-lite-001\",\"port\":%d,\"protocol\":\"http\",\"download\":false,\"announce\":%s}", LS_PORT, ann?"true":"false");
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

typedef struct {
    int sock; volatile bool* running; volatile bool* cancel; const u8* preBuf; int preLen, prePos;
    u8* rxBuf; int rxPos, rxLen, rxCap; bool isChunked, hasCL, chunkCrlf, eof, err;
    u64 contentRem, chunkRem;
} br_t;

static bool hdr_chunked(const char* h) {
    for(const char* p = h; *p; ) {
        if(strncasecmp(p, "Transfer-Encoding:", 18)==0) {
            const char* e = strstr(p, "\r\n"); if(!e) e = p + strlen(p);
            for(const char* s = p + 18; s + 7 <= e; s++) if(strncasecmp(s, "chunked", 7)==0) return true;
        }
        const char* nl = strstr(p, "\r\n"); if(!nl) break; p = nl + 2;
    }
    return false;
}
static bool hdr_cl(const char* h, u64* out) {
    for(const char* p = h; *p; ) {
        if(strncasecmp(p, "Content-Length:", 15)==0) { *out = strtoull(p + 15, NULL, 10); return true; }
        const char* nl = strstr(p, "\r\n"); if(!nl) break; p = nl + 2;
    }
    return false;
}
static int ls_recv(br_t* r, u8* dst, int len) {
    u64 t0 = osGetTime();
    while(*r->running) {
        if(r->cancel && *r->cancel) { errno = ECANCELED; return -1; }
        int n = te_recv_chunk(r->sock, dst, len, r->running, 500);
        if(n >= 0) return n;
        if(errno != ETIMEDOUT) return -1;
        if(osGetTime() - t0 >= 8000) { errno = ETIMEDOUT; return -1; }
    }
    errno = ECANCELED; return -1;
}
static bool br_fill(br_t* r) {
    r->rxPos = r->rxLen = 0;
    if(r->prePos < r->preLen) {
        int n = r->preLen - r->prePos; if(n > r->rxCap) n = r->rxCap;
        memcpy(r->rxBuf, r->preBuf + r->prePos, (size_t)n); r->prePos += n; r->rxLen = n; return true;
    }
    if(r->cancel && *r->cancel) { r->err = true; return false; }
    int n = ls_recv(r, r->rxBuf, r->rxCap);
    if(r->cancel && *r->cancel) { r->err = true; return false; }
    if(n > 0) { r->rxLen = n; return true; }
    if(n == 0) r->eof = true; else r->err = true; return false;
}
static inline bool br_byte(br_t* r, u8* out) {
    if(r->rxPos < r->rxLen) { *out = r->rxBuf[r->rxPos++]; return true; }
    if(!br_fill(r)) { r->err = true; return false; }
    *out = r->rxBuf[r->rxPos++]; return true;
}
static int br_raw(br_t* r, u8* dst, u32 len) {
    if(!len) return 0;
    if(r->rxPos < r->rxLen) { u32 av = (u32)(r->rxLen - r->rxPos), tk = len < av ? len : av; memcpy(dst, r->rxBuf + r->rxPos, tk); r->rxPos += (int)tk; return (int)tk; }
    if(r->prePos < r->preLen) { u32 av = (u32)(r->preLen - r->prePos), tk = len < av ? len : av; memcpy(dst, r->preBuf + r->prePos, tk); r->prePos += (int)tk; return (int)tk; }
    if((int)len >= r->rxCap || !r->isChunked) {
        if(r->cancel && *r->cancel) { r->err = true; return -1; }
        int n = ls_recv(r, dst, (int)len);
        if(r->cancel && *r->cancel) { r->err = true; return -1; }
        if(n <= 0) { if(n < 0) r->err = true; else r->eof = true; }
        return n;
    }
    if(!br_fill(r)) return r->err ? -1 : 0;
    u32 av = (u32)r->rxLen, tk = len < av ? len : av; memcpy(dst, r->rxBuf, tk); r->rxPos = (int)tk; return (int)tk;
}

static int br_read(br_t* r, u8* dst, u32 maxLen) {
    if(r->err) return -1;
    if(r->eof) return 0;
    if(!r->isChunked) {
        if(r->hasCL) {
            if(!r->contentRem) { r->eof = true; return 0; }
            u32 w = r->contentRem < maxLen ? (u32)r->contentRem : maxLen;
            int n = br_raw(r, dst, w);
            if(n > 0) { r->contentRem -= (u64)n; if(!r->contentRem) r->eof = true; return n; }
            r->err = true; return -1;
        }
        int n = br_raw(r, dst, maxLen); if(n == 0) r->eof = true; return n;
    }
    while(!r->eof && !r->err) {
        if(r->chunkRem > 0) {
            u32 w = r->chunkRem < maxLen ? (u32)r->chunkRem : maxLen;
            int n = br_raw(r, dst, w);
            if(n > 0) { r->chunkRem -= (u64)n; if(!r->chunkRem) r->chunkCrlf = true; return n; }
            r->err = true; return -1;
        }
        if(r->chunkCrlf) { u8 ch = 0; while(br_byte(r, &ch)) if(ch == '\n') break; if(r->err) return -1; r->chunkCrlf = false; }
        u64 sz = 0; bool got = false, ext = false; u8 ch = 0;
        while(br_byte(r, &ch)) {
            if(ch == '\n') break;
            if(ch == '\r') continue;
            if(ch == ';') { ext = true; continue; }
            if(!ext) {
                int hv = (ch>='0'&&ch<='9') ? ch-'0' : (ch>='a'&&ch<='f') ? 10+ch-'a' : (ch>='A'&&ch<='F') ? 10+ch-'A' : -1;
                if(hv >= 0) { sz = (sz << 4) | (u64)hv; got = true; }
            }
        }
        if(r->err || !got) { r->err = true; return -1; }
        if(!sz) { int ll = 0; while(br_byte(r, &ch)) { if(ch=='\n') { if(!ll) break; ll=0; } else if(ch!='\r') ll++; } r->eof = true; return 0; }
        r->chunkRem = sz;
    }
    return r->err ? -1 : 0;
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
    u64 contentLen = 0; bool hasCL = hdr_cl(hdr, &contentLen), isChunked = hdr_chunked(hdr);

    int rxCap = (int)settings_get_ls_rx_buf_bytes();
    u8* rxBuf = (u8*)malloc((size_t)rxCap);
    if(!rxBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); close(sock); return; }

    br_t br = {0};
    br.sock = sock; br.running = &c->running; br.cancel = &c->cancelTransfer; br.preBuf = (const u8*)(hdr + hdrBytes);
    br.preLen = hdrLen - hdrBytes; br.rxBuf = rxBuf; br.rxCap = rxCap;
    br.isChunked = isChunked; br.hasCL = hasCL; br.contentRem = contentLen;

    const char* infoJson = "{\"alias\":\"Nintendo 3DS (Lite)\",\"version\":\"2.1\",\"deviceModel\":\"Nintendo 3DS\",\"deviceType\":\"handheld\",\"fingerprint\":\"3ds-localsend-lite-001\",\"port\":53317,\"protocol\":\"http\",\"download\":false}";
    if(strncmp(path, "/api/localsend/v2/info", 22)==0 || strncmp(path, "/api/localsend/v2/register", 26)==0) {
        u8 drain[512]; while((hasCL || isChunked) && !br.eof && !br.err && c->running) { if(br_read(&br, drain, sizeof(drain)) <= 0) break; }
        send_resp(sock, 200, "OK", "application/json", infoJson); free(rxBuf); close(sock); return;
    }
    if(strncmp(path, "/api/localsend/v2/cancel", 24)==0) {
        c->batchPending = 0;
        snprintf(c->idleStatus, sizeof(c->idleStatus), "对方已取消传输");
        ls_log(c, "[对方取消] 传输已中止");
        send_resp(sock, 200, "OK", "application/json", "{}"); free(rxBuf); close(sock); return;
    }
    if(strncmp(path, "/api/localsend/v2/prepare-upload", 32)==0) {
        size_t cap = hasCL ? (size_t)contentLen + 1 : 65536;
        char* jbuf = (char*)calloc(1, cap);
        if(!jbuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
        size_t used = 0;
        while(used + 1 < cap && c->running) { int n = br_read(&br, (u8*)jbuf + used, (u32)(cap - 1 - used)); if(n > 0) used += (size_t)n; else break; }
        jbuf[used] = '\0';
        json_error_t jerr; json_t* root = json_loads(jbuf, 0, &jerr); free(jbuf);
        if(!root) { send_resp(sock, 400, "Bad Request", "text/plain", "Invalid JSON"); free(rxBuf); close(sock); return; }
        c->fileCount = 0; json_t* filesObj = json_object_get(root, "files"); json_t* respFiles = json_object();
        const char* key; json_t* val;
        json_object_foreach(filesObj, key, val) {
            if(c->fileCount >= LS_MAX_FILES) break;
            ls_file_t* f = &c->files[c->fileCount];
            snprintf(f->id, sizeof(f->id), "%s", key);
            const char* fn = json_string_value(json_object_get(val, "fileName"));
            san_rel(fn ? fn : key, f->name, sizeof(f->name));
            f->size = (u64)json_integer_value(json_object_get(val, "size"));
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

        c->cancelTransfer = false;
        u64 totalSize = hasCL ? contentLen : target->size;
        bool isCia = c->ciaInstallMode && cia_ends_with_ext(target->name), ok = true;
        u8* initBuf = NULL; u32 initLen = 0; char errDetail[160] = "Transfer failed";

        u32 reqBlk = te_get_block_size();
        u64 initRecvTicks = 0;
        if(isCia) {
            while(reqBlk >= 128 * 1024 && !initBuf) {
                initBuf = (u8*)memalign(0x1000, reqBlk);
                if(!initBuf) reqBlk /= 2;
            }
            if(!initBuf) { send_resp(sock, 500, "Internal Server Error", "text/plain", "OOM"); free(rxBuf); close(sock); return; }
            while(initLen < reqBlk && c->running) {
                u64 _rk0 = svcGetSystemTick();
                int r = br_read(&br, initBuf + initLen, reqBlk - initLen);
                initRecvTicks += (svcGetSystemTick() - _rk0);
                if(r > 0) initLen += (u32)r; else if(r == 0) break;
                else { ok = false; snprintf(errDetail, sizeof(errDetail), "Recv CIA hdr failed"); break; }
            }
            if(ok && (initLen < LS_CIA_HDR_MIN || *(u16*)initBuf != 0x2020)) {
                ok = false; snprintf(errDetail, sizeof(errDetail), "Bad CIA magic (%02X %02X)", initBuf[0], initBuf[1]);
            }
        }

        te_session_t sess = {0};
        if(ok) ok = te_session_begin_ex(&sess, &c->tele, target->name, c->saveDir, totalSize, initBuf, initLen, isCia, errDetail, sizeof(errDetail));
        if(ok) c->tele.recvTicks += initRecvTicks;
        free(initBuf);

        u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;
        c->peakBps = 0; c->avgBps = 0; c->elapsedMs = 0; c->startMs = osGetTime();
        u64 writtenTotal = initLen, lastTime = c->startMs; u32 bytesSince = initLen;
        while(ok && c->running && !c->cancelTransfer) {
            u8* slotBuf = NULL; u32 slotIdx = 0;
            if(c->cancelTransfer) { ok = false; snprintf(errDetail, sizeof(errDetail), "已取消"); break; }
            if(!te_session_acquire_slot(&sess, &slotBuf, &slotIdx, &c->running, errDetail, sizeof(errDetail))) { ok = false; snprintf(errDetail, sizeof(errDetail), c->cancelTransfer ? "已取消" : "队列错误"); break; }
            u32 chunkLen = 0; bool hitEof = false;
            while(chunkLen < sessBlk && c->running && !c->cancelTransfer) {
                u64 _rk0 = svcGetSystemTick();
                int r = br_read(&br, slotBuf + chunkLen, sessBlk - chunkLen);
                c->tele.recvTicks += (svcGetSystemTick() - _rk0);
                if(r > 0) chunkLen += (u32)r; else if(r == 0) { hitEof = true; break; }
                else { ok = false; bool peerStop = (!c->cancelTransfer && (errno == ECONNRESET || errno == EPIPE || errno == ECONNABORTED)); snprintf(errDetail, sizeof(errDetail), c->cancelTransfer ? "已取消" : (peerStop ? "对方已取消传输" : "读取错误 %d"), errno); break; }
            }
            if(!ok) break;
            if(chunkLen == 0) {
                if(hitEof) {
                    if(hasCL && contentLen > 0 && writtenTotal < contentLen) {
                        ok = false;
                        snprintf(errDetail, sizeof(errDetail), "对方已取消传输");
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
            if(now - lastTime >= 500) {
                u32 curB = (u32)(bytesSince / ((now - lastTime) / 1000.0f));
                c->tele.bytesPerSec = curB;
                if(curB > c->peakBps) c->peakBps = curB;
                if(now > c->startMs) c->avgBps = (u32)(writtenTotal / ((now - c->startMs) / 1000.0f));
                bytesSince = 0; lastTime = now;
            }
        }
        bool wasCanceled = c->cancelTransfer;
        c->cancelTransfer = false;
        if(sess.tele) ok = te_session_end(&sess, ok, totalSize, errDetail, sizeof(errDetail));
        if(ok && c->batchPending > 0) c->batchPending--; else if(!ok) c->batchPending = 0;
        c->batchLastMs = osGetTime();
        c->elapsedMs = (u32)(osGetTime() - c->startMs);
        if(!ok && !isCia) {
            char delPath[512];
            snprintf(delPath, sizeof(delPath), "%s/%s", c->saveDir, target->name);
            remove(delPath);
        }
        free(rxBuf);
        char lmsg[88];
        if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); ls_log(c, lmsg); }
        if(g_settings.netPerfDebug) {
            snprintf(lmsg, sizeof(lmsg), "[打点] %.1fs 收:%.2f 写:%.2f 等:%.2f 刷:%.2f",
                c->elapsedMs / 1000.0,
                (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
                (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
            ls_log(c, lmsg);
        }
        if(ok) {
            send_resp(sock, 200, "OK", "text/plain", "");
            snprintf(c->idleStatus, sizeof(c->idleStatus), "空闲");
            sound_play_ok();
            snprintf(lmsg, sizeof(lmsg), "[%s] %.60s", isCia ? "安装CIA" : "保存文件", target->name);
            ls_log(c, lmsg);
        } else {
            bool isPeer = (!wasCanceled && strstr(errDetail, "对方已取消") != NULL);
            if(!wasCanceled) sound_play_err();
            send_resp(sock, 500, "Internal Server Error", "text/plain", errDetail);
            snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", wasCanceled ? "已取消传输" : errDetail);
            snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", wasCanceled ? "已取消" : (isPeer ? "对方取消" : "失败"), target->name);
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
        if(c->tcpSock >= 0) { struct sockaddr_in ca; socklen_t cl = sizeof(ca); int cs = accept(c->tcpSock, (struct sockaddr*)&ca, &cl); if(cs >= 0) { handle_client(c, cs); continue; } }
        svcSleepThread(15 * 1000 * 1000LL);
    }
}
static void dir_swkbd(ls_ctx_t* c) {
    int cur = c->presetIdx;
    if(cur < 0 || cur >= c->dirCount) cur = 0;
    bool dirty = true;
    while(aptMainLoop()) {
        hidScanInput(); u32 d = hidKeysDown();
        if(d & KEY_B) { save_dirs(c); break; }
        if(d & KEY_UP) { cur = (cur - 1 + c->dirCount) % c->dirCount; dirty = true; }
        if(d & KEY_DOWN) { cur = (cur + 1) % c->dirCount; dirty = true; }
        if((d & KEY_L) && cur > 0) {
            char tmp[256]; memcpy(tmp, c->dirs[cur], 256); memcpy(c->dirs[cur], c->dirs[cur-1], 256); memcpy(c->dirs[cur-1], tmp, 256);
            if(c->presetIdx == cur) c->presetIdx = cur - 1; else if(c->presetIdx == cur - 1) c->presetIdx = cur;
            cur--; save_dirs(c); dirty = true;
        }
        if((d & KEY_R) && cur + 1 < c->dirCount) {
            char tmp[256]; memcpy(tmp, c->dirs[cur], 256); memcpy(c->dirs[cur], c->dirs[cur+1], 256); memcpy(c->dirs[cur+1], tmp, 256);
            if(c->presetIdx == cur) c->presetIdx = cur + 1; else if(c->presetIdx == cur + 1) c->presetIdx = cur;
            cur++; save_dirs(c); dirty = true;
        }
        if(d & KEY_A) {
            c->presetIdx = cur; snprintf(c->saveDir, sizeof(c->saveDir), "%s", c->dirs[cur]);
            save_dirs(c); break;
        }
        if((d & KEY_X) && c->dirCount < LS_MAX_DIRS) {
            SwkbdState swkbd; char buf[256] = {0};
            swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, sizeof(buf) - 1);
            swkbdSetHintText(&swkbd, "输入新目录 (如 sdmc:/roms)");
            swkbdSetInitialText(&swkbd, "sdmc:/");
            swkbdSetValidation(&swkbd, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
            if(swkbdInputText(&swkbd, buf, sizeof(buf)) == SWKBD_BUTTON_CONFIRM && buf[0]) {
                norm_dir(buf);
                snprintf(c->dirs[c->dirCount], 256, "%s", buf);
                cur = c->dirCount++; save_dirs(c);
            }
            dirty = true;
        }
        if((d & KEY_Y) && c->dirCount > 1) {
            for(int i = cur; i + 1 < c->dirCount; i++) memcpy(c->dirs[i], c->dirs[i+1], 256);
            c->dirCount--;
            if(cur >= c->dirCount) cur = c->dirCount - 1;
            if(c->presetIdx >= c->dirCount) c->presetIdx = c->dirCount - 1;
            snprintf(c->saveDir, sizeof(c->saveDir), "%s", c->dirs[c->presetIdx]);
            save_dirs(c); dirty = true;
        }
        if(dirty) {
            dirty = false;
            fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
            fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(32, 82, 136));
            char hd[64]; snprintf(hd, sizeof(hd), "自定义目录列表 (%d/%d)", c->dirCount, LS_MAX_DIRS);
            font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), hd); fb_draw_topbar_status();
            int topIdx = cur >= 10 ? cur - 9 : 0;
            for(int i = topIdx; i < c->dirCount && i < topIdx + 10; i++) {
                int y = 30 + (i - topIdx) * 20;
                if(i == cur) fb_fill_rect(GFX_TOP, 8, y - 2, 384, 18, RGB8(37, 99, 235));
                char line[280];
                snprintf(line, sizeof(line), "%s%d. %s", (i == c->presetIdx) ? "* " : "  ", i + 1, c->dirs[i]);
                font12_draw_text(GFX_TOP, 12, y, 376, i == cur ? RGB8(255,255,255) : RGB8(220,230,242), line);
            }
            fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
            font12_draw_text(GFX_BOTTOM, 14, 24, 292, RGB8(140, 190, 255), "目录列表操作:");
            font12_draw_text(GFX_BOTTOM, 14, 52, 292, RGB8(230, 236, 245),
                "[上/下] 选择目录\n"
                "[A] 设为当前保存目录\n"
                "[X] 添加新目录\n"
                "[Y] 删除选中目录\n"
                "[L / R] 上移 / 下移顺序\n"
                "[B] 保存并返回");
            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();
    }
}

void localsend_srv_run(const char* ipStr) {
    ls_ctx_t* c = (ls_ctx_t*)calloc(1, sizeof(ls_ctx_t)); if(!c) return;
    c->running = true; c->ciaInstallMode = true; c->tcpSock = c->udpSock = -1;
    snprintf(c->ipStr, sizeof(c->ipStr), "%s", ipStr);
    snprintf(c->idleStatus, sizeof(c->idleStatus), "等待 LocalSend 发送...");
    dir_picker_load_current(c->saveDir, sizeof(c->saveDir));

    c->tcpSock = socket(AF_INET, SOCK_STREAM, 0);
    if(c->tcpSock >= 0) {
        te_configure_listen_socket(c->tcpSock);
        struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(LS_PORT); a.sin_addr.s_addr = INADDR_ANY;
        if(bind(c->tcpSock, (struct sockaddr*)&a, sizeof(a)) == 0) listen(c->tcpSock, 4);
        else { close(c->tcpSock); c->tcpSock = -1; snprintf(c->idleStatus, sizeof(c->idleStatus), "端口 53317 绑定失败"); }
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
        if(!c->tele.active) {
            if(down & KEY_Y) { c->ciaInstallMode = !c->ciaInstallMode; ls_log(c, c->ciaInstallMode ? "[模式] CIA自动安装" : "[模式] 仅保存文件(不安装)"); needDraw = true; }
            else if(down & KEY_X) { dir_picker_run(c->saveDir, sizeof(c->saveDir)); needDraw = true; botSync = 2; }
            else if(down & KEY_SELECT) { settings_menu_run(); needDraw = true; botSync = 2; }
        }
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
            fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(32, 82, 136));
            font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), "LocalSend 接收器"); fb_draw_topbar_status();
            u32 _hu = 0, _hf = 0; settings_get_heap_mem(&_hu, &_hf, NULL);
            char t[1024];
            snprintf(t, sizeof(t),
                "地址: %s:%d   目录: %s\n"
                "状态: %s   [CIA:%s]\n"
                "文件: %s\n"
                "进度: %.2f / %.2f MiB (%.1f%%)\n"
                "速度: %.2f MiB/s  峰值: %.2f  均速: %.2f\n"
                "耗时: %.1f 秒   队列: %lu/%lu   满等: %lu\n"
                "块:%luK 缓冲:%luK  内存:用%.1f/剩%.1fM",
                c->ipStr, LS_PORT, c->saveDir,
                c->tele.active ? c->tele.statusText : c->idleStatus, c->ciaInstallMode ? "自动安装" : "仅保存",
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                (c->tele.active ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
                (unsigned long)c->tele.queueUsed, (unsigned long)c->tele.queueSlots, (unsigned long)c->tele.waitFullCount,
                (unsigned long)(te_get_block_size() / 1024), (unsigned long)(te_get_sock_buf_size() / 1024),
                _hu / 1048576.0, _hf / 1048576.0);
            int _ty = font12_draw_text(GFX_TOP, 12, 32, 376, RGB8(230, 236, 245), t);
            if(g_settings.netPerfDebug) {
                char _pl[128];
                snprintf(_pl, sizeof(_pl), "打点: 收%.2fs 写%.2fs 等%.2fs 刷%.2fs",
                    (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
                    (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
                    (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
                    (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
                font12_draw_text(GFX_TOP, 12, _ty + 2, 376, RGB8(147, 197, 253), _pl);
            }
            fb_draw_progress(GFX_TOP, 12, 204, 376, 20, c->tele.total ? (float)c->tele.processed/(float)c->tele.total : 0.0f, RGB8(52, 199, 89), RGB8(34, 40, 52), RGB8(90, 105, 130));

            if(botSync > 0) {
            botSync--;
            fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
            font12_draw_text(GFX_BOTTOM, 12, 12, 296, RGB8(140, 190, 255), "操作日志:");
            int ly = 32;
            for(int i = 0; i < c->logCnt && ly < 192; i++) ly = font12_draw_text(GFX_BOTTOM, 12, ly, 296, RGB8(220, 230, 242), c->logs[i]);
            font12_draw_text(GFX_BOTTOM, 12, 202, 296, RGB8(148, 163, 184), "[X]选目录 [Y]切CIA模式 [SEL]设置 [B]取消/返回");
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
    if(c->tcpSock >= 0) { close(c->tcpSock); c->tcpSock = -1; }
    if(c->udpSock >= 0) { close(c->udpSock); c->udpSock = -1; }
    if(c->worker) { threadJoin(c->worker, U64_MAX); threadFree(c->worker); }
    free(c);
}
