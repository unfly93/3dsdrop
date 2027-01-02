#include "bridge_srv.h"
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
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

#define BR_TCP_PORT 5000
#define BR_UDP_PORT 5001
#define BR_DISC_REQ "CIA_BRIDGE_DISCOVER_V1"
#define BR_DISC_RSP "CIA_BRIDGE_FBI_V1;tcp=5000"

typedef struct {
    volatile bool running, cancelTransfer, useZlib, batchActive, ciaInstallMode;
    Thread worker; int tcpSock, udpSock;
    char ipStr[32], saveDir[256], idleStatus[160];
    net_log_t log;
    u32 peakBps, avgBps, elapsedMs; u64 startMs;
    te_telemetry_t tele;
} br_ctx_t;

static void br_log(br_ctx_t* c, const char* msg) { net_log_add(&c->log, msg); }
static int br_recv(int sock, u8* dst, int len, volatile bool* run, volatile bool* cancel) {
    u64 t0 = osGetTime();
    while(*run) {
        if(cancel && *cancel) { errno = ECANCELED; return -1; }
        int n = te_recv_chunk(sock, dst, len, run, 500);
        if(n >= 0) return n;
        if(errno != ETIMEDOUT) return -1;
        if(osGetTime() - t0 >= 8000) { errno = ETIMEDOUT; return -1; }
    }
    errno = ECANCELED; return -1;
}
static bool parse_url(const char* url, char* host, size_t hsz, int* port, char* path, size_t psz) {
    if(strncmp(url, "http://", 7) != 0) return false;
    const char* p = url + 7; const char* sl = strchr(p, '/'); const char* cl = strchr(p, ':');
    const char* hend = (cl && (!sl || cl < sl)) ? cl : (sl ? sl : p + strlen(p));
    size_t hl = (size_t)(hend - p); if(!hl || hl >= hsz) return false;
    memcpy(host, p, hl); host[hl] = '\0';
    *port = (cl && (!sl || cl < sl)) ? atoi(cl + 1) : 80;
    snprintf(path, psz, "%s", sl ? sl : "/");
    return (*port > 0 && *port <= 65535);
}
static void url_basename(const char* path, char* out, size_t sz) {
    const char* q = strchr(path, '?'); size_t plen = q ? (size_t)(q - path) : strlen(path);
    const char* sl = path; for(size_t i = 0; i < plen; i++) if(path[i] == '/') sl = path + i + 1;
    size_t j = 0;
    for(const char* p = sl; p < path + plen && j + 1 < sz; p++) {
        if(*p == '%' && p + 2 < path + plen) { char hx[3] = {p[1], p[2], 0}; out[j++] = (char)strtol(hx, NULL, 16); p += 2; }
        else out[j++] = *p;
    }
    out[j] = '\0'; if(!j) snprintf(out, sz, "download.cia");
}



static bool bridge_fetch_one(br_ctx_t* c, const char* url) {
    char host[64], path[512], name[256], errD[160];
    snprintf(errD, sizeof(errD), "%s", TR(STR_ST_TRANSFER_FAILED));
    int port = 80;
    if(!parse_url(url, host, sizeof(host), &port, path, sizeof(path))) { br_log(c, TR(STR_BR_ERR_URL)); return false; }
    url_basename(path, name, sizeof(name));

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if(s < 0) { br_log(c, TR(STR_BR_ERR_SOCK)); return false; }
    struct sockaddr_in sa = {0}; sa.sin_family = AF_INET; sa.sin_port = htons((u16)port); sa.sin_addr.s_addr = inet_addr(host);
    if(connect(s, (struct sockaddr*)&sa, sizeof(sa)) != 0) { close(s); br_log(c, TR(STR_BR_ERR_CONN)); return false; }
    te_configure_client_socket(s);

    u8 zlvlIdx = (g_settings.netZlibLevelIdx < CFG_ZLVL_COUNT) ? g_settings.netZlibLevelIdx : CFG_ZLVL_6;
    u8 zlvl = c->useZlib ? g_cfgZlibLevelVals[zlvlIdx] : 0;
    char req[768];
    int rn = 0;
    if(zlvl > 0) {
        rn = snprintf(req, sizeof(req),
            "GET %s HTTP/1.1\r\nHost: %s:%d\r\nAccept-Encoding: gzip, deflate\r\nX-Zlib-Level: %u\r\nConnection: close\r\n\r\n",
            path, host, port, (unsigned)zlvl);
    } else {
        rn = snprintf(req, sizeof(req),
            "GET %s HTTP/1.1\r\nHost: %s:%d\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",
            path, host, port);
    }
    te_send_all(s, req, (size_t)rn);

    char hdr[4096]; int hlen = 0; char* bend = NULL;
    while(hlen < (int)sizeof(hdr) - 1 && c->running && !c->cancelTransfer) {
        int r = br_recv(s, (u8*)hdr + hlen, (int)sizeof(hdr) - 1 - hlen, &c->running, &c->cancelTransfer);
        if(r <= 0) break;
        hlen += r; hdr[hlen] = '\0';
        if((bend = strstr(hdr, "\r\n\r\n")) != NULL) break;
    }
    if(!bend) { close(s); br_log(c, TR(STR_BR_ERR_HDR)); return false; }
    int code = 0; sscanf(hdr, "HTTP/%*s %d", &code);
    if(code != 200) { close(s); snprintf(errD, sizeof(errD), TR(STR_BR_ERR_HTTP_FMT), code); br_log(c, errD); return false; }

    u64 contentLen = 0, rawContentLen = 0; bool isZlib = false, isChunked = false;
    for(const char* p = hdr; p < bend; ) {
        const char* nl = strstr(p, "\r\n");
        const char* lineEnd = (nl && nl < bend) ? nl : bend;
        if(strncasecmp(p, "Content-Length:", 15) == 0) {
            contentLen = strtoull(p + 15, NULL, 10);
        } else if(strncasecmp(p, "X-Raw-Content-Length:", 21) == 0) {
            rawContentLen = strtoull(p + 21, NULL, 10);
        } else if(strncasecmp(p, "Content-Encoding:", 17) == 0) {
            if(http_hdr_line_has_ci(p + 17, lineEnd, "gzip") || http_hdr_line_has_ci(p + 17, lineEnd, "deflate")) isZlib = true;
        } else if(strncasecmp(p, "Transfer-Encoding:", 18) == 0) {
            if(http_hdr_line_has_ci(p + 18, lineEnd, "chunked")) isChunked = true;
        }
        if(!nl || nl >= bend) break;
        p = nl + 2;
    }
    u8 hsRx[4096];
    http_stream_t bs;
    http_stream_init(&bs, s, &c->running, &c->cancelTransfer, (const u8*)(bend + 4), hlen - (int)(bend + 4 - hdr), hsRx, (int)sizeof(hsRx), isChunked, (!isZlib && !isChunked && contentLen > 0), contentLen);

    bool isCia = c->ciaInstallMode && cia_ends_with_ext(name), ok = true, zDone = false;
    u64 expectTot = isZlib ? rawContentLen : (isChunked ? 0 : contentLen);
    u32 zInSz = g_cfgZlibInBytes[g_settings.netZlibInIdx < CFG_ZIN_COUNT ? g_settings.netZlibInIdx : CFG_ZIN_32K];
    z_stream zs = {0}; u8* zIn = NULL;
    if(isZlib) {
        zIn = (u8*)malloc(zInSz);
        if(!zIn || inflateInit2(&zs, 15 + 32) != Z_OK) { free(zIn); close(s); br_log(c, TR(STR_BR_ERR_ZINIT)); return false; }
    }

    u32 reqBlk = te_get_block_size();
    u32 initCap = 32 * 1024;
    u8* initBuf = isCia ? (u8*)memalign(0x1000, initCap) : NULL;
    u32 initLen = 0;
    u64 initRecvTicks = 0;
    if(isCia && !initBuf) ok = false;
    u64 _irk0 = svcGetSystemTick();
    while(ok && isCia && initLen < initCap && c->running && !c->cancelTransfer) {
        if(!isZlib) {
            int r = http_stream_read(&bs, initBuf + initLen, initCap - initLen);
            if(r > 0) initLen += (u32)r;
            else if(r == 0) break;
            else { ok = false; snprintf(errD, sizeof(errD), "%s", isChunked ? TR(STR_BR_ERR_CHUNK_HDR) : TR(STR_BR_ERR_RD)); break; }
        } else {
            bool inEof = false;
            if(zs.avail_in == 0) {
                int r = http_stream_read(&bs, zIn, zInSz);
                if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; }
                else if(r == 0) inEof = true;
                else { ok = false; snprintf(errD, sizeof(errD), "%s", isChunked ? TR(STR_BR_ERR_CHUNK_RD) : TR(STR_BR_ERR_RD)); break; }
            }
            u32 before = initLen;
            zs.next_out = initBuf + initLen; zs.avail_out = initCap - initLen;
            int zr = inflate(&zs, Z_NO_FLUSH);
            initLen = initCap - zs.avail_out;
            if(zr == Z_STREAM_END) { zDone = true; break; }
            if(zr == Z_BUF_ERROR && inEof && initLen == before) break;
            if(zr != Z_OK && zr != Z_BUF_ERROR) { ok = false; snprintf(errD, sizeof(errD), "%s", TR(STR_BR_ERR_ZINFLATE)); break; }
        }
    }

    te_session_t sess = {0};
    if(isCia) initRecvTicks = svcGetSystemTick() - _irk0;
    c->peakBps = 0; c->avgBps = 0; c->tele.processed = 0; c->tele.total = 0; c->tele.bytesPerSec = 0; c->elapsedMs = 0; c->startMs = osGetTime();
    if(ok) ok = te_session_begin_ex(&sess, &c->tele, name, c->saveDir, expectTot, initBuf, initLen, isCia, errD, sizeof(errD));
    if(ok) c->tele.recvTicks += initRecvTicks;
    free(initBuf);

    u32 sessBlk = sess.blockSize ? sess.blockSize : reqBlk;
    u64 wTot = initLen, tLast = c->startMs; u32 bSince = initLen;
    while(ok && !zDone && c->running && !c->cancelTransfer) {
        u8* sb = NULL; u32 si = 0;
        if(!te_session_acquire_slot(&sess, &sb, &si, &c->running, errD, sizeof(errD))) { ok = false; break; }
        u32 clen = 0; bool eof = false;
        u64 _rk0 = svcGetSystemTick();
        while(clen < sessBlk && c->running && !c->cancelTransfer) {
            if(!isZlib) {
                int r = http_stream_read(&bs, sb + clen, sessBlk - clen);
                if(r > 0) clen += (u32)r;
                else if(r == 0) { eof = true; break; }
                else { ok = false; snprintf(errD, sizeof(errD), "%s", isChunked ? TR(STR_BR_ERR_CHUNK_RD) : TR(STR_BR_ERR_RD)); break; }
                if(expectTot > 0 && wTot + clen >= expectTot) { eof = true; break; }
            } else {
                bool inEof = false;
                if(zs.avail_in == 0) {
                    int r = http_stream_read(&bs, zIn, zInSz);
                    if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; }
                    else if(r == 0) inEof = true;
                    else { ok = false; snprintf(errD, sizeof(errD), "%s", isChunked ? TR(STR_BR_ERR_CHUNK_RD) : TR(STR_BR_ERR_RD)); break; }
                }
                u32 before = clen;
                zs.next_out = sb + clen; zs.avail_out = sessBlk - clen;
                int zr = inflate(&zs, Z_NO_FLUSH);
                clen = sessBlk - zs.avail_out;
                if(zr == Z_STREAM_END) { zDone = true; eof = true; break; }
                if(zr == Z_BUF_ERROR && inEof && clen == before) { eof = true; break; }
                if(zr != Z_OK && zr != Z_BUF_ERROR) { ok = false; snprintf(errD, sizeof(errD), "%s", TR(STR_BR_ERR_ZINFLATE)); break; }
            }
        }
        c->tele.recvTicks += (svcGetSystemTick() - _rk0);
        if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "%s", TR(STR_ST_CANCELED)); }
        if(!ok) break;
        if(clen > 0) {
            if(!te_session_commit_slot(&sess, si, clen, errD, sizeof(errD))) { ok = false; break; }
            wTot += clen; c->tele.processed = wTot; if(c->tele.total < wTot) c->tele.total = wTot; bSince += clen;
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
        if(eof) break;
    }
    if(ok && isZlib && !zDone) { ok = false; snprintf(errD, sizeof(errD), "%s", TR(STR_BR_ERR_ZINCOMPLETE)); }
    if(isZlib) { inflateEnd(&zs); free(zIn); }
    close(s);
    if(sess.tele) ok = te_session_end(&sess, ok, expectTot, errD, sizeof(errD));
    c->elapsedMs = (u32)(osGetTime() - c->startMs);
    char lmsg[88];
    if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), TR(STR_LOG_DEGRADE_FMT), c->tele.degradeReport); br_log(c, lmsg); }
    if(g_settings.netPerfDebug) {
        snprintf(lmsg, sizeof(lmsg), TR(STR_LOG_PERF_FMT),
            c->elapsedMs / 1000.0,
            (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
            (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
            (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
            (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
        br_log(c, lmsg);
    }
    if(ok) { snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_ST_IDLE)); snprintf(lmsg, sizeof(lmsg), "[%s/%s] %.52s", isCia ? TR(STR_BR_TAG_CIA) : TR(STR_BR_TAG_FILE), isZlib ? "ZLIB" : "RAW", name); br_log(c, lmsg); sound_play_ok(); }
    else { snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", c->cancelTransfer ? TR(STR_ST_TRANSFER_CANCELED) : errD); snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", c->cancelTransfer ? TR(STR_TAG_CANCELED) : TR(STR_TAG_FAILED), name); br_log(c, lmsg); if(!c->cancelTransfer) sound_play_err(); }
    return ok;
}

static void handle_tcp(br_ctx_t* c, int sock) {
    te_configure_client_socket(sock);
    u8 lenBuf[4]; u32 got = 0;
    while(got < 4 && c->running) { int r = br_recv(sock, lenBuf + got, (int)(4 - got), &c->running, NULL); if(r <= 0) { close(sock); return; } got += (u32)r; }
    u32 ulen = ((u32)lenBuf[0] << 24) | ((u32)lenBuf[1] << 16) | ((u32)lenBuf[2] << 8) | (u32)lenBuf[3];
    if(ulen == 0 || ulen > 65536) { u8 ack = 1; te_send_all(sock, &ack, 1); close(sock); return; }
    char* urls = (char*)calloc(1, ulen + 1);
    if(!urls) { close(sock); return; }
    got = 0;
    while(got < ulen && c->running) { int r = br_recv(sock, (u8*)urls + got, (int)(ulen - got), &c->running, NULL); if(r <= 0) break; got += (u32)r; }
    bool allOk = (got == ulen);
    c->cancelTransfer = false;
    c->batchActive = true;
    if(allOk) {
        char* p = urls;
        while(*p && c->running && !c->cancelTransfer) {
            while(*p == '\r' || *p == '\n' || *p == ' ') p++;
            if(!*p) break;
            char* nl = strpbrk(p, "\r\n"); if(nl) *nl = '\0';
            if(!bridge_fetch_one(c, p)) allOk = false;
            if(!nl) break;
            p = nl + 1;
        }
    }
    c->batchActive = false;
    free(urls);
    u8 ack = allOk ? 0 : 1;
    te_send_all(sock, &ack, 1);
    shutdown(sock, SHUT_WR); svcSleepThread(20 * 1000000LL); close(sock);
}

static void br_worker(void* arg) {
    br_ctx_t* c = (br_ctx_t*)arg;
    while(c->running) {
        if(c->udpSock >= 0 && !c->tele.active && !c->batchActive) {
            char rx[64]; struct sockaddr_in from; socklen_t fl = sizeof(from);
            while(recvfrom(c->udpSock, rx, sizeof(rx), 0, (struct sockaddr*)&from, &fl) > 0) {
                if(memcmp(rx, BR_DISC_REQ, strlen(BR_DISC_REQ)) == 0)
                    sendto(c->udpSock, BR_DISC_RSP, strlen(BR_DISC_RSP), 0, (struct sockaddr*)&from, fl);
                fl = sizeof(from);
            }
        }
        if(c->tcpSock >= 0) {
            struct sockaddr_in ca; socklen_t cl = sizeof(ca);
            int cs = accept(c->tcpSock, (struct sockaddr*)&ca, &cl);
            if(cs >= 0) { handle_tcp(c, cs); continue; }
        }
        svcSleepThread(15 * 1000 * 1000LL);
    }
}

void bridge_srv_run(const char* ipStr) {
    br_ctx_t* c = (br_ctx_t*)calloc(1, sizeof(br_ctx_t)); if(!c) return;
    net_log_init(&c->log);
    c->running = true; c->ciaInstallMode = (g_settings.ciaInstallMode != 0); c->tcpSock = c->udpSock = -1; c->useZlib = (g_settings.netBridgeZlib != 0);
    snprintf(c->ipStr, sizeof(c->ipStr), "%s", ipStr);
    snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_BR_WAIT));
    dir_picker_load_current(c->saveDir, sizeof(c->saveDir));

    c->tcpSock = socket(AF_INET, SOCK_STREAM, 0);
    if(c->tcpSock >= 0) {
        te_configure_listen_socket(c->tcpSock);
        struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(BR_TCP_PORT); a.sin_addr.s_addr = INADDR_ANY;
        if(bind(c->tcpSock, (struct sockaddr*)&a, sizeof(a)) == 0) listen(c->tcpSock, 4);
        else { close(c->tcpSock); c->tcpSock = -1; snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", TR(STR_BR_BIND_FAIL)); }
    }
    c->udpSock = socket(AF_INET, SOCK_DGRAM, 0);
    if(c->udpSock >= 0) {
        int yes = 1; fcntl(c->udpSock, F_SETFL, fcntl(c->udpSock, F_GETFL, 0) | O_NONBLOCK);
        setsockopt(c->udpSock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        struct sockaddr_in ua = {0}; ua.sin_family = AF_INET; ua.sin_port = htons(BR_UDP_PORT); ua.sin_addr.s_addr = INADDR_ANY;
        bind(c->udpSock, (struct sockaddr*)&ua, sizeof(ua));
    }

    int core = 1; bool n3ds = false;
    if(R_SUCCEEDED(APT_CheckNew3DS(&n3ds)) && n3ds) core = 2;
    c->worker = threadCreate(br_worker, c, 0x10000, 0x18, core, false);
    if(!c->worker && core == 2) c->worker = threadCreate(br_worker, c, 0x10000, 0x18, 1, false);

    bool needDraw = true, prevAct = false;
    u64 prevP = ~0ULL, prevS = ~0ULL, lastDraw = 0; u32 prevLog = ~0U;
    char prevF[256] = {0}, prevSt[160] = {0}, prevId[160] = {0};
    while(aptMainLoop()) {
        hidScanInput(); u32 down = hidKeysDown(), held = hidKeysHeld();
        if(lcd_power_handle_wake(down, held)) { down = 0; needDraw = true; }
        if(prevAct && !c->tele.active) { lcd_power_wake(); needDraw = true; }
        if(down & KEY_L) { lcd_power_toggle(); if(!lcd_power_is_off()) needDraw = true; down = 0; }
        if(down & KEY_START) break;
        if(down & KEY_B) {
            if(c->tele.active && !c->cancelTransfer) { c->cancelTransfer = true; needDraw = true; }
            else if(!c->tele.active) break;
        }
        if(!c->tele.active && (down & KEY_X)) { dir_picker_run(c->saveDir, sizeof(c->saveDir)); needDraw = true; }
        if(!c->tele.active && (down & KEY_Y)) { c->ciaInstallMode = !c->ciaInstallMode; g_settings.ciaInstallMode = c->ciaInstallMode ? 1 : 0; settings_save(); br_log(c, c->ciaInstallMode ? TR(STR_LOG_MODE_AUTO) : TR(STR_LOG_MODE_SAVE)); needDraw = true; }
        if(!c->tele.active && (down & KEY_SELECT)) {
            settings_menu_run();
            c->useZlib = (g_settings.netBridgeZlib != 0);
            if(c->log.count == 0) snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", c->tcpSock >= 0 ? TR(STR_BR_WAIT) : TR(STR_BR_BIND_FAIL));
            needDraw = true;
        }
        u64 nowMs = osGetTime();
        if(down || c->tele.active != prevAct || c->log.seq != prevLog || strcmp(c->tele.currentFile, prevF) != 0 || strcmp(c->tele.statusText, prevSt) != 0 || strcmp(c->idleStatus, prevId) != 0) needDraw = true;
        else if((c->tele.processed != prevP || c->tele.bytesPerSec != prevS) && (nowMs - lastDraw >= 1000)) needDraw = true;
        if(needDraw && !lcd_power_is_off()) {
            u64 _dk0 = svcGetSystemTick();
            needDraw = false; lastDraw = nowMs;
            prevAct = c->tele.active; prevP = c->tele.processed; prevS = c->tele.bytesPerSec; prevLog = c->log.seq;
            snprintf(prevF, sizeof(prevF), "%s", c->tele.currentFile); snprintf(prevSt, sizeof(prevSt), "%s", c->tele.statusText); snprintf(prevId, sizeof(prevId), "%s", c->idleStatus);
            u8 _zIdx = (g_settings.netZlibLevelIdx < CFG_ZLVL_COUNT) ? g_settings.netZlibLevelIdx : CFG_ZLVL_6;
            u8 _zLvl = c->useZlib ? g_cfgZlibLevelVals[_zIdx] : 0;
            char zTag[16], l1[320], l2[256];
            if(_zLvl > 0) snprintf(zTag, sizeof(zTag), "ZLIB:L%u", (unsigned)_zLvl);
            else snprintf(zTag, sizeof(zTag), "RAW");
            snprintf(l1, sizeof(l1), TR(STR_LS_ADDR_FMT), c->ipStr, BR_TCP_PORT, c->saveDir);
            snprintf(l2, sizeof(l2), TR(STR_BR_STATE_FMT), c->tele.active ? c->tele.statusText : c->idleStatus, c->ciaInstallMode ? TR(STR_CIA_MODE_AUTO) : TR(STR_CIA_MODE_SAVE), zTag);
            if(ui_frame_begin()) {
                net_ui_draw_top(TR(STR_BR_TITLE), RGB8(180, 83, 9), l1, l2, &c->tele, c->peakBps, c->avgBps, c->startMs, c->elapsedMs, NULL);
                net_ui_draw_bottom(&c->log, RGB8(253, 186, 116), TR(STR_LS_HINT));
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
    if(c->tcpSock >= 0) close(c->tcpSock);
    if(c->udpSock >= 0) close(c->udpSock);
    if(c->worker) { threadJoin(c->worker, U64_MAX); threadFree(c->worker); }
    free(c);
}
