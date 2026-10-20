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

// NEON affine warp filter (AArch64), same output as av2_highbd_warp_affine_c().
// Each 8x8 block is filtered horizontally into 15 rows of 16-bit intermediates,
// then vertically into the output block. Reference columns outside the frame
// are never read: rows near the left/right edge are loaded from inside the
// frame and the edge columns are replicated with TBL.
#include <arm_neon.h>
#include <assert.h>

#include "common_dsp_rtcd.h"
#include "transpose_neon.h"

#include "avm/avm_integer.h"
#include "av2/common/convolve2.h"
#include "av2/common/warp_motion2.h"

static const int16_t warp_iota[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

typedef struct WarpOutParams {
    int32x4_t  vert_offset;
    int32x4_t  vert_shift;
    int32x4_t  avg_offset;
    int32x4_t  avg_shift;
    uint16x8_t max_pixel;
    int        is_compound;
    int        do_average;
    int        use_wtd_comp_avg;
    int        fwd_offset;
    int        bck_offset;
} WarpOutParams;

// pos carries the rounding offset and the 3 * WARPEDPIXEL_PREC_SHIFTS table
// offset, so the filter index is a plain shift.
static AVM_FORCE_INLINE int16x8_t warp_filter(int pos) {
    return vld1q_s16(av2_warped_filter[pos >> WARPEDDIFF_PREC_BITS]);
}

// Horizontal filter, one row of 8 outputs, 32-bit sums (any bit depth).
// Output l uses filter (sx + l * alpha) on pixels s[l .. l + 7].
static AVM_FORCE_INLINE int16x8_t horiz_8f(const uint16x8_t s0, const uint16x8_t s1, int sx, int alpha,
                                           const int32x4_t offset, const int32x4_t shift) {
    const int16x8_t r0 = vreinterpretq_s16_u16(s0);
    const int16x8_t r1 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 1));
    const int16x8_t r2 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 2));
    const int16x8_t r3 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 3));
    const int16x8_t r4 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 4));
    const int16x8_t r5 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 5));
    const int16x8_t r6 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 6));
    const int16x8_t r7 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 7));

    const int16x8_t f0 = warp_filter(sx + 0 * alpha);
    const int16x8_t f1 = warp_filter(sx + 1 * alpha);
    const int16x8_t f2 = warp_filter(sx + 2 * alpha);
    const int16x8_t f3 = warp_filter(sx + 3 * alpha);
    const int16x8_t f4 = warp_filter(sx + 4 * alpha);
    const int16x8_t f5 = warp_filter(sx + 5 * alpha);
    const int16x8_t f6 = warp_filter(sx + 6 * alpha);
    const int16x8_t f7 = warp_filter(sx + 7 * alpha);

    const int32x4_t m0 = vmlal_high_s16(vmull_s16(vget_low_s16(f0), vget_low_s16(r0)), f0, r0);
    const int32x4_t m1 = vmlal_high_s16(vmull_s16(vget_low_s16(f1), vget_low_s16(r1)), f1, r1);
    const int32x4_t m2 = vmlal_high_s16(vmull_s16(vget_low_s16(f2), vget_low_s16(r2)), f2, r2);
    const int32x4_t m3 = vmlal_high_s16(vmull_s16(vget_low_s16(f3), vget_low_s16(r3)), f3, r3);
    const int32x4_t m4 = vmlal_high_s16(vmull_s16(vget_low_s16(f4), vget_low_s16(r4)), f4, r4);
    const int32x4_t m5 = vmlal_high_s16(vmull_s16(vget_low_s16(f5), vget_low_s16(r5)), f5, r5);
    const int32x4_t m6 = vmlal_high_s16(vmull_s16(vget_low_s16(f6), vget_low_s16(r6)), f6, r6);
    const int32x4_t m7 = vmlal_high_s16(vmull_s16(vget_low_s16(f7), vget_low_s16(r7)), f7, r7);

    int32x4_t lo = vpaddq_s32(vpaddq_s32(m0, m1), vpaddq_s32(m2, m3));
    int32x4_t hi = vpaddq_s32(vpaddq_s32(m4, m5), vpaddq_s32(m6, m7));
    lo           = vrshlq_s32(vaddq_s32(lo, offset), shift);
    hi           = vrshlq_s32(vaddq_s32(hi, offset), shift);
    return vcombine_s16(vmovn_s32(lo), vmovn_s32(hi));
}

// Horizontal filter with alpha == 0: one filter for the whole row.
static AVM_FORCE_INLINE int16x8_t horiz_1f(const uint16x8_t s0, const uint16x8_t s1, int sx, const int32x4_t offset,
                                           const int32x4_t shift) {
    const int16x8_t r0 = vreinterpretq_s16_u16(s0);
    const int16x8_t r1 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 1));
    const int16x8_t r2 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 2));
    const int16x8_t r3 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 3));
    const int16x8_t r4 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 4));
    const int16x8_t r5 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 5));
    const int16x8_t r6 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 6));
    const int16x8_t r7 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 7));
    const int16x8_t f  = warp_filter(sx);

    int32x4_t lo = vmlal_laneq_s16(offset, vget_low_s16(r0), f, 0);
    int32x4_t hi = vmlal_laneq_s16(offset, vget_high_s16(r0), f, 0);
    lo           = vmlal_laneq_s16(lo, vget_low_s16(r1), f, 1);
    hi           = vmlal_laneq_s16(hi, vget_high_s16(r1), f, 1);
    lo           = vmlal_laneq_s16(lo, vget_low_s16(r2), f, 2);
    hi           = vmlal_laneq_s16(hi, vget_high_s16(r2), f, 2);
    lo           = vmlal_laneq_s16(lo, vget_low_s16(r3), f, 3);
    hi           = vmlal_laneq_s16(hi, vget_high_s16(r3), f, 3);
    lo           = vmlal_laneq_s16(lo, vget_low_s16(r4), f, 4);
    hi           = vmlal_laneq_s16(hi, vget_high_s16(r4), f, 4);
    lo           = vmlal_laneq_s16(lo, vget_low_s16(r5), f, 5);
    hi           = vmlal_laneq_s16(hi, vget_high_s16(r5), f, 5);
    lo           = vmlal_laneq_s16(lo, vget_low_s16(r6), f, 6);
    hi           = vmlal_laneq_s16(hi, vget_high_s16(r6), f, 6);
    lo           = vmlal_laneq_s16(lo, vget_low_s16(r7), f, 7);
    hi           = vmlal_laneq_s16(hi, vget_high_s16(r7), f, 7);
    lo           = vrshlq_s32(lo, shift);
    hi           = vrshlq_s32(hi, shift);
    return vcombine_s16(vmovn_s32(lo), vmovn_s32(hi));
}

// 8-bit input: with the 1 << (bd + FILTER_BITS - 1) offset every horizontal
// sum lies in [0, 65535], so 16-bit wrapping arithmetic gives the exact sum.
static AVM_FORCE_INLINE int16x8_t horiz_8f_lbd(const uint16x8_t s0, const uint16x8_t s1, int sx, int alpha,
                                               const int16x8_t offset, const int16x8_t shift) {
    const int16x8_t r0 = vreinterpretq_s16_u16(s0);
    const int16x8_t r1 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 1));
    const int16x8_t r2 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 2));
    const int16x8_t r3 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 3));
    const int16x8_t r4 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 4));
    const int16x8_t r5 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 5));
    const int16x8_t r6 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 6));
    const int16x8_t r7 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 7));

    const int16x8_t p0 = vmulq_s16(warp_filter(sx + 0 * alpha), r0);
    const int16x8_t p1 = vmulq_s16(warp_filter(sx + 1 * alpha), r1);
    const int16x8_t p2 = vmulq_s16(warp_filter(sx + 2 * alpha), r2);
    const int16x8_t p3 = vmulq_s16(warp_filter(sx + 3 * alpha), r3);
    const int16x8_t p4 = vmulq_s16(warp_filter(sx + 4 * alpha), r4);
    const int16x8_t p5 = vmulq_s16(warp_filter(sx + 5 * alpha), r5);
    const int16x8_t p6 = vmulq_s16(warp_filter(sx + 6 * alpha), r6);
    const int16x8_t p7 = vmulq_s16(warp_filter(sx + 7 * alpha), r7);

    const int16x8_t p0123 = vpaddq_s16(vpaddq_s16(p0, p1), vpaddq_s16(p2, p3));
    const int16x8_t p4567 = vpaddq_s16(vpaddq_s16(p4, p5), vpaddq_s16(p6, p7));
    const int16x8_t sum   = vaddq_s16(vpaddq_s16(p0123, p4567), offset);
    return vreinterpretq_s16_u16(vrshlq_u16(vreinterpretq_u16_s16(sum), shift));
}

static AVM_FORCE_INLINE int16x8_t horiz_1f_lbd(const uint16x8_t s0, const uint16x8_t s1, int sx, const int16x8_t offset,
                                               const int16x8_t shift) {
    const int16x8_t r0 = vreinterpretq_s16_u16(s0);
    const int16x8_t r1 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 1));
    const int16x8_t r2 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 2));
    const int16x8_t r3 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 3));
    const int16x8_t r4 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 4));
    const int16x8_t r5 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 5));
    const int16x8_t r6 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 6));
    const int16x8_t r7 = vreinterpretq_s16_u16(vextq_u16(s0, s1, 7));
    const int16x8_t f  = warp_filter(sx);

    int16x8_t sum = vmlaq_laneq_s16(offset, r0, f, 0);
    sum           = vmlaq_laneq_s16(sum, r1, f, 1);
    sum           = vmlaq_laneq_s16(sum, r2, f, 2);
    sum           = vmlaq_laneq_s16(sum, r3, f, 3);
    sum           = vmlaq_laneq_s16(sum, r4, f, 4);
    sum           = vmlaq_laneq_s16(sum, r5, f, 5);
    sum           = vmlaq_laneq_s16(sum, r6, f, 6);
    sum           = vmlaq_laneq_s16(sum, r7, f, 7);
    return vreinterpretq_s16_u16(vrshlq_u16(vreinterpretq_u16_s16(sum), shift));
}

// Filters the 15 intermediate rows of one block. interior: all 16 loaded
// columns ix4 - 7 .. ix4 + 8 are inside the frame; otherwise each row is
// loaded from columns start .. start + 15 and permuted with TBL so that every
// sample equals the C reference's clamped column.
static AVM_FORCE_INLINE void horiz_rows(const uint16_t* ref, int height, int stride, int ix4, int iy4, int sx4,
                                        int alpha, int beta, int bd, int round_0, int start, const uint8x16_t idx0,
                                        const uint8x16_t idx1, int16x8_t* tmp, const int interior,
                                        const int one_filter) {
    const int       lbd     = bd == 8;
    const int32x4_t offset  = vdupq_n_s32(1 << (bd + FILTER_BITS - 1));
    const int32x4_t shift   = vdupq_n_s32(-round_0);
    const int16x8_t offset4 = vdupq_n_s16((int16_t)(1 << (bd + FILTER_BITS - 1)));
    const int16x8_t shift4  = vdupq_n_s16((int16_t)-round_0);
    const uint16_t* src_off = ref + (interior ? ix4 - 7 : start);

    for (int k = 0; k < 15; ++k) {
        const int       iy  = clamp(iy4 + k - 7, 0, height - 1);
        const uint16_t* src = src_off + iy * stride;
        uint16x8_t      s0, s1;
        if (interior) {
            s0 = vld1q_u16(src);
            s1 = vld1q_u16(src + 8);
        } else {
            uint8x16x2_t d;
            d.val[0] = vreinterpretq_u8_u16(vld1q_u16(src));
            d.val[1] = vreinterpretq_u8_u16(vld1q_u16(src + 8));
            s0       = vreinterpretq_u16_u8(vqtbl2q_u8(d, idx0));
            s1       = vreinterpretq_u16_u8(vqtbl2q_u8(d, idx1));
        }
        const int sx = sx4 + beta * (k - 3);
        if (lbd) {
            tmp[k] = one_filter ? horiz_1f_lbd(s0, s1, sx, offset4, shift4)
                                : horiz_8f_lbd(s0, s1, sx, alpha, offset4, shift4);
        } else {
            tmp[k] = one_filter ? horiz_1f(s0, s1, sx, offset, shift) : horiz_8f(s0, s1, sx, alpha, offset, shift);
        }
    }
}

static AVM_FORCE_INLINE void warp_horizontal(const uint16_t* ref, int width, int height, int stride, int ix4, int iy4,
                                             int sx4, int alpha, int beta, int bd, int round_0, int16x8_t* tmp) {
    if (ix4 <= -7 || ix4 >= width + 6) {
        // Every tap reads the same edge column and the filter taps sum to
        // 1 << FILTER_BITS.
        const int col = ix4 <= -7 ? 0 : width - 1;
        for (int k = 0; k < 15; ++k) {
            const int     iy  = clamp(iy4 + k - 7, 0, height - 1);
            const int32_t sum = (1 << (bd + FILTER_BITS - 1)) + ref[iy * stride + col] * (1 << FILTER_BITS);
            tmp[k]            = vdupq_n_s16((int16_t)ROUND_POWER_OF_TWO(sum, round_0));
        }
        return;
    }

    const uint8x16_t no_idx = vdupq_n_u8(0);
    if (ix4 - 7 >= 0 && ix4 + 8 <= width - 1) {
        if (alpha == 0) {
            horiz_rows(ref, height, stride, ix4, iy4, sx4, alpha, beta, bd, round_0, 0, no_idx, no_idx, tmp, 1, 1);
        } else {
            horiz_rows(ref, height, stride, ix4, iy4, sx4, alpha, beta, bd, round_0, 0, no_idx, no_idx, tmp, 1, 0);
        }
        return;
    }

    // Column n of the 16-wide window maps to clamp(ix4 - 7 + n, 0, width - 1),
    // which lies in start .. start + 15. Requires width >= 16.
    const int       start = clamp(ix4 - 7, 0, width - 16);
    const int16x8_t rel   = vdupq_n_s16((int16_t)(ix4 - 7 - start));
    const int16x8_t zero  = vdupq_n_s16(0);
    const int16x8_t max   = vdupq_n_s16(15);
    const int16x8_t c0    = vminq_s16(vmaxq_s16(vaddq_s16(rel, vld1q_s16(warp_iota)), zero), max);
    const int16x8_t c1    = vminq_s16(vmaxq_s16(vaddq_s16(rel, vld1q_s16(warp_iota + 8)), zero), max);
    // Byte indices of 16-bit lane c: (2c, 2c + 1) = c * 0x0202 + 0x0100.
    const uint16x8_t lane_bytes = vdupq_n_u16(0x0100);
    const uint8x16_t idx0       = vreinterpretq_u8_u16(vmlaq_n_u16(lane_bytes, vreinterpretq_u16_s16(c0), 0x0202));
    const uint8x16_t idx1       = vreinterpretq_u8_u16(vmlaq_n_u16(lane_bytes, vreinterpretq_u16_s16(c1), 0x0202));
    if (alpha == 0) {
        horiz_rows(ref, height, stride, ix4, iy4, sx4, alpha, beta, bd, round_0, start, idx0, idx1, tmp, 0, 1);
    } else {
        horiz_rows(ref, height, stride, ix4, iy4, sx4, alpha, beta, bd, round_0, start, idx0, idx1, tmp, 0, 0);
    }
}

// Vertical filter, one row of 8 outputs. Output l uses filter
// (sy + l * gamma) on column l of t[0 .. 7]; the filters are transposed so that
// each tap is applied to a whole row of t.
static AVM_FORCE_INLINE void vert_8f(const int16x8_t* t, int sy, int gamma, int32x4_t* lo, int32x4_t* hi) {
    int16x8_t f0 = warp_filter(sy + 0 * gamma);
    int16x8_t f1 = warp_filter(sy + 1 * gamma);
    int16x8_t f2 = warp_filter(sy + 2 * gamma);
    int16x8_t f3 = warp_filter(sy + 3 * gamma);
    int16x8_t f4 = warp_filter(sy + 4 * gamma);
    int16x8_t f5 = warp_filter(sy + 5 * gamma);
    int16x8_t f6 = warp_filter(sy + 6 * gamma);
    int16x8_t f7 = warp_filter(sy + 7 * gamma);
    transpose_elems_inplace_s16_8x8(&f0, &f1, &f2, &f3, &f4, &f5, &f6, &f7);

    int32x4_t l = vmull_s16(vget_low_s16(f0), vget_low_s16(t[0]));
    int32x4_t h = vmull_high_s16(f0, t[0]);
    l           = vmlal_s16(l, vget_low_s16(f1), vget_low_s16(t[1]));
    h           = vmlal_high_s16(h, f1, t[1]);
    l           = vmlal_s16(l, vget_low_s16(f2), vget_low_s16(t[2]));
    h           = vmlal_high_s16(h, f2, t[2]);
    l           = vmlal_s16(l, vget_low_s16(f3), vget_low_s16(t[3]));
    h           = vmlal_high_s16(h, f3, t[3]);
    l           = vmlal_s16(l, vget_low_s16(f4), vget_low_s16(t[4]));
    h           = vmlal_high_s16(h, f4, t[4]);
    l           = vmlal_s16(l, vget_low_s16(f5), vget_low_s16(t[5]));
    h           = vmlal_high_s16(h, f5, t[5]);
    l           = vmlal_s16(l, vget_low_s16(f6), vget_low_s16(t[6]));
    h           = vmlal_high_s16(h, f6, t[6]);
    l           = vmlal_s16(l, vget_low_s16(f7), vget_low_s16(t[7]));
    h           = vmlal_high_s16(h, f7, t[7]);
    *lo         = l;
    *hi         = h;
}

// Vertical filter with gamma == 0: one filter for the whole row.
static AVM_FORCE_INLINE void vert_1f(const int16x8_t* t, int sy, int32x4_t* lo, int32x4_t* hi) {
    const int16x8_t f = warp_filter(sy);

    int32x4_t l = vmull_laneq_s16(vget_low_s16(t[0]), f, 0);
    int32x4_t h = vmull_laneq_s16(vget_high_s16(t[0]), f, 0);
    l           = vmlal_laneq_s16(l, vget_low_s16(t[1]), f, 1);
    h           = vmlal_laneq_s16(h, vget_high_s16(t[1]), f, 1);
    l           = vmlal_laneq_s16(l, vget_low_s16(t[2]), f, 2);
    h           = vmlal_laneq_s16(h, vget_high_s16(t[2]), f, 2);
    l           = vmlal_laneq_s16(l, vget_low_s16(t[3]), f, 3);
    h           = vmlal_laneq_s16(h, vget_high_s16(t[3]), f, 3);
    l           = vmlal_laneq_s16(l, vget_low_s16(t[4]), f, 4);
    h           = vmlal_laneq_s16(h, vget_high_s16(t[4]), f, 4);
    l           = vmlal_laneq_s16(l, vget_low_s16(t[5]), f, 5);
    h           = vmlal_laneq_s16(h, vget_high_s16(t[5]), f, 5);
    l           = vmlal_laneq_s16(l, vget_low_s16(t[6]), f, 6);
    h           = vmlal_laneq_s16(h, vget_high_s16(t[6]), f, 6);
    l           = vmlal_laneq_s16(l, vget_low_s16(t[7]), f, 7);
    h           = vmlal_laneq_s16(h, vget_high_s16(t[7]), f, 7);
    *lo         = l;
    *hi         = h;
}

static AVM_FORCE_INLINE void store_u16(uint16_t* dst, const uint16x8_t v, int w8) {
    if (w8) {
        vst1q_u16(dst, v);
    } else {
        vst1_u16(dst, vget_low_u16(v));
    }
}

// Rounds one row of vertical sums and writes it to pred or to the compound
// buffer, following the C reference's output stage.
static AVM_FORCE_INLINE void store_row(int32x4_t lo, int32x4_t hi, uint16_t* pred, CONV_BUF_TYPE* dst,
                                       const WarpOutParams* op, int w8) {
    lo = vrshlq_s32(vaddq_s32(lo, op->vert_offset), op->vert_shift);
    hi = vrshlq_s32(vaddq_s32(hi, op->vert_offset), op->vert_shift);
    if (!op->is_compound) {
        store_u16(pred, vminq_u16(vcombine_u16(vqmovun_s32(lo), vqmovun_s32(hi)), op->max_pixel), w8);
        return;
    }
    if (!op->do_average) {
        // Plain truncation to CONV_BUF_TYPE, as in the C reference.
        store_u16(dst, vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(lo)), vmovn_u32(vreinterpretq_u32_s32(hi))), w8);
        return;
    }
    const uint16x8_t d    = w8 ? vld1q_u16(dst) : vcombine_u16(vld1_u16(dst), vdup_n_u16(0));
    int32x4_t        d_lo = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(d)));
    int32x4_t        d_hi = vreinterpretq_s32_u32(vmovl_high_u16(d));
    if (op->use_wtd_comp_avg) {
        d_lo = vshrq_n_s32(vmlaq_n_s32(vmulq_n_s32(d_lo, op->fwd_offset), lo, op->bck_offset), DIST_PRECISION_BITS);
        d_hi = vshrq_n_s32(vmlaq_n_s32(vmulq_n_s32(d_hi, op->fwd_offset), hi, op->bck_offset), DIST_PRECISION_BITS);
    } else {
        d_lo = vhaddq_s32(d_lo, lo);
        d_hi = vhaddq_s32(d_hi, hi);
    }
    d_lo = vrshlq_s32(vaddq_s32(d_lo, op->avg_offset), op->avg_shift);
    d_hi = vrshlq_s32(vaddq_s32(d_hi, op->avg_offset), op->avg_shift);
    store_u16(pred, vminq_u16(vcombine_u16(vqmovun_s32(d_lo), vqmovun_s32(d_hi)), op->max_pixel), w8);
}

void av2_highbd_warp_affine_neon(const int32_t* mat, const uint16_t* ref, int width, int height, int stride,
                                 uint16_t* pred, int p_col, int p_row, int p_width, int p_height, int p_stride,
                                 int subsampling_x, int subsampling_y, int bd, ConvolveParams* conv_params,
                                 int16_t alpha, int16_t beta, int16_t gamma, int16_t delta) {
    if (((p_width | p_height) & 3) || width < 16) {
        av2_highbd_warp_affine_c(mat,
                                 ref,
                                 width,
                                 height,
                                 stride,
                                 pred,
                                 p_col,
                                 p_row,
                                 p_width,
                                 p_height,
                                 p_stride,
                                 subsampling_x,
                                 subsampling_y,
                                 bd,
                                 conv_params,
                                 alpha,
                                 beta,
                                 gamma,
                                 delta);
        return;
    }
    assert(IMPLIES(conv_params->is_compound, conv_params->dst != NULL));
    assert(bd + FILTER_BITS + 2 - conv_params->round_0 <= 16);

    const int round_0          = conv_params->round_0;
    const int round_1          = conv_params->round_1;
    const int reduce_bits_vert = conv_params->is_compound ? round_1 : 2 * FILTER_BITS - round_0;
    const int offset_bits      = bd + 2 * FILTER_BITS - round_0;

    WarpOutParams op;
    op.avg_offset = vdupq_n_s32(0);
    op.avg_shift  = vdupq_n_s32(0);
    if (conv_params->is_compound) {
        op.vert_offset = vdupq_n_s32(1 << offset_bits);
        if (conv_params->do_average) {
            op.avg_offset = vdupq_n_s32(-(1 << (offset_bits - round_1)) - (1 << (offset_bits - round_1 - 1)));
            op.avg_shift  = vdupq_n_s32(-(2 * FILTER_BITS - round_0 - round_1));
        }
    } else {
        // Here offset_bits == bd + reduce_bits_vert, so the C reference's
        // offset and its later (1 << (bd - 1)) + (1 << bd) subtraction fold into
        // one exact pre-shift term.
        op.vert_offset = vdupq_n_s32(-(1 << (bd - 1 + reduce_bits_vert)));
    }
    op.vert_shift       = vdupq_n_s32(-reduce_bits_vert);
    op.max_pixel        = vdupq_n_u16(bd == 10 ? 1023 : (bd == 12 ? 4095 : 255));
    op.is_compound      = conv_params->is_compound;
    op.do_average       = conv_params->do_average;
    op.use_wtd_comp_avg = is_uneven_wtd_comp_avg(conv_params);
    op.fwd_offset       = conv_params->fwd_offset;
    op.bck_offset       = conv_params->bck_offset;

    CONV_BUF_TYPE* const dst        = conv_params->dst;
    const int            dst_stride = conv_params->dst_stride;
    const int pos_offset = (1 << (WARPEDDIFF_PREC_BITS - 1)) + ((WARPEDPIXEL_PREC_SHIFTS * 3) << WARPEDDIFF_PREC_BITS);

    for (int i = 0; i < p_height; i += 8) {
        const int limit_h = AVMMIN(8, p_height - i);
        for (int j = 0; j < p_width; j += 8) {
            const int32_t src_x = (p_col + j + 4) << subsampling_x;
            const int32_t src_y = (p_row + i + 4) << subsampling_y;
            const int64_t dst_x = (int64_t)mat[2] * src_x + (int64_t)mat[3] * src_y + (int64_t)mat[0];
            const int64_t dst_y = (int64_t)mat[4] * src_x + (int64_t)mat[5] * src_y + (int64_t)mat[1];
            const int64_t x4    = dst_x >> subsampling_x;
            const int64_t y4    = dst_y >> subsampling_y;

            const int32_t ix4 = (int32_t)(x4 >> WARPEDMODEL_PREC_BITS);
            int32_t       sx4 = x4 & ((1 << WARPEDMODEL_PREC_BITS) - 1);
            const int32_t iy4 = (int32_t)(y4 >> WARPEDMODEL_PREC_BITS);
            int32_t       sy4 = y4 & ((1 << WARPEDMODEL_PREC_BITS) - 1);

            // The rounding and table offsets are multiples of
            // 1 << WARP_PARAM_REDUCE_BITS, so adding them before the mask is exact.
            sx4 += alpha * (-4) + beta * (-4) + pos_offset;
            sy4 += gamma * (-4) + delta * (-4) + pos_offset;
            sx4 &= ~((1 << WARP_PARAM_REDUCE_BITS) - 1);
            sy4 &= ~((1 << WARP_PARAM_REDUCE_BITS) - 1);

            int16x8_t tmp[15];
            warp_horizontal(ref, width, height, stride, ix4, iy4, sx4, alpha, beta, bd, round_0, tmp);

            const int      w8       = p_width - j >= 8;
            uint16_t*      pred_blk = pred + i * p_stride + j;
            CONV_BUF_TYPE* dst_blk  = op.is_compound ? dst + i * dst_stride + j : NULL;
            for (int k = 0; k < limit_h; ++k) {
                const int sy = sy4 + delta * k;
                int32x4_t lo, hi;
                if (gamma == 0) {
                    vert_1f(tmp + k, sy, &lo, &hi);
                } else {
                    vert_8f(tmp + k, sy, gamma, &lo, &hi);
                }
                store_row(lo, hi, pred_blk + k * p_stride, dst_blk ? dst_blk + k * dst_stride : NULL, &op, w8);
            }
        }
    }
}
