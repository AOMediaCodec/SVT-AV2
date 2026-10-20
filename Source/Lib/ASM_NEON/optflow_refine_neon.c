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

// NEON optical-flow refinement helpers, same output as the C versions in
// reconinter.c.
#include <arm_neon.h>
#include <assert.h>
#include <stdlib.h>

#include "config/av2_rtcd.h"
#include "av2/common/reconinter.h"

// ROUND_POWER_OF_TWO_SIGNED(v, n) for n >= 1: rounding half away from zero is
// the rounding shift of v - 1 for negative v.
static AVM_FORCE_INLINE int16x8_t round_signed_s16(int16x8_t v, int16x8_t neg_n) {
    return vrshlq_s16(vsraq_n_s16(v, v, 15), neg_n);
}

static AVM_FORCE_INLINE void copy_pred_8(int16_t* dst1, int16_t* dst2, int16x8_t s1, int16x8_t s2, int d0, int d1,
                                         int16x8_t neg_n, const int centered, const int round, const int has_dst2) {
    const int16x8_t lim = vdupq_n_s16(OPFL_PRED_MAX);
    int16x8_t       t   = vmlsq_n_s16(vmulq_n_s16(s1, (int16_t)d0), s2, (int16_t)d1);
    if (centered) {
        t = vrshrq_n_s16(vsraq_n_s16(t, t, 15), 1);
    }
    if (round) {
        t = round_signed_s16(t, neg_n);
    }
    vst1q_s16(dst1, vmaxq_s16(vminq_s16(t, lim), vnegq_s16(lim)));
    if (has_dst2) {
        int16x8_t u = vsubq_s16(s1, s2);
        if (round) {
            u = round_signed_s16(u, neg_n);
        }
        vst1q_s16(dst2, vmaxq_s16(vminq_s16(u, lim), vnegq_s16(lim)));
    }
}

static AVM_FORCE_INLINE void copy_pred_block(const uint16_t* src1, const uint16_t* src2, int src_stride, int16_t* dst1,
                                             int16_t* dst2, int bw, int bh, int d0, int d1, int bd, const int centered,
                                             const int round, const int has_dst2) {
    const int16x8_t neg_n = vdupq_n_s16(-(bd - 8));
    if (bw == 4) {
        // Two rows per vector; the destination is packed with stride bw.
        for (int i = 0; i < bh; i += 2) {
            const uint16_t* p1 = src1 + i * src_stride;
            const uint16_t* p2 = src2 + i * src_stride;
            const int16x8_t s1 = vreinterpretq_s16_u16(vcombine_u16(vld1_u16(p1), vld1_u16(p1 + src_stride)));
            const int16x8_t s2 = vreinterpretq_s16_u16(vcombine_u16(vld1_u16(p2), vld1_u16(p2 + src_stride)));
            copy_pred_8(dst1 + i * 4, has_dst2 ? dst2 + i * 4 : NULL, s1, s2, d0, d1, neg_n, centered, round, has_dst2);
        }
        return;
    }
    for (int i = 0; i < bh; ++i) {
        for (int j = 0; j < bw; j += 8) {
            const uint16_t* p1 = src1 + i * src_stride + j;
            const uint16_t* p2 = src2 + i * src_stride + j;
            copy_pred_8(dst1 + i * bw + j,
                        has_dst2 ? dst2 + i * bw + j : NULL,
                        vreinterpretq_s16_u16(vld1q_u16(p1)),
                        vreinterpretq_s16_u16(vld1q_u16(p2)),
                        d0,
                        d1,
                        neg_n,
                        centered,
                        round,
                        has_dst2);
        }
    }
}

void av2_copy_pred_array_highbd_neon(const uint16_t* src1, const uint16_t* src2, int src_stride, int16_t* dst1,
                                     int16_t* dst2, int bw, int bh, int d0, int d1, int bd, int centered) {
    // The products are computed in 16 bits.
    const int bound = (abs(d0) + abs(d1)) * ((1 << bd) - 1);
    if (bd < 8 || bound > INT16_MAX - 1 || (bw != 4 && (bw & 7)) || (bw == 4 && (bh & 1))) {
        av2_copy_pred_array_highbd_c(src1, src2, src_stride, dst1, dst2, bw, bh, d0, d1, bd, centered);
        return;
    }
    const int round = bd > 8;
#define COPY_PRED(c, r, d) copy_pred_block(src1, src2, src_stride, dst1, dst2, bw, bh, d0, d1, bd, c, r, d)
    if (dst2) {
        if (centered) {
            round ? COPY_PRED(1, 1, 1) : COPY_PRED(1, 0, 1);
        } else {
            round ? COPY_PRED(0, 1, 1) : COPY_PRED(0, 0, 1);
        }
    } else {
        if (centered) {
            round ? COPY_PRED(1, 1, 0) : COPY_PRED(1, 0, 0);
        } else {
            round ? COPY_PRED(0, 1, 0) : COPY_PRED(0, 0, 0);
        }
    }
#undef COPY_PRED
}

#if OPFL_BICUBIC_GRAD
// clamp(ROUND_POWER_OF_TWO_SIGNED(c0 * d1 + c1 * d2, bicubic_bits)) for 8
// values; c0 and c1 are per lane. The input is the clamped output of
// av2_copy_pred_array_highbd(), so the differences d1, d2 fit in 16 bits.
static AVM_FORCE_INLINE int16x8_t bicubic_grad(int16x8_t d1, int16x8_t d2, int16x8_t c0, int16x8_t c1) {
    int32x4_t lo = vmull_s16(vget_low_s16(d1), vget_low_s16(c0));
    int32x4_t hi = vmull_high_s16(d1, c0);
    lo           = vmlal_s16(lo, vget_low_s16(d2), vget_low_s16(c1));
    hi           = vmlal_high_s16(hi, d2, c1);
    lo           = vsraq_n_s32(lo, lo, 31);
    hi           = vsraq_n_s32(hi, hi, 31);
    assert(bicubic_bits == 7);
    const int16x8_t g   = vqrshrn_high_n_s32(vqrshrn_n_s32(lo, 7), hi, 7);
    const int16x8_t lim = vdupq_n_s16(OPFL_GRAD_CLAMP_VAL);
    return vmaxq_s16(vminq_s16(g, lim), vnegq_s16(lim));
}

void av2_bicubic_grad_interpolation_highbd_neon(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                                const int stride, const int bw, const int bh) {
    if (bw < 8 || (bw & 7) || bh < 1) {
        av2_bicubic_grad_interpolation_highbd_c(pred_src, x_grad, y_grad, stride, bw, bh);
        return;
    }
    const int16_t c0_in = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][0][0];
    const int16_t c1_in = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][1][0];
    const int16_t c0_bd = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][0][1];
    const int16_t c1_bd = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][1][1];
    // Horizontal coefficients: boundary values in the first and last column.
    const int16x8_t c0      = vdupq_n_s16(c0_in);
    const int16x8_t c1      = vdupq_n_s16(c1_in);
    const int16x8_t c0_l    = vsetq_lane_s16(c0_bd, c0, 0);
    const int16x8_t c1_l    = vsetq_lane_s16(c1_bd, c1, 0);
    const int16x8_t c0_r    = vsetq_lane_s16(c0_bd, c0, 7);
    const int16x8_t c1_r    = vsetq_lane_s16(c1_bd, c1, 7);
    const int16x8_t c0_lr   = vsetq_lane_s16(c0_bd, c0_l, 7);
    const int16x8_t c1_lr   = vsetq_lane_s16(c1_bd, c1_l, 7);
    const int16x8_t c0_v[2] = {c0, vdupq_n_s16(c0_bd)};
    const int16x8_t c1_v[2] = {c1, vdupq_n_s16(c1_bd)};

    for (int i = 0; i < bh; ++i) {
        const int16_t* row   = pred_src + i * stride;
        const int16_t* prev  = pred_src + AVMMAX(i - 1, 0) * stride;
        const int16_t* prev2 = pred_src + AVMMAX(i - 2, 0) * stride;
        const int16_t* next  = pred_src + AVMMIN(i + 1, bh - 1) * stride;
        const int16_t* next2 = pred_src + AVMMIN(i + 2, bh - 1) * stride;
        const int      y_bd  = i == 0 || i == bh - 1;
        int16x8_t      cur   = vld1q_s16(row);
        // Columns before the block repeat column 0.
        int16x8_t left = vdupq_laneq_s16(cur, 0);
        for (int j = 0; j < bw; j += 8) {
            const int last = j + 8 == bw;
            // Columns after the block repeat column bw - 1.
            const int16x8_t right = last ? vdupq_laneq_s16(cur, 7) : vld1q_s16(row + j + 8);
            const int16x8_t n1    = vextq_s16(cur, right, 1);
            const int16x8_t n2    = vextq_s16(cur, right, 2);
            const int16x8_t p1    = vextq_s16(left, cur, 7);
            const int16x8_t p2    = vextq_s16(left, cur, 6);
            int16x8_t       cx0, cx1;
            if (j == 0) {
                cx0 = last ? c0_lr : c0_l;
                cx1 = last ? c1_lr : c1_l;
            } else {
                cx0 = last ? c0_r : c0;
                cx1 = last ? c1_r : c1;
            }
            vst1q_s16(x_grad + i * stride + j, bicubic_grad(vsubq_s16(n1, p1), vsubq_s16(n2, p2), cx0, cx1));

            const int16x8_t d1 = vsubq_s16(vld1q_s16(next + j), vld1q_s16(prev + j));
            const int16x8_t d2 = vsubq_s16(vld1q_s16(next2 + j), vld1q_s16(prev2 + j));
            vst1q_s16(y_grad + i * stride + j, bicubic_grad(d1, d2, c0_v[y_bd], c1_v[y_bd]));

            left = cur;
            cur  = right;
        }
    }
}
#else
void av2_bicubic_grad_interpolation_highbd_neon(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                                const int stride, const int bw, const int bh) {
    av2_bicubic_grad_interpolation_highbd_c(pred_src, x_grad, y_grad, stride, bw, bh);
}
#endif // OPFL_BICUBIC_GRAD
