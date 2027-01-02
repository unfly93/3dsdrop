#pragma once

#include <3ds.h>
#include <stdbool.h>

bool lcd_power_init(void);
void lcd_power_exit(void);

bool lcd_power_is_off(void);
void lcd_power_off(void);
void lcd_power_wake(void);
void lcd_power_toggle(void);

/* Returns true if screen was off and just woke up (caller should consume input & redraw). */
bool lcd_power_handle_wake(u32 keysDown, u32 keysHeld);
