#pragma once
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool cia_ends_with_ext(const char* name);
Result cia_parse_title_id(u64* outTitleId, const u8* buf, size_t size);
FS_MediaType cia_get_destination(u64 titleId);
bool cia_seed_http_cb(const char* url, uint8_t outSeed[16], void* userCtx);
Result cia_prepare_and_start(const u8* hdrBuf, size_t hdrSize, u64* outTitleId, Handle* outHandle, char* errOut, size_t errSize);
Result cia_prepare_and_start_ex(const u8* hdrBuf, size_t hdrSize, u64 expectedSize, u64* outTitleId, Handle* outHandle, char* errOut, size_t errSize);
Result cia_finish_and_seed(Handle handle, u64 titleId, char* errOut, size_t errSize);
