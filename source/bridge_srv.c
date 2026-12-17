#include "bridge_srv.h"
#include "cia_install.h"
#include "font12.h"
#include "sound.h"
#include "transfer_engine.h"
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
    char logs[8][88]; int logCnt; u32 logSeq;
    u32 peakBps, avgBps, elapsedMs; u64 startMs;
    te_telemetry_t tele;
} br_ctx_t;

static void br_log(br_ctx_t* c, const char* msg) {
    if(c->logCnt < 8) snprintf(c->logs[c->logCnt++], 88, "%s", msg);
    else { memmove(c->logs[0], c->logs[1], sizeof(c->logs[0]) * 7); snprintf(c->logs[7], 88, "%s", msg); }
    c->logSeq++;
}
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
    char host[64], path[512], name[256], errD[160] = "传输失败";
    int port = 80;
    if(!parse_url(url, host, sizeof(host), &port, path, sizeof(path))) { br_log(c, "[失败] 无效URL"); return false; }
    url_basename(path, name, sizeof(name));

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if(s < 0) { br_log(c, "[失败] Socket错误"); return false; }
    struct sockaddr_in sa = {0}; sa.sin_family = AF_INET; sa.sin_port = htons((u16)port); sa.sin_addr.s_addr = inet_addr(host);
    if(connect(s, (struct sockaddr*)&sa, sizeof(sa)) != 0) { close(s); br_log(c, "[失败] 连接电脑失败"); return false; }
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
    if(!bend) { close(s); br_log(c, "[失败] 响应头超时"); return false; }
    int code = 0; sscanf(hdr, "HTTP/%*s %d", &code);
    if(code != 200) { close(s); snprintf(errD, sizeof(errD), "[失败] HTTP %d", code); br_log(c, errD); return false; }

    u64 contentLen = 0; bool isZlib = false;
    for(const char* p = hdr; p < bend; ) {
        if(strncasecmp(p, "Content-Length:", 15) == 0) contentLen = strtoull(p + 15, NULL, 10);
        else if(strncasecmp(p, "Content-Encoding:", 17) == 0 && (strstr(p, "gzip") || strstr(p, "deflate"))) isZlib = true;
        const char* nl = strstr(p, "\r\n"); if(!nl || nl >= bend) break; p = nl + 2;
    }
    u8* pre = (u8*)(bend + 4); int preLen = hlen - (int)(bend + 4 - hdr), prePos = 0;
    bool isCia = c->ciaInstallMode && cia_ends_with_ext(name), ok = true, zDone = false;
    u64 expectTot = isZlib ? 0 : contentLen;
    u32 zInSz = g_cfgZlibInBytes[g_settings.netZlibInIdx < CFG_ZIN_COUNT ? g_settings.netZlibInIdx : CFG_ZIN_32K];
    z_stream zs = {0}; u8* zIn = NULL;
    if(isZlib) {
        zIn = (u8*)malloc(zInSz);
        if(!zIn || inflateInit2(&zs, 15 + 32) != Z_OK) { free(zIn); close(s); br_log(c, "[失败] zlib初始化失败"); return false; }
    }

    u32 reqBlk = te_get_block_size();
    u8* initBuf = NULL;
    if(isCia) {
        while(reqBlk >= 128 * 1024 && !initBuf) {
            initBuf = (u8*)memalign(0x1000, reqBlk);
            if(!initBuf) reqBlk /= 2;
        }
    }
    u32 initLen = 0;
    u64 initRecvTicks = 0;
    if(isCia && !initBuf) ok = false;
    u64 _irk0 = svcGetSystemTick();
    while(ok && isCia && initLen < reqBlk && c->running && !c->cancelTransfer) {
        if(!isZlib) {
            if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = reqBlk - initLen; if(av < tk) tk = av; memcpy(initBuf + initLen, pre + prePos, tk); prePos += (int)tk; initLen += tk; }
            else { int r = br_recv(s, initBuf + initLen, (int)(reqBlk - initLen), &c->running, &c->cancelTransfer); if(r > 0) initLen += (u32)r; else if(r == 0) break; else { ok = false; break; } }
        } else {
            if(zs.avail_in == 0) {
                if(prePos < preLen) { int tk = preLen - prePos; if(tk > (int)zInSz) tk = (int)zInSz; memcpy(zIn, pre + prePos, (size_t)tk); prePos += tk; zs.next_in = zIn; zs.avail_in = (uInt)tk; }
                else { int r = br_recv(s, zIn, (int)zInSz, &c->running, &c->cancelTransfer); if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; } else { if(r < 0) ok = false; break; } }
            }
            zs.next_out = initBuf + initLen; zs.avail_out = reqBlk - initLen;
            int zr = inflate(&zs, Z_NO_FLUSH);
            initLen = reqBlk - zs.avail_out;
            if(zr == Z_STREAM_END) { zDone = true; break; }
            if(zr != Z_OK && zr != Z_BUF_ERROR) { ok = false; snprintf(errD, sizeof(errD), "zlib解压错误"); break; }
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
                if(prePos < preLen) { u32 av = (u32)(preLen - prePos), tk = sessBlk - clen; if(av < tk) tk = av; memcpy(sb + clen, pre + prePos, tk); prePos += (int)tk; clen += tk; }
                else { int r = br_recv(s, sb + clen, (int)(sessBlk - clen), &c->running, &c->cancelTransfer); if(r > 0) clen += (u32)r; else if(r == 0) { eof = true; break; } else { ok = false; break; } }
                if(expectTot > 0 && wTot + clen >= expectTot) { eof = true; break; }
            } else {
                if(zs.avail_in == 0) {
                    if(prePos < preLen) { int tk = preLen - prePos; if(tk > (int)zInSz) tk = (int)zInSz; memcpy(zIn, pre + prePos, (size_t)tk); prePos += tk; zs.next_in = zIn; zs.avail_in = (uInt)tk; }
                    else { int r = br_recv(s, zIn, (int)zInSz, &c->running, &c->cancelTransfer); if(r > 0) { zs.next_in = zIn; zs.avail_in = (uInt)r; } else if(r == 0) { eof = true; break; } else { ok = false; break; } }
                }
                zs.next_out = sb + clen; zs.avail_out = sessBlk - clen;
                int zr = inflate(&zs, Z_NO_FLUSH);
                clen = sessBlk - zs.avail_out;
                if(zr == Z_STREAM_END) { zDone = true; eof = true; break; }
                if(zr != Z_OK && zr != Z_BUF_ERROR) { ok = false; snprintf(errD, sizeof(errD), "zlib解压错误"); break; }
            }
        }
        c->tele.recvTicks += (svcGetSystemTick() - _rk0);
        if(c->cancelTransfer) { ok = false; snprintf(errD, sizeof(errD), "已取消"); }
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
    if(isZlib) { inflateEnd(&zs); free(zIn); }
    close(s);
    if(sess.tele) ok = te_session_end(&sess, ok, expectTot, errD, sizeof(errD));
    c->elapsedMs = (u32)(osGetTime() - c->startMs);
    char lmsg[88];
    if(c->tele.degradeReport[0]) { snprintf(lmsg, sizeof(lmsg), "[降级] %.76s", c->tele.degradeReport); br_log(c, lmsg); }
    if(g_settings.netPerfDebug) {
        snprintf(lmsg, sizeof(lmsg), "[打点] %.1fs 收:%.2f 写:%.2f 等:%.2f 刷:%.2f",
            c->elapsedMs / 1000.0,
            (double)c->tele.recvTicks / (double)SYSCLOCK_ARM11,
            (double)c->tele.writeTicks / (double)SYSCLOCK_ARM11,
            (double)c->tele.waitTicks / (double)SYSCLOCK_ARM11,
            (double)c->tele.drawTicks / (double)SYSCLOCK_ARM11);
        br_log(c, lmsg);
    }
    if(ok) { snprintf(c->idleStatus, sizeof(c->idleStatus), "空闲"); snprintf(lmsg, sizeof(lmsg), "[%s/%s] %.52s", isCia ? "装CIA" : "存文件", isZlib ? "ZLIB" : "RAW", name); br_log(c, lmsg); sound_play_ok(); }
    else { snprintf(c->idleStatus, sizeof(c->idleStatus), "%s", c->cancelTransfer ? "已取消传输" : errD); snprintf(lmsg, sizeof(lmsg), "[%s] %.55s", c->cancelTransfer ? "已取消" : "失败", name); br_log(c, lmsg); if(!c->cancelTransfer) sound_play_err(); }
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
    c->running = true; c->ciaInstallMode = (g_settings.ciaInstallMode != 0); c->tcpSock = c->udpSock = -1; c->useZlib = (g_settings.netBridgeZlib != 0);
    snprintf(c->ipStr, sizeof(c->ipStr), "%s", ipStr);
    snprintf(c->idleStatus, sizeof(c->idleStatus), "等待 CIA Bridge 连接...");
    dir_picker_load_current(c->saveDir, sizeof(c->saveDir));

    c->tcpSock = socket(AF_INET, SOCK_STREAM, 0);
    if(c->tcpSock >= 0) {
        te_configure_listen_socket(c->tcpSock);
        struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(BR_TCP_PORT); a.sin_addr.s_addr = INADDR_ANY;
        if(bind(c->tcpSock, (struct sockaddr*)&a, sizeof(a)) == 0) listen(c->tcpSock, 4);
        else { close(c->tcpSock); c->tcpSock = -1; snprintf(c->idleStatus, sizeof(c->idleStatus), "端口 5000 绑定失败"); }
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

    gfxSetDoubleBuffering(GFX_TOP, true); gfxSetDoubleBuffering(GFX_BOTTOM, true);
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
        if(!c->tele.active && (down & KEY_X)) { dir_picker_run(c->saveDir, sizeof(c->saveDir)); needDraw = true; botSync = 2; }
        if(!c->tele.active && (down & KEY_Y)) { c->ciaInstallMode = !c->ciaInstallMode; br_log(c, c->ciaInstallMode ? "[模式] CIA自动安装" : "[模式] 仅保存文件(不安装)"); needDraw = true; }
        if(!c->tele.active && (down & KEY_SELECT)) { settings_menu_run(); c->useZlib = (g_settings.netBridgeZlib != 0); needDraw = true; botSync = 2; }
        u64 nowMs = osGetTime();
        if(c->logSeq != prevLog) botSync = 2;
        if(botSync > 0) needDraw = true;
        if(down || c->tele.active != prevAct || c->logSeq != prevLog || strcmp(c->tele.currentFile, prevF) != 0 || strcmp(c->tele.statusText, prevSt) != 0 || strcmp(c->idleStatus, prevId) != 0) needDraw = true;
        else if((c->tele.processed != prevP || c->tele.bytesPerSec != prevS) && (nowMs - lastDraw >= 1000)) needDraw = true;
        if(needDraw) {
            u64 _dk0 = svcGetSystemTick();
            needDraw = false; lastDraw = nowMs;
            prevAct = c->tele.active; prevP = c->tele.processed; prevS = c->tele.bytesPerSec; prevLog = c->logSeq;
            snprintf(prevF, sizeof(prevF), "%s", c->tele.currentFile); snprintf(prevSt, sizeof(prevSt), "%s", c->tele.statusText); snprintf(prevId, sizeof(prevId), "%s", c->idleStatus);
            fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
            fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(180, 83, 9));
            font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), "CIA Bridge 接收器"); fb_draw_topbar_status();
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
                c->ipStr, BR_TCP_PORT, c->saveDir,
                c->tele.active ? c->tele.statusText : c->idleStatus, c->ciaInstallMode ? "自动安装" : "仅保存",
                c->tele.currentFile[0] ? c->tele.currentFile : "-",
                c->tele.processed/1048576.0, c->tele.total/1048576.0,
                c->tele.total ? (c->tele.processed * 100.0 / c->tele.total) : 0.0,
                c->tele.bytesPerSec/1048576.0, c->peakBps/1048576.0, c->avgBps/1048576.0,
                ((c->tele.active && c->startMs > 0 && osGetTime() >= c->startMs) ? (osGetTime() - c->startMs) : c->elapsedMs) / 1000.0,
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
                font12_draw_text(GFX_BOTTOM, 12, 12, 296, RGB8(253, 186, 116), "操作日志:");
                int ly = 32;
                for(int i = 0; i < c->logCnt && ly < 192; i++) ly = font12_draw_text(GFX_BOTTOM, 12, ly, 296, RGB8(220, 230, 242), c->logs[i]);
                font12_draw_text(GFX_BOTTOM, 12, 202, 296, RGB8(148, 163, 184), "[X]选目录 [Y]切CIA模式 [SEL]设置 [B]取消/返回");
            }
            gfxFlushBuffers(); gfxSwapBuffers();
            if(c->tele.active) c->tele.drawTicks += (svcGetSystemTick() - _dk0);
        }
        gspWaitForVBlank();
    }
    gfxSetDoubleBuffering(GFX_TOP, false); gfxSetDoubleBuffering(GFX_BOTTOM, false);
    c->running = false;
    if(c->tcpSock >= 0) close(c->tcpSock);
    if(c->udpSock >= 0) close(c->udpSock);
    if(c->worker) { threadJoin(c->worker, U64_MAX); threadFree(c->worker); }
    free(c);
}
