/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#include <arm_neon.h>
#include "mem_neon.h"
#include "neon_sve_bridge.h"

static inline uint64_t avm_mse_4xh_16bit_highbd_sve(uint16_t* dst, int dstride, uint16_t* src, int sstride, int h) {
    uint64x2_t sse[2] = {vdupq_n_u64(0), vdupq_n_u64(0)};

    do {
        uint16x8_t d0 = load_u16_4x2(dst + 0 * dstride, dstride);
        uint16x8_t d1 = load_u16_4x2(dst + 2 * dstride, dstride);
        uint16x8_t s0 = load_u16_4x2(src + 0 * sstride, sstride);
        uint16x8_t s1 = load_u16_4x2(src + 2 * sstride, sstride);

        uint16x8_t e0 = vabdq_u16(d0, s0);
        uint16x8_t e1 = vabdq_u16(d1, s1);

        sse[0] = svt_udotq_u16(sse[0], e0, e0);
        sse[1] = svt_udotq_u16(sse[1], e1, e1);

        dst += 4 * dstride;
        src += 4 * sstride;
        h -= 4;
    } while (h != 0);

    return vaddvq_u64(vaddq_u64(sse[0], sse[1]));
}

static inline uint64_t avm_mse_8xh_16bit_highbd_sve(uint16_t* dst, int dstride, uint16_t* src, int sstride, int h) {
    uint64x2_t sse[2] = {vdupq_n_u64(0), vdupq_n_u64(0)};

    do {
        uint16x8_t d0, d1, s0, s1;
        load_u16_8x2(dst, dstride, &d0, &d1);
        load_u16_8x2(src, sstride, &s0, &s1);

        uint16x8_t e0 = vabdq_u16(d0, s0);
        uint16x8_t e1 = vabdq_u16(d1, s1);

        sse[0] = svt_udotq_u16(sse[0], e0, e0);
        sse[1] = svt_udotq_u16(sse[1], e1, e1);

        dst += 2 * dstride;
        src += 2 * sstride;
        h -= 2;
    } while (h != 0);

    return vaddvq_u64(vaddq_u64(sse[0], sse[1]));
}

uint64_t avm_mse_wxh_16bit_highbd_sve(uint16_t* dst, int dstride, uint16_t* src, int sstride, int w, int h) {
    assert((w == 4 || w == 8) && (h == 4 || h == 8) && "w and h must be 4 or 8");

    if (w == 4) {
        return avm_mse_4xh_16bit_highbd_sve(dst, dstride, src, sstride, h);
    } else {
        return avm_mse_8xh_16bit_highbd_sve(dst, dstride, src, sstride, h);
    }
}
