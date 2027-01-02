#include "ctr_err.h"
#include "app_i18n.h"
#include "ctr_transfer_core.h"
#include "ctr_transfer_pipe.h"
#include <stdio.h>

const char* ctr_err_desc(Result res) {
    switch (ctr_transfer_classify_result((uint32_t)res)) {
        case CTR_TR_RES_NO_SPACE:        return TR(STR_ERR_NO_SPACE);
        case CTR_TR_RES_BAD_SIG:         return TR(STR_ERR_BAD_SIG);
        case CTR_TR_RES_BAD_CIA:         return TR(STR_ERR_BAD_CIA);
        case CTR_TR_RES_ALREADY_EXISTS:  return TR(STR_ERR_ALREADY_EXISTS);
        case CTR_TR_RES_NOT_FOUND:       return TR(STR_ERR_NOT_FOUND);
        case CTR_TR_RES_WRITE_PROTECTED: return TR(STR_ERR_WRITE_PROT);
        case CTR_TR_RES_NO_PERMISSION:   return TR(STR_ERR_NO_PERM);
        case CTR_TR_RES_OOM:             return TR(STR_ERR_OOM);
        case CTR_TR_RES_CANCELED:        return TR(STR_ST_CANCELED);
        default:                         return NULL;
    }
}

void ctr_err_format(Result res, const char* prefix, char* out, size_t outSz) {
    if(!out || outSz == 0) return;
    const char* desc = ctr_err_desc(res);
    if(prefix && prefix[0]) {
        if(desc && desc[0]) {
            snprintf(out, outSz, "%s: %s (0x%08lX)", prefix, desc, (unsigned long)res);
        } else {
            snprintf(out, outSz, "%s: 0x%08lX", prefix, (unsigned long)res);
        }
    } else {
        if(desc && desc[0]) {
            snprintf(out, outSz, "%s (0x%08lX)", desc, (unsigned long)res);
        } else {
            snprintf(out, outSz, "0x%08lX", (unsigned long)res);
        }
    }
}

bool ctr_check_sd_space(u64 needBytes, char* errOut, size_t errSize) {
    uint64_t freeBytes = 0;
    if(ctr_fs_check_sd_space(needBytes, &freeBytes)) {
        return true;
    }
    if(errOut && errSize > 0) {
        snprintf(errOut, errSize, TR(STR_ERR_SD_SPACE_FMT),
                 (double)needBytes / 1048576.0, (double)freeBytes / 1048576.0);
    }
    return false;
}
