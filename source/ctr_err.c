#include "ctr_err.h"
#include "app_i18n.h"
#include <stdio.h>

const char* ctr_err_desc(Result res) {
    u32 code = (u32)res;
    switch(code) {
        case 0xC86044D2u:
        case 0xC8A044D2u:
        case 0xC86044D0u:
            return TR(STR_ERR_NO_SPACE);
        case 0xD8E0806Au:
            return TR(STR_ERR_BAD_SIG);
        case 0xD8E08025u:
        case 0xD8E08067u:
        case 0xD8A08004u:
        case 0xC8E08001u:
            return TR(STR_ERR_BAD_CIA);
        case 0xD8E08065u:
        case 0xC8E08027u:
            return TR(STR_ERR_ALREADY_EXISTS);
        case 0xC8804478u:
        case 0xC8804470u:
        case 0xC920454Eu:
            return TR(STR_ERR_NOT_FOUND);
        case 0xC82044BEu:
        case 0xC8A044DCu:
        case 0xC8A044DBu:
            return TR(STR_ERR_WRITE_PROT);
        default:
            break;
    }

    u32 mod  = (u32)R_MODULE(res);
    u32 desc = (u32)R_DESCRIPTION(res);
    u32 sum  = (u32)R_SUMMARY(res);

    if(desc == RD_NOT_AUTHORIZED) return TR(STR_ERR_NO_PERM);
    if(desc == RD_ALREADY_EXISTS) return TR(STR_ERR_ALREADY_EXISTS);
    if(desc == RD_OUT_OF_MEMORY)  return TR(STR_ERR_OOM);

    if(mod == RM_AM || mod == RM_AM_LOW) {
        if(desc == 0x6Au) return TR(STR_ERR_BAD_SIG);
        if(desc == 0x25u || desc == 0x67u) return TR(STR_ERR_BAD_CIA);
    }
    if(mod == RM_FS || mod == RM_SDMC || mod == RM_FATFS) {
        if(desc == 210u || desc == 200u) return TR(STR_ERR_NO_SPACE);
        if(desc == 120u) return TR(STR_ERR_NOT_FOUND);
        if(desc == 190u) return TR(STR_ERR_ALREADY_EXISTS);
    }

    if(sum == RS_OUTOFRESOURCE) {
        if(mod == RM_FS || mod == RM_AM || mod == RM_SDMC || mod == RM_FATFS) {
            return TR(STR_ERR_NO_SPACE);
        }
        return TR(STR_ERR_OOM);
    }
    if(sum == RS_NOTFOUND) return TR(STR_ERR_NOT_FOUND);
    if(sum == RS_CANCELED) return TR(STR_ST_CANCELED);
    return NULL;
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
    if(needBytes == 0) return true;
    FS_ArchiveResource ri = {0};
    if(R_FAILED(FSUSER_GetArchiveResource(&ri, SYSTEM_MEDIATYPE_SD)) || ri.clusterSize == 0) {
        return true;
    }
    u64 freeBytes = (u64)ri.freeClusters * (u64)ri.clusterSize;
    if(freeBytes < needBytes) {
        if(errOut && errSize > 0) {
            snprintf(errOut, errSize, TR(STR_ERR_SD_SPACE_FMT),
                     (double)needBytes / 1048576.0, (double)freeBytes / 1048576.0);
        }
        return false;
    }
    return true;
}
