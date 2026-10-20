/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at www.aomedia.org/license/software. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at www.aomedia.org/license/patent.
 */

#include <assert.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <arm_acle.h>
#endif
#include <stdint.h>
#include <string.h>

#include "aom_dsp_rtcd.h"
#include "config/av2_rtcd.h"

/**
 * Calculates 32-bit CRC for the input buffer
 * polynomial is 0x11EDC6F41
 * @return A 32-bit unsigned integer representing the CRC
 */
uint32_t av2_get_crc32c_value_arm_crc32(void* crc_calculator, uint8_t* p, size_t len) {
    (void)crc_calculator;
    const uint8_t* buf = p;
    uint32_t       crc = 0xFFFFFFFF;

    // Align the input to the word boundary
    for (; len > 0 && ((uintptr_t)buf & 7); len--, buf++) {
        crc = __crc32cb(crc, *buf);
    }
    for (; len >= 8; len -= 8, buf += 8) {
        uint64_t v;
        memcpy(&v, buf, sizeof(v));
        crc = __crc32cd(crc, v);
    }
    for (; len > 0; len--, buf++) {
        crc = __crc32cb(crc, *buf);
    }
    return crc ^ 0xFFFFFFFF;
}

static INLINE uint64_t crc32c_bswap64(uint64_t v) {
#if defined(_MSC_VER) && !defined(__clang__)
    return _byteswap_uint64(v);
#else
    return __builtin_bswap64(v);
#endif
}

/* Second hash for the two-hash intrabc table: CRC-32C over the byte-reversed block. */
uint32_t av2_get_crc32c_rev_value_arm_crc32(void* crc_calculator, uint8_t* p, size_t len) {
    (void)crc_calculator;
    uint32_t crc = 0xFFFFFFFF;
    while (len >= 8) {
        uint64_t v;
        memcpy(&v, p + len - 8, sizeof(v));
        crc = __crc32cd(crc, crc32c_bswap64(v));
        len -= 8;
    }
    while (len) {
        len--;
        crc = __crc32cb(crc, p[len]);
    }
    return crc ^ 0xFFFFFFFF;
}

uint64_t av2_tx_cache_hash_arm_crc32(const int16_t* residual, int stride, int tx_w, int tx_h, int qindex,
                                     int txb_skip_ctx, int dc_sign_ctx) {
    assert(stride >= tx_w);
    assert((tx_w & 3) == 0);
    uint32_t crc_lo = 0xFFFFFFFFu;
    uint32_t crc_hi = 0x9E3779B9u;
    for (int r = 0; r < tx_h; ++r) {
        const int16_t* row = residual + (size_t)r * stride;
        for (int c = 0; c < tx_w; c += 4) {
            uint64_t v;
            memcpy(&v, &row[c], sizeof(v));
            crc_lo = __crc32cd(crc_lo, v);
            crc_hi = __crc32cd(crc_hi, v ^ 0xA5A5A5A5A5A5A5A5ULL);
        }
    }
    const uint64_t meta0 = ((uint64_t)qindex << 32) | ((uint64_t)txb_skip_ctx << 16) | (uint32_t)dc_sign_ctx;
    const uint64_t meta1 = ((uint64_t)tx_w << 32) | (uint32_t)tx_h;
    crc_lo               = __crc32cd(crc_lo, meta0);
    crc_hi               = __crc32cd(crc_hi, meta1);
    return ((uint64_t)crc_hi << 32) | crc_lo;
}
