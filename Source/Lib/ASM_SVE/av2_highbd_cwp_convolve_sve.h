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

#ifndef AVM_HIGHBD_CWP_CONVOLVE_SVE_H_
#define AVM_HIGHBD_CWP_CONVOLVE_SVE_H_

#include <arm_neon.h>

#include "av2/common/convolve2.h"
#include "definitions.h"
#include "neon_sve_bridge.h"

static inline void highbd_cwp_wtd_avg_sve(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr, int dst_stride,
                                          int w, int h, ConvolveParams* conv_params, const int bd) {
    const int offset_bits = bd + 2 * FILTER_BITS - ROUND0_BITS;
    const int offset = (1 << (offset_bits - COMPOUND_ROUND1_BITS)) + (1 << (offset_bits - COMPOUND_ROUND1_BITS - 1));

    CONV_BUF_TYPE*   ref_ptr    = conv_params->dst;
    const int        ref_stride = conv_params->dst_stride;
    const int32x4_t  offset_vec = vdupq_n_s32(-(offset << DIST_PRECISION_BITS));
    const uint16x8_t max        = vdupq_n_u16((1 << bd) - 1);
    const int32_t    fwd_offset = conv_params->fwd_offset;
    const int32_t    bck_offset = conv_params->bck_offset;

    if (w == 4) {
        do {
            const int32x4_t s0 = svt_load_s32_u16_4x1(src_ptr);
            const int32x4_t r0 = svt_load_s32_u16_4x1(ref_ptr);

            int32x4_t d0 = svt_mad_s32(offset_vec, r0, fwd_offset);
            d0           = vmlaq_n_s32(d0, s0, bck_offset);

            uint16x4_t d0_u16 = vqrshrun_n_s32(d0, ROUND_SHIFT + DIST_PRECISION_BITS);
            d0_u16            = vmin_u16(d0_u16, vget_low_u16(max));

            vst1_u16(dst_ptr, d0_u16);

            src_ptr += src_stride;
            dst_ptr += dst_stride;
            ref_ptr += ref_stride;
        } while (--h != 0);
    } else {
        do {
            int             width = w;
            const uint16_t* src   = src_ptr;
            const uint16_t* ref   = ref_ptr;
            uint16_t*       dst   = dst_ptr;
            do {
                const int32x4_t s0_lo = svt_load_s32_u16_4x1(src + 0);
                const int32x4_t s0_hi = svt_load_s32_u16_4x1(src + 4);
                const int32x4_t r0_lo = svt_load_s32_u16_4x1(ref + 0);
                const int32x4_t r0_hi = svt_load_s32_u16_4x1(ref + 4);

                int32x4_t d0 = svt_mad_s32(offset_vec, r0_lo, fwd_offset);
                d0           = vmlaq_n_s32(d0, s0_lo, bck_offset);

                int32x4_t d1 = svt_mad_s32(offset_vec, r0_hi, fwd_offset);
                d1           = vmlaq_n_s32(d1, s0_hi, bck_offset);

                uint16x8_t d01 = vcombine_u16(vqrshrun_n_s32(d0, ROUND_SHIFT + DIST_PRECISION_BITS),
                                              vqrshrun_n_s32(d1, ROUND_SHIFT + DIST_PRECISION_BITS));
                d01            = vminq_u16(d01, max);

                vst1q_u16(dst, d01);

                src += 8;
                ref += 8;
                dst += 8;
                width -= 8;
            } while (width != 0);

            src_ptr += src_stride;
            dst_ptr += dst_stride;
            ref_ptr += ref_stride;
        } while (--h != 0);
    }
}

static inline uint16x4_t highbd_convolve4_4_x(int16x8_t samples, int16x8_t filter, int64x2_t offset,
                                              uint16x8x2_t permute_tbl) {
    // Permute samples ready for dot product.
    // { 0,  1,  2,  3,  1,  2,  3,  4 }
    // { 2,  3,  4,  5,  3,  4,  5,  6 }
    const int16x8_t permuted_samples0 = svt_tbl_s16(samples, permute_tbl.val[0]);
    const int16x8_t permuted_samples1 = svt_tbl_s16(samples, permute_tbl.val[1]);

    const int64x2_t sum01   = svt_svdot_lane_s16(offset, permuted_samples0, filter, 0);
    const int64x2_t sum23   = svt_svdot_lane_s16(offset, permuted_samples1, filter, 0);
    const int32x4_t sum0123 = vcombine_s32(vmovn_s64(sum01), vmovn_s64(sum23));

    return vqrshrun_n_s32(sum0123, ROUND0_BITS);
}

static inline uint16x8_t highbd_convolve4_8_x(int16x8_t samples[4], int16x8_t filter, int64x2_t offset,
                                              uint16x8_t tbl) {
    const int64x2_t sum04 = svt_svdot_lane_s16(offset, samples[0], filter, 0);
    const int64x2_t sum15 = svt_svdot_lane_s16(offset, samples[1], filter, 0);
    const int64x2_t sum26 = svt_svdot_lane_s16(offset, samples[2], filter, 0);
    const int64x2_t sum37 = svt_svdot_lane_s16(offset, samples[3], filter, 0);

    const int32x4_t sum0415 = vcombine_s32(vmovn_s64(sum04), vmovn_s64(sum15));
    const int32x4_t sum2637 = vcombine_s32(vmovn_s64(sum26), vmovn_s64(sum37));

    uint16x8_t res = vcombine_u16(vqrshrun_n_s32(sum0415, ROUND0_BITS), vqrshrun_n_s32(sum2637, ROUND0_BITS));

    return svt_tbl_u16(res, tbl);
}

#endif // AVM_HIGHBD_CWP_CONVOLVE_SVE_H_
