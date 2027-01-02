#pragma once

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

const char* ctr_err_desc(Result res);
void ctr_err_format(Result res, const char* prefix, char* out, size_t outSz);
bool ctr_check_sd_space(u64 needBytes, char* errOut, size_t errSize);
