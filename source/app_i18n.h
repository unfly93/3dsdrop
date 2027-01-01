#pragma once

#include "ctr_i18n.h"
#include "ctr_i18n_3ds.h"
#include "app_i18n_ids.h"
#include <stddef.h>

#define APP_I18N_OVERRIDE_DIR "sdmc:/3ds/3dsdrop/lang"
#define APP_I18N_MAX_OPTIONS  32u

#define TR(id) ctr_i18n_tr((uint32_t)(id))

void app_i18n_init(const char* pref_lang);
void app_i18n_apply(const char* pref_lang);
size_t app_i18n_get_options(char out_codes[][CTR_I18N_CODE_MAX], size_t max_codes);
const char* app_i18n_option_label(const char* code, char* buf, size_t cap);
