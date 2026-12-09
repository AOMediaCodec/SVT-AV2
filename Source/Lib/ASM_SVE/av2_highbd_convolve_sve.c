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
#include "highbd_convolve_sve.h"
#include "mem_neon.h"
#include "neon_sve_bridge.h"

static inline uint16x4_t convolve4_4_x(int16x8_t s0, int16x8_t filter, int64x2_t offset, uint16x8x2_t permute_tbl,
                                       uint16x4_t max) {
    int16x8_t permuted_samples0 = svt_tbl_s16(s0, permute_tbl.val[0]);
    int16x8_t permuted_samples1 = svt_tbl_s16(s0, permute_tbl.val[1]);

    int64x2_t sum01 = svt_svdot_lane_s16(offset, permuted_samples0, filter, 0);
    int64x2_t sum23 = svt_svdot_lane_s16(offset, permuted_samples1, filter, 0);

    int32x4_t  sum0123 = vcombine_s32(vmovn_s64(sum01), vmovn_s64(sum23));
    uint16x4_t res     = vqrshrun_n_s32(sum0123, FILTER_BITS);

    return vmin_u16(res, max);
}

static inline uint16x8_t convolve4_8_x(int16x8_t s0[4], int16x8_t filter, int64x2_t offset, uint16x8_t tbl,
                                       uint16x8_t max) {
    int64x2_t sum04 = svt_svdot_lane_s16(offset, s0[0], filter, 0);
    int64x2_t sum15 = svt_svdot_lane_s16(offset, s0[1], filter, 0);
    int64x2_t sum26 = svt_svdot_lane_s16(offset, s0[2], filter, 0);
    int64x2_t sum37 = svt_svdot_lane_s16(offset, s0[3], filter, 0);

    int32x4_t sum0415 = vcombine_s32(vmovn_s64(sum04), vmovn_s64(sum15));
    int32x4_t sum2637 = vcombine_s32(vmovn_s64(sum26), vmovn_s64(sum37));

    uint16x8_t res = vcombine_u16(vqrshrun_n_s32(sum0415, FILTER_BITS), vqrshrun_n_s32(sum2637, FILTER_BITS));
    res            = svt_tbl_u16(res, tbl);

    return vminq_u16(res, max);
}

static inline void highbd_convolve_x_sr_4tap_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                 int width, int height, const int16_t* x_filter_ptr, int bd) {
    // This shim allows us to do only one rounding shift instead of two.
    const int64x2_t offset = vdupq_n_s64(1 << (ROUND0_BITS - 1));

    const int16x4_t x_filter = vld1_s16(x_filter_ptr + 2);
    const int16x8_t filter   = vcombine_s16(x_filter, vdup_n_s16(0));

    if (width == 4) {
        const uint16x4_t max         = vdup_n_u16((1 << bd) - 1);
        uint16x8x2_t     permute_tbl = vld1q_u16_x2(svt_kHbdDotProdTbl);

        const int16_t* s = (const int16_t*)(src);

        do {
            int16x8_t s0, s1, s2, s3;
            load_s16_8x4(s, src_stride, &s0, &s1, &s2, &s3);

            uint16x4_t d0 = convolve4_4_x(s0, filter, offset, permute_tbl, max);
            uint16x4_t d1 = convolve4_4_x(s1, filter, offset, permute_tbl, max);
            uint16x4_t d2 = convolve4_4_x(s2, filter, offset, permute_tbl, max);
            uint16x4_t d3 = convolve4_4_x(s3, filter, offset, permute_tbl, max);

            store_u16_4x4(dst, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            dst += 4 * dst_stride;
            height -= 4;
        } while (height != 0);
    } else {
        const uint16x8_t max = vdupq_n_u16((1 << bd) - 1);
        uint16x8_t       idx = vld1q_u16(svt_kDeinterleaveTbl);

        do {
            const int16_t* s = (const int16_t*)(src);
            uint16_t*      d = dst;
            int            w = width;

            do {
                int16x8_t s0[4], s1[4], s2[4], s3[4];
                load_s16_8x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
                load_s16_8x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
                load_s16_8x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
                load_s16_8x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

                uint16x8_t d0 = convolve4_8_x(s0, filter, offset, idx, max);
                uint16x8_t d1 = convolve4_8_x(s1, filter, offset, idx, max);
                uint16x8_t d2 = convolve4_8_x(s2, filter, offset, idx, max);
                uint16x8_t d3 = convolve4_8_x(s3, filter, offset, idx, max);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s += 8;
                d += 8;
                w -= 8;
            } while (w != 0);
            src += 4 * src_stride;
            dst += 4 * dst_stride;
            height -= 4;
        } while (height != 0);
    }
}

void av2_highbd_convolve_x_sr_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                  const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                  ConvolveParams* conv_params, int bd) {
    assert(conv_params->round_0 == ROUND0_BITS);
    // The vector loops process four rows and either four or eight columns.
    if ((w != 4 && (w & 7) != 0) || (h & 3) != 0) {
        av2_highbd_convolve_x_sr_c(
            src, src_stride, dst, dst_stride, w, h, filter_params_x, subpel_x_qn, conv_params, bd);
        return;
    }

    const int x_filter_taps = av2_get_filter_tap(filter_params_x, subpel_x_qn);
    assert(w >= 8 || x_filter_taps <= 4);

    if (x_filter_taps > 4) {
        av2_highbd_convolve_x_sr_neon(
            src, src_stride, dst, dst_stride, w, h, filter_params_x, subpel_x_qn, conv_params, bd);
        return;
    }

    const int      horiz_offset = filter_params_x->taps / 2 - 1;
    const int16_t* x_filter_ptr = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);
    src -= horiz_offset;

    highbd_convolve_x_sr_4tap_sve(src + 2, src_stride, dst, dst_stride, w, h, x_filter_ptr, bd);
}
