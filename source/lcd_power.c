#include "lcd_power.h"

static bool s_lcdInited = false;
static bool s_lcdOff = false;
static aptHookCookie s_aptCookie;
static bool s_hookAdded = false;

static void lcd_apt_hook(APT_HookType hook, void* param) {
    (void)param;
    switch(hook) {
        case APTHOOK_ONSUSPEND:
        case APTHOOK_ONRESTORE:
        case APTHOOK_ONWAKEUP:
        case APTHOOK_ONEXIT:
            lcd_power_wake();
            break;
        default:
            break;
    }
}

bool lcd_power_init(void) {
    if(s_lcdInited) return true;
    if(R_SUCCEEDED(gspLcdInit())) {
        s_lcdInited = true;
        s_lcdOff = false;
        if(!s_hookAdded) {
            aptHook(&s_aptCookie, lcd_apt_hook, NULL);
            s_hookAdded = true;
        }
        return true;
    }
    return false;
}

void lcd_power_exit(void) {
    lcd_power_wake();
    if(s_hookAdded) {
        aptUnhook(&s_aptCookie);
        s_hookAdded = false;
    }
    if(s_lcdInited) {
        gspLcdExit();
        s_lcdInited = false;
    }
}

bool lcd_power_is_off(void) {
    return s_lcdOff;
}

void lcd_power_off(void) {
    if(!s_lcdInited || s_lcdOff) return;
    if(R_SUCCEEDED(GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTH))) {
        s_lcdOff = true;
    }
}

void lcd_power_wake(void) {
    if(!s_lcdInited) return;
    if(s_lcdOff) {
        GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
        s_lcdOff = false;
    }
}

void lcd_power_toggle(void) {
    if(s_lcdOff) lcd_power_wake();
    else lcd_power_off();
}

bool lcd_power_handle_wake(u32 keysDown, u32 keysHeld) {
    if(!s_lcdOff) return false;
    if(keysDown != 0 || (keysHeld & KEY_TOUCH) != 0) {
        lcd_power_wake();
        return true;
    }
    return false;
}
