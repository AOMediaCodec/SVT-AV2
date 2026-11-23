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
#include <assert.h>

#include "config/av2_rtcd.h"
#include "av2/common/reconinter.h"
#include "mem_neon.h"

#if OPFL_BICUBIC_GRAD
// Overlapping 16-byte windows supply the boundary lookup indices:
// left edge -2/-1 at offsets 0/2, right edge +1/+2 at offsets 18/20.
static const uint8_t bicubic_grad_indices[36] = {
    // clang-format off
    0,  1,  0,  1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13,
    2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15, 14, 15, 14, 15,
    // clang-format on
};

typedef struct {
    uint8x16_t prev2;
    uint8x16_t prev1;
    uint8x16_t next1;
    uint8x16_t next2;
    int16x8_t  coeff1;
    int16x8_t  coeff2;
} BicubicGradParams;

static inline int16x8_t bicubic_grad_round_clamp(int32x4_t lo, int32x4_t hi, const int16x8_t grad_min,
                                                 const int16x8_t grad_max) {
    // Add the sign bit, so the rounding will be "away from zero" at the end.
    lo = vsraq_n_s32(lo, lo, 31);
    hi = vsraq_n_s32(hi, hi, 31);
    // Entry point checks bicubic_bits == 7.
    const int16x8_t grad = vcombine_s16(vrshrn_n_s32(lo, 7), vrshrn_n_s32(hi, 7));
    return vmaxq_s16(grad_min, vminq_s16(grad, grad_max));
}

static inline int16x8_t bicubic_grad_horizontal_8(const int16x8_t src, const BicubicGradParams params,
                                                  const int16x8_t grad_min, const int16x8_t grad_max) {
    const uint8x16_t pixels = vreinterpretq_u8_s16(src);

    const int16x8_t prev2 = vreinterpretq_s16_u8(vqtbl1q_u8(pixels, params.prev2));
    const int16x8_t next2 = vreinterpretq_s16_u8(vqtbl1q_u8(pixels, params.next2));
    const int16x8_t diff2 = vsubq_s16(next2, prev2);
    int32x4_t       lo    = vmull_s16(vget_low_s16(diff2), vget_low_s16(params.coeff2));
    int32x4_t       hi    = vmull_s16(vget_high_s16(diff2), vget_high_s16(params.coeff2));

    const int16x8_t prev1 = vreinterpretq_s16_u8(vqtbl1q_u8(pixels, params.prev1));
    const int16x8_t next1 = vreinterpretq_s16_u8(vqtbl1q_u8(pixels, params.next1));
    const int16x8_t diff1 = vsubq_s16(next1, prev1);
    lo                    = vmlal_s16(lo, vget_low_s16(diff1), vget_low_s16(params.coeff1));
    hi                    = vmlal_s16(hi, vget_high_s16(diff1), vget_high_s16(params.coeff1));
    return bicubic_grad_round_clamp(lo, hi, grad_min, grad_max);
}

static AOM_FORCE_INLINE void bicubic_grad_horizontal_16(const int16_t* row_src, const int16x8x2_t src, int16_t* x_grad,
                                                        const BicubicGradParams params_lo,
                                                        const BicubicGradParams params_hi, const int16x8_t grad_min,
                                                        const int16x8_t grad_max) {
    const uint8x16x2_t pixels = {{vreinterpretq_u8_s16(src.val[0]), vreinterpretq_u8_s16(src.val[1])}};

    const int16x8_t prev2_lo = vreinterpretq_s16_u8(vqtbl1q_u8(pixels.val[0], params_lo.prev2));
    const int16x8_t next2_lo = vld1q_s16(row_src + 2);
    const int16x8_t prev2_hi = vld1q_s16(row_src + 6);
    const int16x8_t next2_hi = vreinterpretq_s16_u8(vqtbl1q_u8(pixels.val[1], params_hi.next2));
    const int16x8_t diff2_lo = vsubq_s16(next2_lo, prev2_lo);
    const int16x8_t diff2_hi = vsubq_s16(next2_hi, prev2_hi);
    int32x4_t       sum0     = vmull_s16(vget_low_s16(diff2_lo), vget_low_s16(params_lo.coeff2));
    int32x4_t       sum1     = vmull_s16(vget_high_s16(diff2_lo), vget_high_s16(params_lo.coeff2));
    int32x4_t       sum2     = vmull_s16(vget_low_s16(diff2_hi), vget_low_s16(params_hi.coeff2));
    int32x4_t       sum3     = vmull_s16(vget_high_s16(diff2_hi), vget_high_s16(params_hi.coeff2));

    const int16x8_t prev1_lo = vreinterpretq_s16_u8(vqtbl1q_u8(pixels.val[0], params_lo.prev1));
    const int16x8_t next1_lo = vld1q_s16(row_src + 1);
    const int16x8_t prev1_hi = vld1q_s16(row_src + 7);
    const int16x8_t next1_hi = vreinterpretq_s16_u8(vqtbl1q_u8(pixels.val[1], params_hi.next1));
    const int16x8_t diff1_lo = vsubq_s16(next1_lo, prev1_lo);
    const int16x8_t diff1_hi = vsubq_s16(next1_hi, prev1_hi);
    sum0                     = vmlal_s16(sum0, vget_low_s16(diff1_lo), vget_low_s16(params_lo.coeff1));
    sum1                     = vmlal_s16(sum1, vget_high_s16(diff1_lo), vget_high_s16(params_lo.coeff1));
    sum2                     = vmlal_s16(sum2, vget_low_s16(diff1_hi), vget_low_s16(params_hi.coeff1));
    sum3                     = vmlal_s16(sum3, vget_high_s16(diff1_hi), vget_high_s16(params_hi.coeff1));

    int16x8_t grad_lo = bicubic_grad_round_clamp(sum0, sum1, grad_min, grad_max);
    int16x8_t grad_hi = bicubic_grad_round_clamp(sum2, sum3, grad_min, grad_max);
    store_s16_8x2(x_grad, 8, grad_lo, grad_hi);
}

static inline int16x8_t bicubic_grad_vertical_8(const int16x8_t prev2, const int16x8_t prev1, const int16x8_t next1,
                                                const int16x8_t next2, const int16_t coeff1, const int16_t coeff2,
                                                const int16x8_t grad_min, const int16x8_t grad_max) {
    const int16x8_t diff2 = vsubq_s16(next2, prev2);
    const int16x8_t diff1 = vsubq_s16(next1, prev1);
    int32x4_t       lo    = vmull_n_s16(vget_low_s16(diff2), coeff2);
    int32x4_t       hi    = vmull_n_s16(vget_high_s16(diff2), coeff2);
    lo                    = vmlal_n_s16(lo, vget_low_s16(diff1), coeff1);
    hi                    = vmlal_n_s16(hi, vget_high_s16(diff1), coeff1);
    return bicubic_grad_round_clamp(lo, hi, grad_min, grad_max);
}

static AOM_FORCE_INLINE void bicubic_grad_row_8(const int16x8_t prev2, const int16x8_t prev1, const int16x8_t src,
                                                const int16x8_t next1, const int16x8_t next2, int16_t* x_grad,
                                                int16_t* y_grad, const int16_t coeff1, const int16_t coeff2,
                                                const BicubicGradParams params, const int16x8_t grad_min,
                                                const int16x8_t grad_max) {
    int16x8_t gx = bicubic_grad_horizontal_8(src, params, grad_min, grad_max);
    vst1q_s16(x_grad, gx);
    int16x8_t gy = bicubic_grad_vertical_8(prev2, prev1, next1, next2, coeff1, coeff2, grad_min, grad_max);
    vst1q_s16(y_grad, gy);
}

static AOM_FORCE_INLINE void bicubic_grad_row_16(const int16_t* row_src, const int16x8x2_t prev2,
                                                 const int16x8x2_t prev1, const int16x8x2_t src,
                                                 const int16x8x2_t next1, const int16x8x2_t next2, int16_t* x_grad,
                                                 int16_t* y_grad, const int16_t coeff1, const int16_t coeff2,
                                                 const BicubicGradParams params_lo, const BicubicGradParams params_hi,
                                                 const int16x8_t grad_min, const int16x8_t grad_max) {
    bicubic_grad_horizontal_16(row_src, src, x_grad, params_lo, params_hi, grad_min, grad_max);
    int16x8_t grad_lo = bicubic_grad_vertical_8(
        prev2.val[0], prev1.val[0], next1.val[0], next2.val[0], coeff1, coeff2, grad_min, grad_max);
    int16x8_t grad_hi = bicubic_grad_vertical_8(
        prev2.val[1], prev1.val[1], next1.val[1], next2.val[1], coeff1, coeff2, grad_min, grad_max);
    store_s16_8x2(y_grad, 8, grad_lo, grad_hi);
}

static void bicubic_grad_interpolation_8(const int16_t* src, int16_t* x_grad, int16_t* y_grad, const int stride,
                                         const int bh) {
    // Optimized builds fold these const arrays into constant vector loads.
    const int16_t c1        = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][0][0];
    const int16_t c2        = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][1][0];
    const int16_t c1_bd     = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][0][1];
    const int16_t c2_bd     = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][1][1];
    const int16_t coeff1[8] = {c1_bd, c1, c1, c1, c1, c1, c1, c1_bd};
    const int16_t coeff2[8] = {c2_bd, c2, c2, c2, c2, c2, c2, c2_bd};

    const int16x8_t grad_min = vdupq_n_s16(-OPFL_GRAD_CLAMP_VAL);
    const int16x8_t grad_max = vdupq_n_s16(OPFL_GRAD_CLAMP_VAL);

    const BicubicGradParams params = {
        .prev2 = vld1q_u8(bicubic_grad_indices + 0),
        .prev1 = vld1q_u8(bicubic_grad_indices + 2),
        .next1 = vld1q_u8(bicubic_grad_indices + 18),
        .next2 = vld1q_u8(bicubic_grad_indices + 20),
        // Both ends of this vector are block boundaries.
        .coeff1 = vld1q_s16(coeff1),
        .coeff2 = vld1q_s16(coeff2),
    };

    int16x8_t s0, s1, s2, s3, s4, s5;
    load_s16_8x4(src, stride, &s0, &s1, &s2, &s3);
    // Replicate the first row for both negative offsets at row 0.
    bicubic_grad_row_8(s0, s0, s0, s1, s2, x_grad, y_grad, c1_bd, c2_bd, params, grad_min, grad_max);
    bicubic_grad_row_8(s0, s0, s1, s2, s3, x_grad + stride, y_grad + stride, c1, c2, params, grad_min, grad_max);
    x_grad += 2 * stride;
    y_grad += 2 * stride;

    // Two rows per iteration; src points two rows before the current row.
    for (int i = 2; i < bh - 2; i += 2) {
        load_s16_8x5(src, stride, &s0, &s1, &s2, &s3, &s4);
        bicubic_grad_row_8(s0, s1, s2, s3, s4, x_grad, y_grad, c1, c2, params, grad_min, grad_max);
        s5 = vld1q_s16(src + 5 * stride);
        bicubic_grad_row_8(s1, s2, s3, s4, s5, x_grad + stride, y_grad + stride, c1, c2, params, grad_min, grad_max);
        src += 2 * stride;
        x_grad += 2 * stride;
        y_grad += 2 * stride;
    }

    // The last two rows reuse the final loaded row for positive offsets.
    bicubic_grad_row_8(s2, s3, s4, s5, s5, x_grad, y_grad, c1, c2, params, grad_min, grad_max);
    bicubic_grad_row_8(s3, s4, s5, s5, s5, x_grad + stride, y_grad + stride, c1_bd, c2_bd, params, grad_min, grad_max);
}

static void bicubic_grad_interpolation_16(const int16_t* src, int16_t* x_grad, int16_t* y_grad, const int stride,
                                          const int bh) {
    // Optimized builds fold these const arrays into constant vector loads.
    const int16_t c1    = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][0][0];
    const int16_t c2    = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][1][0];
    const int16_t c1_bd = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][0][1];
    const int16_t c2_bd = (int16_t)coeffs_bicubic[SUBPEL_GRAD_DELTA_BITS][1][1];

    // Overlapping eight-lane loads place the boundary value at opposite ends.
    const int16_t   coeff1[9] = {c1_bd, c1, c1, c1, c1, c1, c1, c1, c1_bd};
    const int16_t   coeff2[9] = {c2_bd, c2, c2, c2, c2, c2, c2, c2, c2_bd};
    const int16x8_t grad_min  = vdupq_n_s16(-OPFL_GRAD_CLAMP_VAL);
    const int16x8_t grad_max  = vdupq_n_s16(OPFL_GRAD_CLAMP_VAL);

    const BicubicGradParams params_lo = {
        .prev2 = vld1q_u8(bicubic_grad_indices + 0),
        .prev1 = vld1q_u8(bicubic_grad_indices + 2),
        // Only the first lane is a block boundary.
        .coeff1 = vld1q_s16(coeff1),
        .coeff2 = vld1q_s16(coeff2),
    };

    const BicubicGradParams params_hi = {
        .next1 = vld1q_u8(bicubic_grad_indices + 18),
        .next2 = vld1q_u8(bicubic_grad_indices + 20),
        // Only the last lane is a block boundary.
        .coeff1 = vld1q_s16(coeff1 + 1),
        .coeff2 = vld1q_s16(coeff2 + 1),
    };

    int16x8x2_t s0 = vld1q_s16_x2(src + 0 * stride);
    int16x8x2_t s1 = vld1q_s16_x2(src + 1 * stride);
    int16x8x2_t s2 = vld1q_s16_x2(src + 2 * stride);
    bicubic_grad_row_16(
        src, s0, s0, s0, s1, s2, x_grad, y_grad, c1_bd, c2_bd, params_lo, params_hi, grad_min, grad_max);

    x_grad += stride;
    y_grad += stride;
    int16x8x2_t s3 = vld1q_s16_x2(src + 3 * stride);
    bicubic_grad_row_16(
        src + stride, s0, s0, s1, s2, s3, x_grad, y_grad, c1, c2, params_lo, params_hi, grad_min, grad_max);

    src += 2 * stride;
    x_grad += stride;
    y_grad += stride;

    int16x8x2_t s4, s5;

    // src and both destinations point to the current row; load two rows ahead.
    for (int i = 2; i < bh - 2; i += 2) {
        s0 = vld1q_s16_x2(src - 2 * stride);
        s1 = vld1q_s16_x2(src - 1 * stride);
        s2 = vld1q_s16_x2(src + 0 * stride);
        s3 = vld1q_s16_x2(src + 1 * stride);
        s4 = vld1q_s16_x2(src + 2 * stride);
        bicubic_grad_row_16(src, s0, s1, s2, s3, s4, x_grad, y_grad, c1, c2, params_lo, params_hi, grad_min, grad_max);

        src += stride;
        x_grad += stride;
        y_grad += stride;
        s5 = vld1q_s16_x2(src + 2 * stride);
        bicubic_grad_row_16(src, s1, s2, s3, s4, s5, x_grad, y_grad, c1, c2, params_lo, params_hi, grad_min, grad_max);

        src += stride;
        x_grad += stride;
        y_grad += stride;
    }

    bicubic_grad_row_16(src, s2, s3, s4, s5, s5, x_grad, y_grad, c1, c2, params_lo, params_hi, grad_min, grad_max);

    src += stride;
    x_grad += stride;
    y_grad += stride;
    bicubic_grad_row_16(
        src, s3, s4, s5, s5, s5, x_grad, y_grad, c1_bd, c2_bd, params_lo, params_hi, grad_min, grad_max);
}
#endif // OPFL_BICUBIC_GRAD

void av2_bicubic_grad_interpolation_highbd_neon(const int16_t* pred_src, int16_t* x_grad, int16_t* y_grad,
                                                const int stride, const int bw, const int bh) {
#if OPFL_BICUBIC_GRAD
    assert(SUBPEL_GRAD_DELTA_BITS == 2);
    assert(bicubic_bits == 7);
    assert(OPFL_GRAD_CLAMP_VAL <= INT16_MAX);
    assert((bw == 8 || bw == 16) && (bh == 8 || bh == 16));
    if (bw == 16) {
        bicubic_grad_interpolation_16(pred_src, x_grad, y_grad, stride, bh);
    } else {
        bicubic_grad_interpolation_8(pred_src, x_grad, y_grad, stride, bh);
    }
#else
    (void)pred_src;
    (void)x_grad;
    (void)y_grad;
    (void)stride;
    (void)bw;
    (void)bh;
#endif // OPFL_BICUBIC_GRAD
}
