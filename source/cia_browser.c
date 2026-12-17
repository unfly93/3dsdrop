#include "cia_browser.h"
#include "cia_install.h"
#include "font12.h"
#include "sound.h"
#include "settings.h"
#include <3ds.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CB_MAX_ENTRIES 256
#define CB_BUF_SIZE (1024 * 1024)

typedef struct { char name[256]; bool isDir; u64 size; } cb_entry_t;
typedef struct {
    FS_Archive arch; char cwd[512];
    cb_entry_t items[CB_MAX_ENTRIES]; int count, cur;
    char logs[10][120]; int logCnt;
} cb_ctx_t;

static void cb_log(cb_ctx_t* c, const char* msg) {
    if(c->logCnt < 10) snprintf(c->logs[c->logCnt++], 120, "%s", msg);
    else { memmove(c->logs[0], c->logs[1], sizeof(c->logs[0]) * 9); snprintf(c->logs[9], 120, "%s", msg); }
}

static void cb_norm_cwd(char* cwd) {
    if(!cwd || !cwd[0] || cwd[0] != '/') {
        if(cwd) strcpy(cwd, "/");
        return;
    }
    char out[512];
    size_t oi = 0;
    for(size_t i = 0; cwd[i] != '\0' && oi + 1 < sizeof(out); i++) {
        if(cwd[i] == '/' && oi > 0 && out[oi - 1] == '/') continue;
        out[oi++] = cwd[i];
    }
    while(oi > 1 && out[oi - 1] == '/') oi--;
    if(oi == 0) out[oi++] = '/';
    out[oi] = '\0';
    strcpy(cwd, out);
}

static void cb_join_path(char* dst, size_t dstSz, const char* base, const char* name) {
    if(strcmp(base, "/") == 0) snprintf(dst, dstSz, "/%s", name);
    else snprintf(dst, dstSz, "%s/%s", base, name);
    cb_norm_cwd(dst);
}

static Result cb_make_u16_path(FS_Path* fsp, u16* buf, size_t cap, const char* utf8) {
    if(!utf8 || !utf8[0] || !buf || cap < 2) return -1;
    size_t len = strlen(utf8);
    ssize_t n = utf8_to_utf16(buf, (const uint8_t*)utf8, len);
    if(n < 0 || (size_t)n + 1 > cap) return -2;
    buf[n] = 0;
    fsp->type = PATH_UTF16;
    fsp->size = ((u32)n + 1) * sizeof(u16);
    fsp->data = buf;
    return 0;
}

static Result cb_del_file(FS_Archive arch, const char* path) {
    u16 u16b[512]; FS_Path fsp;
    Result r = cb_make_u16_path(&fsp, u16b, 512, path);
    if(R_FAILED(r)) return r;
    return FSUSER_DeleteFile(arch, fsp);
}

static Result cb_del_dir_rec(FS_Archive arch, const char* dirPath) {
    u16 u16b[512]; FS_Path fsp; Handle dh = 0;
    Result r = cb_make_u16_path(&fsp, u16b, 512, dirPath);
    if(R_FAILED(r)) return r;
    r = FSUSER_OpenDirectory(&dh, arch, fsp);
    if(R_FAILED(r)) return r;

    FS_DirectoryEntry ents[8]; u32 cnt = 0;
    while(R_SUCCEEDED(FSDIR_Read(dh, &cnt, 8, ents)) && cnt > 0) {
        for(u32 i = 0; i < cnt; i++) {
            char nm[256] = {0};
            ssize_t l = utf16_to_utf8((uint8_t*)nm, ents[i].name, sizeof(nm) - 1);
            if(l <= 0) continue;
            nm[l] = '\0';
            if(strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
            char child[600];
            cb_join_path(child, sizeof(child), dirPath, nm);
            Result sub = (ents[i].attributes & FS_ATTRIBUTE_DIRECTORY)
                ? cb_del_dir_rec(arch, child)
                : cb_del_file(arch, child);
            if(R_FAILED(sub)) {
                FSDIR_Close(dh);
                return sub;
            }
        }
    }
    FSDIR_Close(dh);

    r = cb_make_u16_path(&fsp, u16b, 512, dirPath);
    if(R_FAILED(r)) return r;
    return FSUSER_DeleteDirectory(arch, fsp);
}

static int cb_cmp(const void* a, const void* b) {
    const cb_entry_t *x = (const cb_entry_t*)a, *y = (const cb_entry_t*)b;
    if(x->isDir != y->isDir) return y->isDir - x->isDir;
    return strcasecmp(x->name, y->name);
}

static Result cb_scan_ex(cb_ctx_t* c, int keepCur) {
    cb_norm_cwd(c->cwd);
    u16 u16b[512]; FS_Path fsp; Handle dh = 0;
    Result pr = cb_make_u16_path(&fsp, u16b, 512, c->cwd);
    if(R_FAILED(pr)) return pr;
    Result dr = FSUSER_OpenDirectory(&dh, c->arch, fsp);
    if(R_FAILED(dr)) return dr;
    cb_entry_t* tmp = (cb_entry_t*)malloc(sizeof(cb_entry_t) * CB_MAX_ENTRIES);
    if(!tmp) {
        FSDIR_Close(dh);
        return false;
    }
    int nCnt = 0;
    FS_DirectoryEntry ents[8]; u32 cnt = 0;
    while(nCnt < CB_MAX_ENTRIES && R_SUCCEEDED(FSDIR_Read(dh, &cnt, 8, ents)) && cnt > 0) {
        for(u32 i = 0; i < cnt && nCnt < CB_MAX_ENTRIES; i++) {
            char nm[256] = {0};
            ssize_t l = utf16_to_utf8((uint8_t*)nm, ents[i].name, sizeof(nm) - 1);
            if(l <= 0) continue;
            nm[l] = '\0';
            if(strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
            bool dir = (ents[i].attributes & FS_ATTRIBUTE_DIRECTORY) != 0;
            snprintf(tmp[nCnt].name, 256, "%s", nm);
            tmp[nCnt].isDir = dir;
            tmp[nCnt].size = ents[i].fileSize;
            nCnt++;
        }
    }
    FSDIR_Close(dh);
    if(nCnt > 1) qsort(tmp, (size_t)nCnt, sizeof(cb_entry_t), cb_cmp);
    memcpy(c->items, tmp, sizeof(cb_entry_t) * (size_t)nCnt);
    free(tmp);

    c->count = nCnt;
    if(nCnt <= 0) c->cur = 0;
    else if(keepCur < 0) c->cur = 0;
    else if(keepCur >= nCnt) c->cur = nCnt - 1;
    else c->cur = keepCur;
    return 0;
}
static bool cb_scan(cb_ctx_t* c, int keepCur) { return R_SUCCEEDED(cb_scan_ex(c, keepCur)); }

typedef struct {
    FS_Archive arch;
    Handle fh;
    u8* buf;
    u64 offset;
    u32 want;
    u32 got;
    Result res;
    Handle doneEv;
} cb_prefetch_t;

static void cb_prefetch_thread(void* arg) {
    cb_prefetch_t* pf = (cb_prefetch_t*)arg;
    pf->got = 0;
    pf->res = FSFILE_Read(pf->fh, &pf->got, pf->offset, pf->buf, pf->want);
    if(pf->doneEv) svcSignalEvent(pf->doneEv);
}

static void cb_stop_prefetch(Thread* th, Handle* ev, bool* active) {
    if(*active && *th) {
        if(*ev) svcWaitSynchronization(*ev, U64_MAX);
        threadJoin(*th, U64_MAX);
        threadFree(*th);
    }
    if(*ev) { svcCloseHandle(*ev); *ev = 0; }
    *th = NULL;
    *active = false;
}

static bool cb_install_one(cb_ctx_t* c, const char* fullPath, const char* name, bool delAfter, char* err, size_t errSz) {
    u16 u16b[512]; FS_Path fsp; Handle fh = 0, amh = 0; u64 fsz = 0, tid = 0, off = 0;
    u32 prevPrio = 0; bool restPrio = false, ok = false, canceled = false;
    bool isN3ds = false; APT_CheckNew3DS(&isN3ds);

    u32 blkSz = isN3ds ? (2 * 1024 * 1024) : (1024 * 1024);
    u8* bufs[2] = {NULL, NULL};
    bool dbl = false;

    bufs[0] = (u8*)memalign(0x1000, blkSz);
    if(!bufs[0] && blkSz > (1024 * 1024)) {
        blkSz = 1024 * 1024;
        bufs[0] = (u8*)memalign(0x1000, blkSz);
    }
    if(!bufs[0]) { snprintf(err, errSz, "内存不足"); return false; }

    bufs[1] = (u8*)memalign(0x1000, blkSz);
    if(bufs[1]) dbl = true;

    aptSetSleepAllowed(false);
    if(R_SUCCEEDED(FSUSER_GetPriority(&prevPrio)) && R_SUCCEEDED(FSUSER_SetPriority((u32)-16))) restPrio = true;

    if(R_SUCCEEDED(cb_make_u16_path(&fsp, u16b, 512, fullPath)) &&
       R_SUCCEEDED(FSUSER_OpenFile(&fh, c->arch, fsp, FS_OPEN_READ, 0)) &&
       R_SUCCEEDED(FSFILE_GetSize(fh, &fsz)) && fsz > 0) {
        FSFILE_SetPriority(fh, (u32)-16);
        u32 firstWant = (fsz < blkSz) ? (u32)fsz : blkSz;
        u32 curGot = 0;
        u64 t0 = osGetTime(), lastDraw = 0;

        if(R_SUCCEEDED(FSFILE_Read(fh, &curGot, 0, bufs[0], firstWant)) && curGot > 0 &&
           R_SUCCEEDED(cia_prepare_and_start(bufs[0], curGot, &tid, &amh, err, errSz))) {
            ok = true;
            int cur = 0;
            Thread pfTh = NULL;
            Handle pfEv = 0;
            bool pfActive = false;
            cb_prefetch_t pf;
            memset(&pf, 0, sizeof(pf));

            while(ok && off < fsz && aptMainLoop()) {
                hidScanInput();
                if(hidKeysDown() & KEY_B) { ok = false; canceled = true; snprintf(err, errSz, "已取消安装"); break; }

                u64 nextOff = off + curGot;
                bool needPf = dbl && (nextOff < fsz);
                if(needPf) {
                    u32 nextWant = ((fsz - nextOff) < blkSz) ? (u32)(fsz - nextOff) : blkSz;
                    memset(&pf, 0, sizeof(pf));
                    pf.arch = c->arch;
                    pf.fh = fh;
                    pf.buf = bufs[1 - cur];
                    pf.offset = nextOff;
                    pf.want = nextWant;
                    if(R_SUCCEEDED(svcCreateEvent(&pf.doneEv, RESET_STICKY))) {
                        pfEv = pf.doneEv;
                        s32 aff = isN3ds ? 2 : -1;
                        pfTh = threadCreate(cb_prefetch_thread, &pf, 0x4000, 0x18, aff, false);
                        if(pfTh) {
                            pfActive = true;
                        } else {
                            svcCloseHandle(pfEv); pfEv = 0; pf.doneEv = 0;
                            if(R_FAILED(FSFILE_Read(fh, &pf.got, nextOff, bufs[1 - cur], nextWant)) || pf.got == 0) {
                                ok = false; snprintf(err, errSz, "预读失败"); break;
                            }
                        }
                    } else {
                        if(R_FAILED(FSFILE_Read(fh, &pf.got, nextOff, bufs[1 - cur], nextWant)) || pf.got == 0) {
                            ok = false; snprintf(err, errSz, "预读失败"); break;
                        }
                    }
                }

                u32 wr = 0;
                if(R_FAILED(FSFILE_Write(amh, &wr, off, bufs[cur], curGot, 0)) || wr != curGot) {
                    ok = false; snprintf(err, errSz, "写入失败"); break;
                }
                off += wr;

                u64 now = osGetTime();
                if(now - lastDraw >= 400 || off >= fsz) {
                    lastDraw = now;
                    double sec = (now > t0) ? (now - t0) / 1000.0 : 0.001;
                    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
                    fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(124, 58, 237));
                    font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), "安装 CIA 中"); fb_draw_topbar_status();
                    char info[512];
                    snprintf(info, sizeof(info), "正在%s... [%uM%s]\n文件: %.44s\n进度: %.2f / %.2f MiB (%.1f%%)\n均速: %.2f MiB/s   耗时: %.1f 秒\n\n[B] 取消安装",
                        delAfter ? "安装并删除" : "安装", (unsigned)(blkSz / 1048576), dbl ? "+预读" : "",
                        name, off/1048576.0, fsz/1048576.0, off*100.0/fsz, (off/1048576.0)/sec, sec);
                    font12_draw_text(GFX_TOP, 14, 42, 372, RGB8(230, 236, 245), info);
                    fb_draw_progress(GFX_TOP, 14, 198, 372, 20, (float)off/(float)fsz, RGB8(52, 199, 89), RGB8(34, 40, 52), RGB8(90, 105, 130));
                    gfxFlushBuffers(); gfxSwapBuffers();
                }

                if(needPf) {
                    if(pfActive) {
                        cb_stop_prefetch(&pfTh, &pfEv, &pfActive);
                        if(R_FAILED(pf.res) || pf.got == 0) { ok = false; snprintf(err, errSz, "预读失败"); break; }
                    }
                    curGot = pf.got;
                    cur = 1 - cur;
                } else if(off < fsz) {
                    u32 want = ((fsz - off) < blkSz) ? (u32)(fsz - off) : blkSz;
                    if(R_FAILED(FSFILE_Read(fh, &curGot, off, bufs[cur], want)) || curGot == 0) {
                        ok = false; snprintf(err, errSz, "读取失败"); break;
                    }
                }
            }

            cb_stop_prefetch(&pfTh, &pfEv, &pfActive);
            if(ok) { if(R_FAILED(cia_finish_and_seed(amh, tid, err, errSz))) ok = false; }
            else AM_CancelCIAInstall(amh);
        }
    } else snprintf(err, errSz, "打开文件失败");

    if(fh) FSFILE_Close(fh);
    if(restPrio) FSUSER_SetPriority(prevPrio);
    aptSetSleepAllowed(true);
    if(bufs[0]) free(bufs[0]);
    if(bufs[1]) free(bufs[1]);
    if(ok && delAfter) cb_del_file(c->arch, fullPath);
    if(ok) sound_play_ok(); else if(!canceled) sound_play_err();
    return ok;
}
static bool cb_confirm(const char* title, const char* name, u32 col) {
    fb_fill_rect(GFX_BOTTOM, 16, 70, 288, 96, RGB8(30, 36, 50));
    fb_draw_rect_outline(GFX_BOTTOM, 16, 70, 288, 96, col);
    char msg[320]; snprintf(msg, sizeof(msg), "%s\n%.42s\n\n[A] 确认    [B] 取消", title, name);
    font12_draw_text(GFX_BOTTOM, 26, 82, 268, RGB8(255, 220, 220), msg);
    gfxFlushBuffers();
    while(aptMainLoop()) {
        hidScanInput(); u32 d = hidKeysDown();
        if(d & KEY_A) return true;
        if(d & (KEY_B | KEY_START)) return false;
        gspWaitForVBlank();
    }
    return false;
}

void cia_browser_run(void) {
    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    cb_ctx_t* c = (cb_ctx_t*)calloc(1, sizeof(cb_ctx_t));
    if(!c) return;
    if(R_FAILED(FSUSER_OpenArchive(&c->arch, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, "")))) { free(c); return; }
    FSUSER_SetArchivePriority(c->arch, (u32)-16);

    snprintf(c->cwd, sizeof(c->cwd), "/");
    FILE* fp = fopen("sdmc:/3ds/localsend3ds_dir.txt", "r");
    if(fp) {
        char buf[256] = {0};
        if(fgets(buf, sizeof(buf), fp)) {
            char* nl = strpbrk(buf, "\r\n"); if(nl) *nl = '\0';
            const char* p = (strncmp(buf, "sdmc:", 5) == 0) ? buf + 5 : buf;
            if(p[0] == '/') snprintf(c->cwd, sizeof(c->cwd), "%s", p);
        }
        fclose(fp);
    }
    cb_norm_cwd(c->cwd);
    cb_scan(c, 0);
    if(c->count == 0 && strcmp(c->cwd, "/") != 0) { strcpy(c->cwd, "/"); cb_scan(c, 0); }
    { char initMsg[120]; snprintf(initMsg, sizeof(initMsg), "[启动目录 %d项] %s", c->count, c->cwd); cb_log(c, initMsg); }

    hidScanInput(); hidKeysDown();
    bool dirty = true, needBot = true;
    u64 repTime = 0; u32 repKey = 0;
    while(aptMainLoop()) {
        hidScanInput(); u32 d = hidKeysDown(), held = hidKeysHeld();
        u64 now = osGetTime();
        if(d & (KEY_UP | KEY_DOWN)) { repKey = d & (KEY_UP | KEY_DOWN); repTime = now + 260; }
        else if((held & repKey) && repKey && now >= repTime) { d |= repKey; repTime = now + 55; }
        else if(!(held & (KEY_UP | KEY_DOWN))) repKey = 0;

        if(d & KEY_START) break;
        if(d & KEY_SELECT) { settings_menu_run(); dirty = true; needBot = true; continue; }
        if(d & KEY_B) {
            cb_norm_cwd(c->cwd);
            if(strcmp(c->cwd, "/") == 0) break;
            char* sl = strrchr(c->cwd, '/');
            if(sl && sl != c->cwd) *sl = '\0'; else strcpy(c->cwd, "/");
            cb_scan(c, 0); dirty = true; needBot = true;
        }
        if(c->count > 0) {
            if(c->cur >= c->count) c->cur = c->count - 1;
            if(d & KEY_UP) { c->cur = (c->cur - 1 + c->count) % c->count; dirty = true; }
            if(d & KEY_DOWN) { c->cur = (c->cur + 1) % c->count; dirty = true; }
            if(d & KEY_L) { c->cur = (c->cur > 10) ? c->cur - 10 : 0; dirty = true; }
            if(d & KEY_R) { c->cur = (c->cur + 10 < c->count) ? c->cur + 10 : c->count - 1; dirty = true; }
            cb_entry_t* it = &c->items[c->cur];
            char full[600];
            cb_join_path(full, sizeof(full), c->cwd, it->name);
            bool isCia = !it->isDir && cia_ends_with_ext(it->name);
            if(d & KEY_A) {
                if(it->isDir) {
                    char prevCwd[512];
                    int prevCur = c->cur;
                    snprintf(prevCwd, sizeof(prevCwd), "%s", c->cwd);
                    snprintf(c->cwd, sizeof(c->cwd), "%.*s", (int)(sizeof(c->cwd) - 1), full);
                    Result sr = cb_scan_ex(c, 0);
                    char lm[120];
                    if(R_FAILED(sr)) {
                        snprintf(c->cwd, sizeof(c->cwd), "%s", prevCwd);
                        cb_scan_ex(c, prevCur);
                        snprintf(lm, sizeof(lm), "[进目录失败 %08lX] %s", (unsigned long)sr, full);
                    } else {
                        snprintf(lm, sizeof(lm), "[目录 %d项] %s", c->count, c->cwd);
                    }
                    cb_log(c, lm);
                    dirty = true; needBot = true;
                } else if(isCia) {
                    needBot = true;
                    if(cb_confirm("确认安装以下 CIA?", it->name, RGB8(59, 130, 246))) {
                        char err[128] = {0}, lm[88];
                        bool ok = cb_install_one(c, full, it->name, false, err, sizeof(err));
                        snprintf(lm, sizeof(lm), ok ? "[已安装] %.60s" : "[失败] %s", ok ? it->name : err);
                        cb_log(c, lm);
                    }
                    dirty = true; needBot = true;
                }
            } else if((d & KEY_X) && isCia) {
                needBot = true;
                if(cb_confirm("确认安装并删除以下 CIA?", it->name, RGB8(245, 158, 11))) {
                    char err[128] = {0}, lm[88];
                    bool ok = cb_install_one(c, full, it->name, true, err, sizeof(err));
                    snprintf(lm, sizeof(lm), ok ? "[装并删] %.60s" : "[失败] %s", ok ? it->name : err);
                    cb_log(c, lm);
                    if(ok) cb_scan(c, c->cur);
                }
                dirty = true; needBot = true;
            } else if(d & KEY_Y) {
                needBot = true;
                int delIdx = c->cur;
                if(cb_confirm(it->isDir ? "确认删除文件夹(含内部文件)?" : "确认删除以下文件?", it->name, RGB8(239, 68, 68))) {
                    Result dr = it->isDir ? cb_del_dir_rec(c->arch, full) : cb_del_file(c->arch, full);
                    char lm[88];
                    if(R_SUCCEEDED(dr)) {
                        snprintf(lm, sizeof(lm), "[已删除] %s", full);
                        cb_log(c, lm);
                        cb_scan_ex(c, delIdx);
                    } else {
                        snprintf(lm, sizeof(lm), "[删失败 %08lX] %s", (unsigned long)dr, full);
                        cb_log(c, lm);
                    }
                }
                dirty = true; needBot = true;
            }
        }
        if(dirty || needBot) {
            if(dirty) {
                dirty = false;
                fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
                fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(124, 58, 237));
                font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), "本地 CIA 安装器");
                fb_draw_topbar_status();
                if(c->count == 0) font12_draw_text(GFX_TOP, 14, 48, 372, RGB8(148, 163, 184), "当前目录没有子文件夹或文件\n按 [B] 返回上一级");
                int top = c->cur >= 10 ? c->cur - 9 : 0;
                for(int i = top; i < c->count && i < top + 10; i++) {
                    int y = 30 + (i - top) * 20;
                    if(i == c->cur) fb_fill_rect(GFX_TOP, 6, y - 2, 388, 18, RGB8(59, 130, 246));
                    char line[128];
                    if(c->items[i].isDir) snprintf(line, sizeof(line), "/%.42s", c->items[i].name);
                    else snprintf(line, sizeof(line), "%.34s (%.1fM)", c->items[i].name, c->items[i].size / 1048576.0);
                    font12_draw_text(GFX_TOP, 10, y, 380, i == c->cur ? RGB8(255,255,255) : (c->items[i].isDir ? RGB8(147,197,253) : RGB8(225,232,242)), line);
                }
            }
            if(needBot) {
                needBot = false;
                fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(22, 26, 36));
                char pathHdr[128];
                snprintf(pathHdr, sizeof(pathHdr), "路径: %.44s (%d项)", c->cwd, c->count);
                font12_draw_text(GFX_BOTTOM, 10, 8, 300, RGB8(147, 197, 253), pathHdr);
                font12_draw_text(GFX_BOTTOM, 10, 24, 300, RGB8(196, 181, 253), "操作日志:");
                int ly = 40;
                for(int i = 0; i < c->logCnt && ly < 182; i++) ly = font12_draw_text(GFX_BOTTOM, 10, ly, 300, RGB8(215, 226, 240), c->logs[i]);
                font12_draw_text(GFX_BOTTOM, 10, 192, 300, RGB8(148, 163, 184), "[A]安装/进入 [X]装并删 [Y]删 [SEL]设置\n[L/R]翻页  [B]上级/返回  [START]退出");
            }
            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();
    }
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    FSUSER_CloseArchive(c->arch);
    free(c);
}
