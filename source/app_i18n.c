#include "app_i18n.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

void app_i18n_init(const char* pref_lang) {
    ctr_i18n_init(&g_app_i18n_table, APP_I18N_OVERRIDE_DIR);
    app_i18n_apply(pref_lang);
}

void app_i18n_apply(const char* pref_lang) {
    char resolved[CTR_I18N_CODE_MAX];
    ctr_i18n_3ds_resolve_lang(pref_lang, resolved, sizeof(resolved));
    if (!ctr_i18n_set_by_code(resolved)) {
        ctr_i18n_set_by_code("en");
    }
}

size_t app_i18n_get_options(char out_codes[][CTR_I18N_CODE_MAX], size_t max_codes) {
    if (!out_codes || max_codes == 0u) return 0u;
    snprintf(out_codes[0], CTR_I18N_CODE_MAX, "auto");
    if (max_codes == 1u) return 1u;
    size_t n = ctr_i18n_list_available(out_codes + 1, max_codes - 1u);
    return 1u + n;
}

const char* app_i18n_option_label(const char* code, char* buf, size_t cap) {
    if (!code || !code[0] || strcasecmp(code, "auto") == 0) {
        return TR(STR_LANG_AUTO);
    }

    size_t builtin_n = ctr_i18n_lang_count();
    for (size_t i = 0u; i < builtin_n; ++i) {
        if (strcasecmp(ctr_i18n_lang_code(i), code) == 0) {
            if (g_app_i18n_table.tables && g_app_i18n_table.tables[i]) {
                const char* native = g_app_i18n_table.tables[i][STR_LANG_NATIVE_NAME];
                if (native && native[0]) return native;
            }
            break;
        }
    }

    if (strcasecmp(ctr_i18n_active_code(), code) == 0) {
        const char* active_native = TR(STR_LANG_NATIVE_NAME);
        if (active_native && active_native[0] &&
            (strcasecmp(code, "en") == 0 || strcmp(active_native, "English") != 0)) {
            return active_native;
        }
    }

    if (buf && cap > 0u) {
        snprintf(buf, cap, "%s", code);
        return buf;
    }
    return code;
}
