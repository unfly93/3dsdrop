#include "dir_picker.h"
#include "font12.h"
#include <3ds.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define DP_CFG_PATH  "sdmc:/3ds/localsend3ds_dir.txt"
#define DP_DIRS_FILE "sdmc:/3ds/localsend3ds_dirs.txt"
#define DP_MAX_DIRS  16

static const char* const DP_DEFAULTS[] = {
    "sdmc:/LocalSend", "sdmc:/", "sdmc:/3ds", "sdmc:/roms", "sdmc:/luma/titles"
};
#define DP_DEFAULT_CNT ((int)(sizeof(DP_DEFAULTS) / sizeof(DP_DEFAULTS[0])))

static void dp_norm(char* d, size_t sz) {
    if(!d || sz < 8) return;
    if(!d[0]) { snprintf(d, sz, "sdmc:/LocalSend"); return; }
    if(strncmp(d, "sdmc:/", 6) != 0) {
        char t[256];
        snprintf(t, sizeof(t), d[0] == '/' ? "sdmc:%s" : "sdmc:/%s", d);
        snprintf(d, sz, "%s", t);
    }
    size_t l = strlen(d);
    while(l > 6 && d[l - 1] == '/') d[--l] = '\0';
}

static void dp_save_cur(const char* d) {
    mkdir("sdmc:/3ds", 0777);
    FILE* fp = fopen(DP_CFG_PATH, "w");
    if(fp) { fprintf(fp, "%s\n", d); fclose(fp); }
}

static void dp_save_all(char dirs[DP_MAX_DIRS][256], int cnt, const char* curDir) {
    mkdir("sdmc:/3ds", 0777);
    FILE* fp = fopen(DP_DIRS_FILE, "w");
    if(fp) {
        for(int i = 0; i < cnt; i++) fprintf(fp, "%s\n", dirs[i]);
        fclose(fp);
    }
    dp_save_cur(curDir);
}

static void dp_load_all(char dirs[DP_MAX_DIRS][256], int* outCnt, char* curDir, size_t curDirSz, int* outIdx) {
    int cnt = 0;
    FILE* fp = fopen(DP_DIRS_FILE, "r");
    if(fp) {
        char line[256];
        while(cnt < DP_MAX_DIRS && fgets(line, sizeof(line), fp)) {
            char* nl = strpbrk(line, "\r\n"); if(nl) *nl = '\0';
            if(!line[0]) continue;
            dp_norm(line, sizeof(line));
            snprintf(dirs[cnt++], 256, "%s", line);
        }
        fclose(fp);
    }
    if(cnt == 0) {
        for(int i = 0; i < DP_DEFAULT_CNT && cnt < DP_MAX_DIRS; i++) {
            snprintf(dirs[cnt++], 256, "%s", DP_DEFAULTS[i]);
        }
    }
    int idx = 0;
    snprintf(curDir, curDirSz, "%s", dirs[0]);
    FILE* cf = fopen(DP_CFG_PATH, "r");
    if(cf) {
        char cur[256] = {0};
        if(fgets(cur, sizeof(cur), cf)) {
            char* nl = strpbrk(cur, "\r\n"); if(nl) *nl = '\0';
            if(cur[0]) {
                dp_norm(cur, sizeof(cur));
                snprintf(curDir, curDirSz, "%s", cur);
                for(int i = 0; i < cnt; i++) {
                    if(strcmp(dirs[i], cur) == 0) { idx = i; break; }
                }
            }
        }
        fclose(cf);
    }
    *outCnt = cnt;
    *outIdx = idx;
}

void dir_picker_load_current(char* outDir, size_t outSz) {
    char dirs[DP_MAX_DIRS][256];
    int cnt = 0, idx = 0;
    dp_load_all(dirs, &cnt, outDir, outSz, &idx);
}

bool dir_picker_run(char* curDir, size_t curDirSz) {
    char dirs[DP_MAX_DIRS][256];
    int dirCount = 0, presetIdx = 0;
    dp_load_all(dirs, &dirCount, curDir, curDirSz, &presetIdx);

    int cur = (presetIdx >= 0 && presetIdx < dirCount) ? presetIdx : 0;
    int dirty = 2; bool changed = false;

    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);

    while(aptMainLoop()) {
        hidScanInput();
        u32 d = hidKeysDown();
        if(d & KEY_B) {
            dp_save_all(dirs, dirCount, curDir);
            break;
        }
        if(d & KEY_UP)   { cur = (cur - 1 + dirCount) % dirCount; dirty = 2; }
        if(d & KEY_DOWN) { cur = (cur + 1) % dirCount; dirty = 2; }
        if((d & KEY_L) && cur > 0) {
            char tmp[256];
            memcpy(tmp, dirs[cur], 256);
            memcpy(dirs[cur], dirs[cur - 1], 256);
            memcpy(dirs[cur - 1], tmp, 256);
            if(presetIdx == cur) presetIdx = cur - 1;
            else if(presetIdx == cur - 1) presetIdx = cur;
            cur--;
            dp_save_all(dirs, dirCount, curDir);
            dirty = 2;
        }
        if((d & KEY_R) && cur + 1 < dirCount) {
            char tmp[256];
            memcpy(tmp, dirs[cur], 256);
            memcpy(dirs[cur], dirs[cur + 1], 256);
            memcpy(dirs[cur + 1], tmp, 256);
            if(presetIdx == cur) presetIdx = cur + 1;
            else if(presetIdx == cur + 1) presetIdx = cur;
            cur++;
            dp_save_all(dirs, dirCount, curDir);
            dirty = 2;
        }
        if(d & KEY_A) {
            presetIdx = cur;
            snprintf(curDir, curDirSz, "%s", dirs[cur]);
            dp_save_all(dirs, dirCount, curDir);
            changed = true;
            break;
        }
        if((d & KEY_X) && dirCount < DP_MAX_DIRS) {
            SwkbdState swkbd;
            char buf[256] = {0};
            swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, sizeof(buf) - 1);
            swkbdSetHintText(&swkbd, "输入新目录 (如 sdmc:/roms)");
            swkbdSetInitialText(&swkbd, "sdmc:/");
            swkbdSetValidation(&swkbd, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
            if(swkbdInputText(&swkbd, buf, sizeof(buf)) == SWKBD_BUTTON_CONFIRM && buf[0]) {
                dp_norm(buf, sizeof(buf));
                snprintf(dirs[dirCount], 256, "%s", buf);
                cur = dirCount++;
                dp_save_all(dirs, dirCount, curDir);
            }
            dirty = 2;
        }
        if((d & KEY_Y) && dirCount > 1) {
            for(int i = cur; i + 1 < dirCount; i++) memcpy(dirs[i], dirs[i + 1], 256);
            dirCount--;
            if(cur < presetIdx) presetIdx--;
            if(cur >= dirCount) cur = dirCount - 1;
            if(presetIdx >= dirCount) presetIdx = dirCount - 1;
            snprintf(curDir, curDirSz, "%s", dirs[presetIdx]);
            dp_save_all(dirs, dirCount, curDir);
            changed = true;
            dirty = 2;
        }

        if(dirty > 0) {
            dirty--;
            fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(18, 22, 30));
            fb_fill_rect(GFX_TOP, 0, 0, 400, 24, RGB8(32, 82, 136));
            char hd[64];
            snprintf(hd, sizeof(hd), "自定义目录列表 (%d/%d)", dirCount, DP_MAX_DIRS);
            font12_draw_text(GFX_TOP, 10, 6, 296, RGB8(255, 255, 255), hd);
            fb_draw_topbar_status();

            int topIdx = cur >= 10 ? cur - 9 : 0;
            for(int i = topIdx; i < dirCount && i < topIdx + 10; i++) {
                int y = 30 + (i - topIdx) * 20;
                if(i == cur) fb_fill_rect(GFX_TOP, 8, y - 2, 384, 18, RGB8(37, 99, 235));
                char line[280];
                snprintf(line, sizeof(line), "%s%d. %s", (i == presetIdx) ? "* " : "  ", i + 1, dirs[i]);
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
    return changed;
}
