#include "http_stream.h"
#include "transfer_engine.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

bool http_hdr_line_has_ci(const char* start, const char* end, const char* needle) {
    size_t nlen = strlen(needle);
    for(const char* s = start; s + nlen <= end; s++) {
        if(strncasecmp(s, needle, nlen) == 0) return true;
    }
    return false;
}

bool http_hdr_is_chunked(const char* hdr, const char* hdrEnd) {
    for(const char* p = hdr; p < hdrEnd; ) {
        const char* nl = strstr(p, "\r\n");
        const char* lineEnd = (nl && nl < hdrEnd) ? nl : hdrEnd;
        if(strncasecmp(p, "Transfer-Encoding:", 18) == 0 &&
           http_hdr_line_has_ci(p + 18, lineEnd, "chunked")) {
            return true;
        }
        if(!nl || nl >= hdrEnd) break;
        p = nl + 2;
    }
    return false;
}

bool http_hdr_get_content_length(const char* hdr, const char* hdrEnd, u64* outLen) {
    for(const char* p = hdr; p < hdrEnd; ) {
        const char* nl = strstr(p, "\r\n");
        if(strncasecmp(p, "Content-Length:", 15) == 0) {
            if(outLen) *outLen = strtoull(p + 15, NULL, 10);
            return true;
        }
        if(!nl || nl >= hdrEnd) break;
        p = nl + 2;
    }
    return false;
}

void http_stream_init(http_stream_t* s, int sock, volatile bool* running, volatile bool* cancel,
                      const u8* preBuf, int preLen, u8* rxBuf, int rxCap,
                      bool isChunked, bool hasCL, u64 contentLen) {
    memset(s, 0, sizeof(*s));
    s->sock = sock;
    s->running = running;
    s->cancel = cancel;
    s->preBuf = preBuf;
    s->preLen = preLen;
    s->rxBuf = rxBuf;
    s->rxCap = rxCap;
    s->isChunked = isChunked;
    s->hasCL = hasCL;
    s->contentRem = contentLen;
}

static int hs_recv(http_stream_t* s, u8* dst, int len) {
    u64 t0 = osGetTime();
    while(*s->running) {
        if(s->cancel && *s->cancel) { errno = ECANCELED; return -1; }
        int n = te_recv_chunk(s->sock, dst, len, s->running, 500);
        if(n >= 0) return n;
        if(errno != ETIMEDOUT) return -1;
        if(osGetTime() - t0 >= 8000) { errno = ETIMEDOUT; return -1; }
    }
    errno = ECANCELED;
    return -1;
}

static bool hs_fill(http_stream_t* s) {
    s->rxPos = s->rxLen = 0;
    if(s->prePos < s->preLen) {
        int n = s->preLen - s->prePos;
        if(n > s->rxCap) n = s->rxCap;
        memcpy(s->rxBuf, s->preBuf + s->prePos, (size_t)n);
        s->prePos += n;
        s->rxLen = n;
        return true;
    }
    if(s->cancel && *s->cancel) { s->err = true; return false; }
    int n = hs_recv(s, s->rxBuf, s->rxCap);
    if(s->cancel && *s->cancel) { s->err = true; return false; }
    if(n > 0) { s->rxLen = n; return true; }
    if(n == 0) s->eof = true; else s->err = true;
    return false;
}

static inline bool hs_byte(http_stream_t* s, u8* out) {
    if(s->rxPos < s->rxLen) { *out = s->rxBuf[s->rxPos++]; return true; }
    if(!hs_fill(s)) { s->err = true; return false; }
    *out = s->rxBuf[s->rxPos++];
    return true;
}

static int hs_raw(http_stream_t* s, u8* dst, u32 len) {
    if(!len) return 0;
    if(s->rxPos < s->rxLen) {
        u32 av = (u32)(s->rxLen - s->rxPos), tk = len < av ? len : av;
        memcpy(dst, s->rxBuf + s->rxPos, tk);
        s->rxPos += (int)tk;
        return (int)tk;
    }
    if(s->prePos < s->preLen) {
        u32 av = (u32)(s->preLen - s->prePos), tk = len < av ? len : av;
        memcpy(dst, s->preBuf + s->prePos, tk);
        s->prePos += (int)tk;
        return (int)tk;
    }
    if((int)len >= s->rxCap || !s->isChunked) {
        if(s->cancel && *s->cancel) { s->err = true; return -1; }
        int n = hs_recv(s, dst, (int)len);
        if(s->cancel && *s->cancel) { s->err = true; return -1; }
        if(n <= 0) { if(n < 0) s->err = true; else s->eof = true; }
        return n;
    }
    if(!hs_fill(s)) return s->err ? -1 : 0;
    u32 av = (u32)s->rxLen, tk = len < av ? len : av;
    memcpy(dst, s->rxBuf, tk);
    s->rxPos = (int)tk;
    return (int)tk;
}

int http_stream_read(http_stream_t* s, u8* dst, u32 maxLen) {
    if(s->err) return -1;
    if(s->eof) return 0;
    if(!s->isChunked) {
        if(s->hasCL) {
            if(!s->contentRem) { s->eof = true; return 0; }
            u32 w = s->contentRem < maxLen ? (u32)s->contentRem : maxLen;
            int n = hs_raw(s, dst, w);
            if(n > 0) { s->contentRem -= (u64)n; if(!s->contentRem) s->eof = true; return n; }
            s->err = true; return -1;
        }
        int n = hs_raw(s, dst, maxLen);
        if(n == 0) s->eof = true;
        return n;
    }

    while(!s->eof && !s->err) {
        if(s->chunkRem > 0) {
            u32 w = s->chunkRem < maxLen ? (u32)s->chunkRem : maxLen;
            int n = hs_raw(s, dst, w);
            if(n > 0) { s->chunkRem -= (u64)n; if(!s->chunkRem) s->chunkCrlf = true; return n; }
            s->err = true; return -1;
        }
        if(s->chunkCrlf) {
            u8 ch = 0;
            while(hs_byte(s, &ch)) if(ch == '\n') break;
            if(s->err) return -1;
            s->chunkCrlf = false;
        }
        u64 sz = 0; bool got = false, ext = false; u8 ch = 0;
        while(hs_byte(s, &ch)) {
            if(ch == '\n') break;
            if(ch == '\r') continue;
            if(ch == ';') { ext = true; continue; }
            if(!ext) {
                int hv = (ch >= '0' && ch <= '9') ? (ch - '0')
                       : (ch >= 'a' && ch <= 'f') ? (10 + ch - 'a')
                       : (ch >= 'A' && ch <= 'F') ? (10 + ch - 'A') : -1;
                if(hv >= 0) { sz = (sz << 4) | (u64)hv; got = true; }
            }
        }
        if(s->err || !got) { s->err = true; return -1; }
        if(!sz) {
            int ll = 0;
            while(hs_byte(s, &ch)) {
                if(ch == '\n') { if(!ll) break; ll = 0; }
                else if(ch != '\r') ll++;
            }
            s->err = false;
            s->eof = true;
            return 0;
        }
        s->chunkRem = sz;
    }
    return s->err ? -1 : 0;
}
