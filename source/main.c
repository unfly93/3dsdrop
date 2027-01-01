#include "font12.h"
#include "app_i18n.h"
#include "sound.h"
#include "localsend_srv.h"
#include "bridge_srv.h"
#include "cia_browser.h"
#include "web_srv.h"
#include "settings.h"
#include <3ds.h>
#include <arpa/inet.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CURRENT_KPROCESS (*(void**)0xFFFF9004)
#define PID_OFF_OLD 0xB4
#define PID_OFF_NEW 0xBC

static bool s_bdRan = false, s_isN3ds = false;
static u32 s_oldPid = 0;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
static __attribute__((naked)) Result svcGlobalBackdoor(s32 (*cb)(void)) { asm volatile("svc 0x30\nbx lr"); }
#pragma GCC diagnostic pop

static s32 pid_patch(void) { u32* p = (u32*)(CURRENT_KPROCESS + (s_isN3ds ? PID_OFF_NEW : PID_OFF_OLD)); s_oldPid = *p; *p = 0; s_bdRan = true; return 0; }
static s32 pid_restore(void) { u32* p = (u32*)(CURRENT_KPROCESS + (s_isN3ds ? PID_OFF_NEW : PID_OFF_OLD)); *p = s_oldPid; s_bdRan = true; return 0; }

static bool patch_am_pid(void) {
    s_bdRan = false; APT_CheckNew3DS(&s_isN3ds);
    svcGlobalBackdoor(pid_patch); srvExit(); srvInit(); svcGlobalBackdoor(pid_restore);
    return s_bdRan;
}

static void* s_socBuf = NULL;
static bool s_amOk = false, s_cfguOk = false, s_acOk = false, s_mcuOk = false, s_socOk = false;
static bool s_dashDirty = true;

static Result init_services(void) {
    APT_CheckNew3DS(&s_isN3ds);
    u8 socIdx = (g_settings.netSocBufIdx < CFG_SOC_COUNT) ? g_settings.netSocBufIdx : CFG_SOC_2M;
    u32 socSz = g_cfgSocBufBytes[socIdx];
    s_socBuf = memalign(0x1000, socSz);
    while(!s_socBuf && socIdx > 0) { socIdx--; socSz = g_cfgSocBufBytes[socIdx]; s_socBuf = memalign(0x1000, socSz); }
    if(!s_socBuf) return -1;

    Handle tmp = 0;
    Result res = srvGetServiceHandle(&tmp, "am:net");
    if(R_FAILED(res) && (!patch_am_pid() || R_FAILED(res = srvGetServiceHandle(&tmp, "am:net")))) {
        free(s_socBuf); s_socBuf = NULL; return res;
    }
    svcCloseHandle(tmp);

    if(R_FAILED(res = amInit())) { free(s_socBuf); s_socBuf = NULL; return res; }
    s_amOk = true;
    if(R_FAILED(res = cfguInit())) { free(s_socBuf); s_socBuf = NULL; return res; }
    s_cfguOk = true;
    if(R_FAILED(res = acInit())) { free(s_socBuf); s_socBuf = NULL; return res; }
    s_acOk = true;
    if(R_FAILED(res = mcuHwcInit())) { free(s_socBuf); s_socBuf = NULL; return res; }
    s_mcuOk = true;
    if(R_FAILED(res = socInit(s_socBuf, socSz))) { free(s_socBuf); s_socBuf = NULL; return res; }
    s_socOk = true;
    return 0;
}

static void refresh_local_net(char* ipStr, size_t ipSz, char* ssidStr, size_t ssidSz) {
    u32 wifiSt = 0;
    bool hasWifi = R_SUCCEEDED(ACU_GetWifiStatus(&wifiSt)) && wifiSt != 0;
    u32 wip = hasWifi ? gethostid() : 0;
    if(hasWifi && wip != 0 && wip != htonl(INADDR_LOOPBACK)) {
        struct in_addr ia = { .s_addr = wip };
        snprintf(ipStr, ipSz, "%s", inet_ntoa(ia));
        char rawSsid[33] = {0};
        if(R_SUCCEEDED(ACU_GetSSID(rawSsid)) && rawSsid[0] != '\0') {
            rawSsid[32] = '\0';
            snprintf(ssidStr, ssidSz, "%s", rawSsid);
        } else {
            ssidStr[0] = '\0';
        }
    } else {
        snprintf(ipStr, ipSz, "0.0.0.0");
        ssidStr[0] = '\0';
    }
}

static void load_default_dir(char* out, size_t sz) {
    snprintf(out, sz, "sdmc:/LocalSend");
    FILE* fp = fopen("sdmc:/3ds/localsend3ds_dir.txt", "r");
    if(fp) {
        char buf[256] = {0};
        if(fgets(buf, sizeof(buf), fp)) {
            char* nl = strpbrk(buf, "\r\n"); if(nl) *nl = '\0';
            if(buf[0]) snprintf(out, sz, "%s", buf);
        }
        fclose(fp);
    }
}
static void draw_top_dashboard(const char* ipStr, const char* ssidStr, Result srvRes, int sel) {
    static double totG = 0, freeG = 0, usedG = 0;
    static float ratio = 0.0f;
    static char defDir[128] = "sdmc:/LocalSend";
    if(s_dashDirty) {
        s_dashDirty = false;
        FS_ArchiveResource ri = {0};
        if(R_SUCCEEDED(FSUSER_GetArchiveResource(&ri, SYSTEM_MEDIATYPE_SD)) && ri.totalClusters > 0) {
            totG = ((double)ri.totalClusters * ri.clusterSize) / 1073741824.0;
            freeG = ((double)ri.freeClusters * ri.clusterSize) / 1073741824.0;
            usedG = totG - freeG; ratio = (float)(usedG / totG);
        }
        load_default_dir(defDir, sizeof(defDir));
    }
    bool online = (strcmp(ipStr, "0.0.0.0") != 0);
    fb_fill_rect(GFX_TOP, 0, 0, 400, 240, RGB8(16, 20, 28));
    fb_fill_rect(GFX_TOP, 0, 0, 400, 26, RGB8(36, 78, 130));
    font12_draw_text(GFX_TOP, 12, 7, 200, RGB8(255, 255, 255), "3DSDrop");
    fb_draw_topbar_status();
    fb_fill_rect(GFX_TOP, 12, 36, 376, 54, RGB8(24, 30, 42));
    fb_draw_rect_outline(GFX_TOP, 12, 36, 376, 54, RGB8(45, 55, 75));
    char l1[128], l2[128];
    snprintf(l1, sizeof(l1), TR(STR_TOP_WIFI_FMT), online ? (ssidStr[0] ? ssidStr : TR(STR_NET_CONNECTED)) : TR(STR_NET_DISCONNECTED));
    snprintf(l2, sizeof(l2), TR(STR_TOP_IP_FMT), ipStr, R_FAILED(srvRes) ? TR(STR_TOP_CIA_LIMITED) : "");
    font12_draw_text(GFX_TOP, 22, 45, 356, online ? RGB8(110, 231, 183) : RGB8(251, 191, 36), l1);
    font12_draw_text(GFX_TOP, 22, 66, 356, RGB8(210, 220, 235), l2);
    fb_fill_rect(GFX_TOP, 12, 100, 376, 56, RGB8(24, 30, 42));
    fb_draw_rect_outline(GFX_TOP, 12, 100, 376, 56, RGB8(45, 55, 75));
    snprintf(l1, sizeof(l1), TR(STR_TOP_SD_FMT), usedG, totG, freeG);
    font12_draw_text(GFX_TOP, 22, 109, 356, RGB8(225, 232, 242), l1);
    fb_draw_progress(GFX_TOP, 22, 132, 356, 12, ratio, ratio > 0.9f ? RGB8(239, 68, 68) : RGB8(59, 130, 246), RGB8(34, 40, 52), RGB8(70, 82, 105));
    fb_fill_rect(GFX_TOP, 12, 166, 376, 58, RGB8(24, 30, 42));
    fb_draw_rect_outline(GFX_TOP, 12, 166, 376, 58, RGB8(45, 55, 75));
    snprintf(l1, sizeof(l1), TR(STR_TOP_DEF_DIR_FMT), defDir);
    font12_draw_text(GFX_TOP, 22, 175, 356, RGB8(147, 197, 253), l1);
    font12_draw_text(GFX_TOP, 22, 197, 356, RGB8(200, 210, 225), sel == 0 ? TR(STR_DESC_LOCALSEND) : (sel == 1 ? TR(STR_DESC_WEB) : (sel == 2 ? TR(STR_DESC_BROWSER) : TR(STR_DESC_BRIDGE))));
}
int main(int argc, char* argv[]) {
    (void)argc; (void)argv;
    gfxInitDefault();
    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);
    romfsInit();
    font12_init("romfs:/font12.bin");
    sound_init();
    settings_init();

    Result srvRes = init_services();
    app_i18n_init(g_settings.lang);
    osSetSpeedupEnable(true);
    APT_SetAppCpuTimeLimit(30);
    AM_InitializeExternalTitleDatabase(false);

    char ipStr[32] = "0.0.0.0", ssidStr[40] = "";
    refresh_local_net(ipStr, sizeof(ipStr), ssidStr, sizeof(ssidStr));

    int sel = 0; bool redraw = true, redrawTop = true; u64 lastTick = 0;
    while(aptMainLoop()) {
        hidScanInput(); u32 down = hidKeysDown();
        if(down & KEY_START) break;
        if(down & KEY_SELECT) { settings_menu_run(); s_dashDirty = true; redraw = true; redrawTop = true; }
        if(down & KEY_UP) { sel = (sel + 3) % 4; redraw = true; redrawTop = true; }
        if(down & KEY_DOWN) { sel = (sel + 1) % 4; redraw = true; redrawTop = true; }
        if(down & KEY_TOUCH) {
            touchPosition tp; hidTouchRead(&tp);
            if(tp.py >= 20 && tp.py <= 58) { sel = 0; down |= KEY_A; }
            else if(tp.py >= 64 && tp.py <= 102) { sel = 1; down |= KEY_A; }
            else if(tp.py >= 108 && tp.py <= 146) { sel = 2; down |= KEY_A; }
            else if(tp.py >= 152 && tp.py <= 190) { sel = 3; down |= KEY_A; }
        }
        if(down & KEY_A) {
            refresh_local_net(ipStr, sizeof(ipStr), ssidStr, sizeof(ssidStr));
            if(sel == 0) localsend_srv_run(ipStr);
            else if(sel == 1) web_srv_run(ipStr);
            else if(sel == 2) cia_browser_run();
            else bridge_srv_run(ipStr);
            gfxSetDoubleBuffering(GFX_TOP, true); gfxSetDoubleBuffering(GFX_BOTTOM, true);
            s_dashDirty = true; redraw = true; redrawTop = true;
        }
        if(osGetTime() - lastTick >= 5000) { refresh_local_net(ipStr, sizeof(ipStr), ssidStr, sizeof(ssidStr)); redrawTop = true; lastTick = osGetTime(); }
        if(redraw || redrawTop) {
            redraw = false; redrawTop = false;
            draw_top_dashboard(ipStr, ssidStr, srvRes, sel);

            fb_fill_rect(GFX_BOTTOM, 0, 0, 320, 240, RGB8(20, 24, 34));

            fb_fill_rect(GFX_BOTTOM, 18, 20, 284, 38, sel==0 ? RGB8(37,99,235) : RGB8(32,39,54));
            fb_draw_rect_outline(GFX_BOTTOM, 18, 20, 284, 38, sel==0 ? RGB8(147,197,253) : RGB8(58,68,90));
            font12_draw_text(GFX_BOTTOM, 28, 33, 264, RGB8(255,255,255), TR(STR_MENU_LOCALSEND));

            fb_fill_rect(GFX_BOTTOM, 18, 64, 284, 38, sel==1 ? RGB8(16,135,100) : RGB8(32,39,54));
            fb_draw_rect_outline(GFX_BOTTOM, 18, 64, 284, 38, sel==1 ? RGB8(110,231,183) : RGB8(58,68,90));
            font12_draw_text(GFX_BOTTOM, 28, 77, 264, RGB8(255,255,255), TR(STR_MENU_WEB));

            fb_fill_rect(GFX_BOTTOM, 18, 108, 284, 38, sel==2 ? RGB8(124,58,237) : RGB8(32,39,54));
            fb_draw_rect_outline(GFX_BOTTOM, 18, 108, 284, 38, sel==2 ? RGB8(196,181,253) : RGB8(58,68,90));
            font12_draw_text(GFX_BOTTOM, 28, 121, 264, RGB8(255,255,255), TR(STR_MENU_BROWSER));

            fb_fill_rect(GFX_BOTTOM, 18, 152, 284, 38, sel==3 ? RGB8(180,83,9) : RGB8(32,39,54));
            fb_draw_rect_outline(GFX_BOTTOM, 18, 152, 284, 38, sel==3 ? RGB8(253,186,116) : RGB8(58,68,90));
            font12_draw_text(GFX_BOTTOM, 28, 165, 264, RGB8(255,255,255), TR(STR_MENU_BRIDGE));

            font12_draw_text(GFX_BOTTOM, 18, 206, 284, RGB8(148,163,184), TR(STR_MENU_HINT));
            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();
    }

    if(s_socOk) socExit();
    if(s_socBuf) { free(s_socBuf); s_socBuf = NULL; }
    if(s_mcuOk) mcuHwcExit();
    if(s_acOk) acExit();
    if(s_cfguOk) cfguExit();
    if(s_amOk) amExit();
    sound_exit(); font12_exit(); romfsExit(); gfxExit();
    return 0;
}
