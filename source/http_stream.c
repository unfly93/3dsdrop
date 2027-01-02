#include "http_stream.h"
#include "transfer_engine.h"

bool http_hdr_line_has_ci(const char* start, const char* end, const char* needle) {
    return ctr_http_hdr_line_has_ci(start, end, needle);
}

bool http_hdr_is_chunked(const char* hdr, const char* hdrEnd) {
    return ctr_http_hdr_is_chunked(hdr, hdrEnd);
}

bool http_hdr_get_content_length(const char* hdr, const char* hdrEnd, u64* outLen) {
    return ctr_http_hdr_get_content_length(hdr, hdrEnd, outLen);
}

void http_stream_init(http_stream_t* s, int sock, volatile bool* running, volatile bool* cancel,
                      const u8* preBuf, int preLen, u8* rxBuf, int rxCap,
                      bool isChunked, bool hasCL, u64 contentLen) {
    ctr_http_stream_init(s, sock, running, cancel, preBuf, preLen, rxBuf, rxCap,
                         isChunked, hasCL, contentLen, te_get_sock_buf_size(), 8000u);
}

int http_stream_read(http_stream_t* s, u8* dst, u32 maxLen) {
    return ctr_http_stream_read(s, dst, maxLen);
}
