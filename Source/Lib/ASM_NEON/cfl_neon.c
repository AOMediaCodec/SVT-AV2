/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */
// AV2 Chroma-from-Luma (CfL), NEON kernel: 4:2:0/4:2:2/4:4:4 luma subsampling + prediction.

#include <arm_neon.h>
#include <assert.h>

#include "config/av2_rtcd.h"

#include "avm_compat/av2/common/cfl.h"

// Store half of a vector.
static INLINE void vsth_u16(uint16_t* ptr, uint16x4_t val) {
    *((uint32_t*)ptr) = vreinterpret_u32_u16(val)[0];
}

#ifndef __aarch64__
uint16x8_t vpaddq_u16(uint16x8_t a, uint16x8_t b) {
    return vcombine_u16(vpadd_u16(vget_low_u16(a), vget_high_u16(a)), vpadd_u16(vget_low_u16(b), vget_high_u16(b)));
}
#endif

static void cfl_luma_subsampling_420_hbd_neon(const uint16_t* input, int input_stride, uint16_t* pred_buf_q3, int width,
                                              int height) {
    const uint16_t* end         = pred_buf_q3 + (height >> 1) * CFL_BUF_LINE;
    const int       luma_stride = input_stride << 1;
    do {
        if (width == 4) {
            const uint16x4_t top  = vld1_u16(input);
            const uint16x4_t bot  = vld1_u16(input + input_stride);
            const uint16x4_t sum  = vadd_u16(top, bot);
            const uint16x4_t hsum = vpadd_u16(sum, sum);
            vsth_u16(pred_buf_q3, vshl_n_u16(hsum, 1));
        } else if (width < 32) {
            const uint16x8_t top = vld1q_u16(input);
            const uint16x8_t bot = vld1q_u16(input + input_stride);
            const uint16x8_t sum = vaddq_u16(top, bot);
            if (width == 8) {
                const uint16x4_t hsum = vget_low_u16(vpaddq_u16(sum, sum));
                vst1_u16(pred_buf_q3, vshl_n_u16(hsum, 1));
            } else {
                const uint16x8_t top_1 = vld1q_u16(input + 8);
                const uint16x8_t bot_1 = vld1q_u16(input + 8 + input_stride);
                const uint16x8_t sum_1 = vaddq_u16(top_1, bot_1);
                const uint16x8_t hsum  = vpaddq_u16(sum, sum_1);
                vst1q_u16(pred_buf_q3, vshlq_n_u16(hsum, 1));
            }
        } else {
            const uint16x8x4_t top = vld4q_u16(input);
            const uint16x8x4_t bot = vld4q_u16(input + input_stride);
            // equivalent to a vpaddq_u16 (because vld4q interleaves)
            const uint16x8_t top_0 = vaddq_u16(top.val[0], top.val[1]);
            // equivalent to a vpaddq_u16 (because vld4q interleaves)
            const uint16x8_t bot_0 = vaddq_u16(bot.val[0], bot.val[1]);
            // equivalent to a vpaddq_u16 (because vld4q interleaves)
            const uint16x8_t top_1 = vaddq_u16(top.val[2], top.val[3]);
            // equivalent to a vpaddq_u16 (because vld4q interleaves)
            const uint16x8_t bot_1 = vaddq_u16(bot.val[2], bot.val[3]);
            uint16x8x2_t     sum;
            sum.val[0] = vshlq_n_u16(vaddq_u16(top_0, bot_0), 1);
            sum.val[1] = vshlq_n_u16(vaddq_u16(top_1, bot_1), 1);
            vst2q_u16(pred_buf_q3, sum);
        }
        input += luma_stride;
    } while ((pred_buf_q3 += CFL_BUF_LINE) < end);
}

static void cfl_luma_subsampling_422_hbd_neon(const uint16_t* input, int input_stride, uint16_t* pred_buf_q3, int width,
                                              int height) {
    const uint16_t* end = pred_buf_q3 + height * CFL_BUF_LINE;
    do {
        if (width == 4) {
            const uint16x4_t top  = vld1_u16(input);
            const uint16x4_t hsum = vpadd_u16(top, top);
            vsth_u16(pred_buf_q3, vshl_n_u16(hsum, 2));
        } else if (width == 8) {
            const uint16x4x2_t top = vld2_u16(input);
            // equivalent to a vpadd_u16 (because vld2 interleaves)
            const uint16x4_t hsum = vadd_u16(top.val[0], top.val[1]);
            vst1_u16(pred_buf_q3, vshl_n_u16(hsum, 2));
        } else if (width == 16) {
            const uint16x8x2_t top = vld2q_u16(input);
            // equivalent to a vpaddq_u16 (because vld2q interleaves)
            const uint16x8_t hsum = vaddq_u16(top.val[0], top.val[1]);
            vst1q_u16(pred_buf_q3, vshlq_n_u16(hsum, 2));
        } else {
            const uint16x8x4_t top = vld4q_u16(input);
            // equivalent to a vpaddq_u16 (because vld4q interleaves)
            const uint16x8_t hsum_0 = vaddq_u16(top.val[0], top.val[1]);
            // equivalent to a vpaddq_u16 (because vld4q interleaves)
            const uint16x8_t hsum_1 = vaddq_u16(top.val[2], top.val[3]);
            uint16x8x2_t     result = {{vshlq_n_u16(hsum_0, 2), vshlq_n_u16(hsum_1, 2)}};
            vst2q_u16(pred_buf_q3, result);
        }
        input += input_stride;
    } while ((pred_buf_q3 += CFL_BUF_LINE) < end);
}

static void cfl_luma_subsampling_444_hbd_neon(const uint16_t* input, int input_stride, uint16_t* pred_buf_q3, int width,
                                              int height) {
    const uint16_t* end = pred_buf_q3 + height * CFL_BUF_LINE;
    do {
        if (width == 4) {
            const uint16x4_t top = vld1_u16(input);
            vst1_u16(pred_buf_q3, vshl_n_u16(top, 3));
        } else if (width == 8) {
            const uint16x8_t top = vld1q_u16(input);
            vst1q_u16(pred_buf_q3, vshlq_n_u16(top, 3));
        } else if (width == 16) {
            uint16x8x2_t top = vld2q_u16(input);
            top.val[0]       = vshlq_n_u16(top.val[0], 3);
            top.val[1]       = vshlq_n_u16(top.val[1], 3);
            vst2q_u16(pred_buf_q3, top);
        } else {
            uint16x8x4_t top = vld4q_u16(input);
            top.val[0]       = vshlq_n_u16(top.val[0], 3);
            top.val[1]       = vshlq_n_u16(top.val[1], 3);
            top.val[2]       = vshlq_n_u16(top.val[2], 3);
            top.val[3]       = vshlq_n_u16(top.val[3], 3);
            vst4q_u16(pred_buf_q3, top);
        }
        input += input_stride;
    } while ((pred_buf_q3 += CFL_BUF_LINE) < end);
}

CFL_GET_SUBSAMPLE_FUNCTION_NEON(neon)

// Saturating negate 16-bit integers in a when the corresponding signed 16-bit
// integer in b is negative.
// Notes:
//   * Negating INT16_MIN results in INT16_MIN. However, this cannot occur in
//   practice, as scaled_luma is the multiplication of two absolute values.
//   * In the Intel equivalent, elements in a are zeroed out when the
//   corresponding elements in b are zero. Because vsign is used twice in a
//   row, with b in the first call becoming a in the second call, there's no
//   impact from not zeroing out.
static int16x4_t vsign_s16(int16x4_t a, int16x4_t b) {
    const int16x4_t mask = vshr_n_s16(b, 15);
    return veor_s16(vadd_s16(a, mask), mask);
}

// Saturating negate 16-bit integers in a when the corresponding signed 16-bit
// integer in b is negative.
// Notes:
//   * Negating INT16_MIN results in INT16_MIN. However, this cannot occur in
//   practice, as scaled_luma is the multiplication of two absolute values.
//   * In the Intel equivalent, elements in a are zeroed out when the
//   corresponding elements in b are zero. Because vsignq is used twice in a
//   row, with b in the first call becoming a in the second call, there's no
//   impact from not zeroing out.
static int16x8_t vsignq_s16(int16x8_t a, int16x8_t b) {
    const int16x8_t mask = vshrq_n_s16(b, 15);
    return veorq_s16(vaddq_s16(a, mask), mask);
}

static INLINE int16x4_t predict_w4(const int16_t* pred_buf_q3, int16x4_t alpha_sign, int abs_alpha_q12, int16x4_t dc) {
    const int16x4_t ac_q3       = vld1_s16(pred_buf_q3);
    const int16x4_t ac_sign     = veor_s16(alpha_sign, ac_q3);
    int16x4_t       scaled_luma = vqrdmulh_n_s16(vabs_s16(ac_q3), abs_alpha_q12);
    return vadd_s16(vsign_s16(scaled_luma, ac_sign), dc);
}

static INLINE int16x8_t predict_w8(const int16_t* pred_buf_q3, int16x8_t alpha_sign, int abs_alpha_q12, int16x8_t dc) {
    const int16x8_t ac_q3       = vld1q_s16(pred_buf_q3);
    const int16x8_t ac_sign     = veorq_s16(alpha_sign, ac_q3);
    int16x8_t       scaled_luma = vqrdmulhq_n_s16(vabsq_s16(ac_q3), abs_alpha_q12);
    return vaddq_s16(vsignq_s16(scaled_luma, ac_sign), dc);
}

static INLINE int16x8x2_t predict_w16(const int16_t* pred_buf_q3, int16x8_t alpha_sign, int abs_alpha_q12,
                                      int16x8x2_t dc) {
    // vld2q_s16 interleaves, which is not useful for prediction. vst1q_s16_x2
    // does not interleave, but is not currently available in the compilier used
    // by the AVM build system.
    const int16x8x2_t ac_q3         = vld2q_s16(pred_buf_q3);
    const int16x8_t   ac_sign_0     = veorq_s16(alpha_sign, ac_q3.val[0]);
    const int16x8_t   ac_sign_1     = veorq_s16(alpha_sign, ac_q3.val[1]);
    const int16x8_t   scaled_luma_0 = vqrdmulhq_n_s16(vabsq_s16(ac_q3.val[0]), abs_alpha_q12);
    const int16x8_t   scaled_luma_1 = vqrdmulhq_n_s16(vabsq_s16(ac_q3.val[1]), abs_alpha_q12);
    int16x8x2_t       result;
    result.val[0] = vaddq_s16(vsignq_s16(scaled_luma_0, ac_sign_0), dc.val[0]);
    result.val[1] = vaddq_s16(vsignq_s16(scaled_luma_1, ac_sign_1), dc.val[1]);
    return result;
}

static INLINE int16x8x4_t predict_w32(const int16_t* pred_buf_q3, int16x8_t alpha_sign, int abs_alpha_q12,
                                      int16x8x4_t dc) {
    // vld4q_s16 interleaves, which is not useful for prediction. vst1q_s16_x4
    // does not interleave, but is not currently available in the compilier used
    // by the AVM build system.
    const int16x8x4_t ac_q3         = vld4q_s16(pred_buf_q3);
    const int16x8_t   ac_sign_0     = veorq_s16(alpha_sign, ac_q3.val[0]);
    const int16x8_t   ac_sign_1     = veorq_s16(alpha_sign, ac_q3.val[1]);
    const int16x8_t   ac_sign_2     = veorq_s16(alpha_sign, ac_q3.val[2]);
    const int16x8_t   ac_sign_3     = veorq_s16(alpha_sign, ac_q3.val[3]);
    const int16x8_t   scaled_luma_0 = vqrdmulhq_n_s16(vabsq_s16(ac_q3.val[0]), abs_alpha_q12);
    const int16x8_t   scaled_luma_1 = vqrdmulhq_n_s16(vabsq_s16(ac_q3.val[1]), abs_alpha_q12);
    const int16x8_t   scaled_luma_2 = vqrdmulhq_n_s16(vabsq_s16(ac_q3.val[2]), abs_alpha_q12);
    const int16x8_t   scaled_luma_3 = vqrdmulhq_n_s16(vabsq_s16(ac_q3.val[3]), abs_alpha_q12);
    int16x8x4_t       result;
    result.val[0] = vaddq_s16(vsignq_s16(scaled_luma_0, ac_sign_0), dc.val[0]);
    result.val[1] = vaddq_s16(vsignq_s16(scaled_luma_1, ac_sign_1), dc.val[1]);
    result.val[2] = vaddq_s16(vsignq_s16(scaled_luma_2, ac_sign_2), dc.val[2]);
    result.val[3] = vaddq_s16(vsignq_s16(scaled_luma_3, ac_sign_3), dc.val[3]);
    return result;
}

static INLINE uint16x4_t clamp_s16(int16x4_t a, int16x4_t max) {
    return vreinterpret_u16_s16(vmax_s16(vmin_s16(a, max), vdup_n_s16(0)));
}

static INLINE uint16x8_t clampq_s16(int16x8_t a, int16x8_t max) {
    return vreinterpretq_u16_s16(vmaxq_s16(vminq_s16(a, max), vdupq_n_s16(0)));
}

static INLINE uint16x8x2_t clamp2q_s16(int16x8x2_t a, int16x8_t max) {
    uint16x8x2_t result;
    result.val[0] = vreinterpretq_u16_s16(vmaxq_s16(vminq_s16(a.val[0], max), vdupq_n_s16(0)));
    result.val[1] = vreinterpretq_u16_s16(vmaxq_s16(vminq_s16(a.val[1], max), vdupq_n_s16(0)));
    return result;
}

static INLINE uint16x8x4_t clamp4q_s16(int16x8x4_t a, int16x8_t max) {
    uint16x8x4_t result;
    result.val[0] = vreinterpretq_u16_s16(vmaxq_s16(vminq_s16(a.val[0], max), vdupq_n_s16(0)));
    result.val[1] = vreinterpretq_u16_s16(vmaxq_s16(vminq_s16(a.val[1], max), vdupq_n_s16(0)));
    result.val[2] = vreinterpretq_u16_s16(vmaxq_s16(vminq_s16(a.val[2], max), vdupq_n_s16(0)));
    result.val[3] = vreinterpretq_u16_s16(vmaxq_s16(vminq_s16(a.val[3], max), vdupq_n_s16(0)));
    return result;
}

static INLINE void av2_cfl_predict_hbd_neon(const int16_t* pred_buf_q3, uint16_t* dst, int dst_stride, int alpha_q3,
                                            int bd, int width, int height) {
    const int            max           = (1 << bd) - 1;
    const int16_t        abs_alpha_q12 = abs(alpha_q3) << (9 - CFL_ADD_BITS_ALPHA);
    const int16_t* const end           = pred_buf_q3 + height * CFL_BUF_LINE;
    // The scaled luma is added to every pixel of the existing prediction in
    // dst, which is not necessarily flat.
    if (width == 4) {
        const int16x4_t alpha_sign = vdup_n_s16(alpha_q3);
        const int16x4_t max_16x4   = vdup_n_s16(max);
        do {
            const int16x4_t dc          = vreinterpret_s16_u16(vld1_u16(dst));
            const int16x4_t scaled_luma = predict_w4(pred_buf_q3, alpha_sign, abs_alpha_q12, dc);
            vst1_u16(dst, clamp_s16(scaled_luma, max_16x4));
            dst += dst_stride;
        } while ((pred_buf_q3 += CFL_BUF_LINE) < end);
    } else {
        const int16x8_t alpha_sign = vdupq_n_s16(alpha_q3);
        const int16x8_t max_16x8   = vdupq_n_s16(max);
        do {
            if (width == 8) {
                const int16x8_t dc   = vreinterpretq_s16_u16(vld1q_u16(dst));
                const int16x8_t pred = predict_w8(pred_buf_q3, alpha_sign, abs_alpha_q12, dc);
                vst1q_u16(dst, clampq_s16(pred, max_16x8));
            } else if (width == 16) {
                // Same interleaving as the vld2q_s16 of the AC buffer.
                const uint16x8x2_t d    = vld2q_u16(dst);
                const int16x8x2_t  dc   = {{vreinterpretq_s16_u16(d.val[0]), vreinterpretq_s16_u16(d.val[1])}};
                const int16x8x2_t  pred = predict_w16(pred_buf_q3, alpha_sign, abs_alpha_q12, dc);
                vst2q_u16(dst, clamp2q_s16(pred, max_16x8));
            } else {
                // Same interleaving as the vld4q_s16 of the AC buffer.
                const uint16x8x4_t d    = vld4q_u16(dst);
                const int16x8x4_t  dc   = {{vreinterpretq_s16_u16(d.val[0]),
                                            vreinterpretq_s16_u16(d.val[1]),
                                            vreinterpretq_s16_u16(d.val[2]),
                                            vreinterpretq_s16_u16(d.val[3])}};
                const int16x8x4_t  pred = predict_w32(pred_buf_q3, alpha_sign, abs_alpha_q12, dc);
                vst4q_u16(dst, clamp4q_s16(pred, max_16x8));
            }
            dst += dst_stride;
        } while ((pred_buf_q3 += CFL_BUF_LINE) < end);
    }
}

CFL_PREDICT_FN(neon, hbd)
