#pragma once

#include <stdbool.h>
#include <stdint.h>

// Compact QR code encoder: byte mode, error correction level M, versions 1 to 10 (up to 213 bytes).
// Based on ISO/IEC 18004 and ported from NSA (MIT License).

#define QR_MAX_VERSION 10
#define QR_MAX_SIZE (QR_MAX_VERSION * 4 + 17)

typedef struct qr_code_s {
    int size;                                   // Modules per side (21 for version 1, +4 per version).
    uint8_t modules[QR_MAX_SIZE * QR_MAX_SIZE]; // 1 dark, 0 light, row by row.
} qr_code;

// Returns false when the text does not fit in version 10.
bool qr_encode(const char* text, qr_code* out);

static inline bool qr_dark(const qr_code* qr, int x, int y) {
    return qr->modules[y * qr->size + x] != 0;
}
