#pragma once
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int sock;
    volatile bool* running;
    volatile bool* cancel;
    const u8* preBuf;
    int preLen, prePos;
    u8* rxBuf;
    int rxPos, rxLen, rxCap;
    bool isChunked, hasCL, chunkCrlf, eof, err;
    u64 contentRem, chunkRem;
} http_stream_t;

bool http_hdr_line_has_ci(const char* start, const char* end, const char* needle);
bool http_hdr_is_chunked(const char* hdr, const char* hdrEnd);
bool http_hdr_get_content_length(const char* hdr, const char* hdrEnd, u64* outLen);

void http_stream_init(http_stream_t* s, int sock, volatile bool* running, volatile bool* cancel,
                      const u8* preBuf, int preLen, u8* rxBuf, int rxCap,
                      bool isChunked, bool hasCL, u64 contentLen);
int http_stream_read(http_stream_t* s, u8* dst, u32 maxLen);
