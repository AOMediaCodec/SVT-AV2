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

#include "definitions.h"
#include "av2/common/convolve2.h"
#include "av2_highbd_cwp_convolve_neon.h"
#include "av2_highbd_cwp_convolve_sve.h"
#include "config/av2_rtcd.h"
#include "highbd_convolve_sve.h"
#include "mem_neon.h"
#include "neon_sve_bridge.h"

static inline void highbd_cwp_convolve_x_4tap_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride,
                                                  int width, int height, const int16_t* x_filter_ptr, const int bd) {
    const int64x2_t offset   = vdupq_n_s64((1 << (bd + FILTER_BITS)) + (1 << (bd + FILTER_BITS - 1)));
    const int16x4_t x_filter = vld1_s16(x_filter_ptr + 2);
    const int16x8_t filter   = vcombine_s16(x_filter, vdup_n_s16(0));

    if (width == 4) {
        const uint16x8x2_t permute_tbl = vld1q_u16_x2(svt_kHbdDotProdTbl);
        const int16_t*     s           = (const int16_t*)src;

        do {
            int16x8_t s0, s1, s2, s3;
            load_s16_8x4(s, src_stride, &s0, &s1, &s2, &s3);

            uint16x4_t d0 = highbd_convolve4_4_x(s0, filter, offset, permute_tbl);
            uint16x4_t d1 = highbd_convolve4_4_x(s1, filter, offset, permute_tbl);
            uint16x4_t d2 = highbd_convolve4_4_x(s2, filter, offset, permute_tbl);
            uint16x4_t d3 = highbd_convolve4_4_x(s3, filter, offset, permute_tbl);

            store_u16_4x4(dst, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            dst += 4 * dst_stride;
            height -= 4;
        } while (height != 0);
    } else {
        const uint16x8_t idx = vld1q_u16(svt_kDeinterleaveTbl);

        do {
            const int16_t* s = (const int16_t*)src;
            uint16_t*      d = dst;
            int            w = width;

            do {
                int16x8_t s0[4], s1[4], s2[4], s3[4];
                load_s16_8x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
                load_s16_8x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
                load_s16_8x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
                load_s16_8x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

                uint16x8_t d0 = highbd_convolve4_8_x(s0, filter, offset, idx);
                uint16x8_t d1 = highbd_convolve4_8_x(s1, filter, offset, idx);
                uint16x8_t d2 = highbd_convolve4_8_x(s2, filter, offset, idx);
                uint16x8_t d3 = highbd_convolve4_8_x(s3, filter, offset, idx);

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

void av2_highbd_cwp_convolve_x_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_x, const int subpel_x_qn,
                                   ConvolveParams* conv_params, int bd) {
    assert(filter_params_x->taps < 12 && "Filter tap count must be less than 12");
    assert((bd == 8 || bd == 10) && "Unsupported bit depth");

    if (h == 2 || w == 2) {
        av2_highbd_cwp_convolve_x_c(
            src, src_stride, dst, dst_stride, w, h, filter_params_x, subpel_x_qn, conv_params, bd);
        return;
    }

    DECLARE_ALIGNED(16, uint16_t, im_block[(MAX_SB_SIZE + MAX_FILTER_TAP) * MAX_SB_SIZE]);
    CONV_BUF_TYPE* dst16         = conv_params->dst;
    const int      x_filter_taps = av2_get_filter_tap(filter_params_x, subpel_x_qn);

    int       dst16_stride    = conv_params->dst_stride;
    const int im_stride       = MAX_SB_SIZE;
    const int horiz_offset    = filter_params_x->taps / 2 - 1;
    const int offset_convolve = (1 << (ROUND0_BITS - 1)) + (1 << (bd + FILTER_BITS)) + (1 << (bd + FILTER_BITS - 1));
    assert(FILTER_BITS == COMPOUND_ROUND1_BITS);

    const int16_t* x_filter_ptr = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);

    src -= horiz_offset;

    if (conv_params->do_average) {
        if (x_filter_taps <= 4) {
            highbd_cwp_convolve_x_4tap_sve(src + 2, src_stride, im_block, im_stride, w, h, x_filter_ptr, bd);
        } else if (x_filter_taps <= 6) {
            highbd_cwp_convolve_x_6tap_neon(
                src + 1, src_stride, im_block, im_stride, w, h, x_filter_ptr, offset_convolve);
        } else {
            highbd_cwp_convolve_x_8tap_neon(src, src_stride, im_block, im_stride, w, h, x_filter_ptr, offset_convolve);
        }

        if (is_uneven_wtd_comp_avg(conv_params)) {
            highbd_cwp_wtd_avg_sve(im_block, im_stride, dst, dst_stride, w, h, conv_params, bd);
        } else {
            highbd_cwp_avg_neon(im_block, im_stride, dst, dst_stride, w, h, conv_params, bd);
        }
    } else {
        if (x_filter_taps <= 4) {
            highbd_cwp_convolve_x_4tap_sve(src + 2, src_stride, dst16, dst16_stride, w, h, x_filter_ptr, bd);
        } else if (x_filter_taps <= 6) {
            highbd_cwp_convolve_x_6tap_neon(
                src + 1, src_stride, dst16, dst16_stride, w, h, x_filter_ptr, offset_convolve);
        } else {
            highbd_cwp_convolve_x_8tap_neon(src, src_stride, dst16, dst16_stride, w, h, x_filter_ptr, offset_convolve);
        }
    }
}

void av2_highbd_cwp_convolve_y_sve(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                   const InterpFilterParams* filter_params_y, const int subpel_y_qn,
                                   ConvolveParams* conv_params, int bd) {
    assert(filter_params_y->taps < 12 && "Filter tap count must be less than 12");
    assert((bd == 8 || bd == 10) && "Unsupported bit depth");

    if (h == 2 || w == 2) {
        av2_highbd_cwp_convolve_y_c(
            src, src_stride, dst, dst_stride, w, h, filter_params_y, subpel_y_qn, conv_params, bd);
        return;
    }

    DECLARE_ALIGNED(16, uint16_t, im_block[(MAX_SB_SIZE + MAX_FILTER_TAP) * MAX_SB_SIZE]);
    CONV_BUF_TYPE* dst16         = conv_params->dst;
    const int      dst16_stride  = conv_params->dst_stride;
    const int      y_filter_taps = av2_get_filter_tap(filter_params_y, subpel_y_qn);
    const int      vert_offset   = filter_params_y->taps / 2 - 1;
    const int offset_convolve    = (1 << (ROUND0_BITS - 1)) + (1 << (bd + FILTER_BITS)) + (1 << (bd + FILTER_BITS - 1));

    const int16_t* y_filter_ptr = av2_get_interp_filter_subpel_kernel(filter_params_y, subpel_y_qn & SUBPEL_MASK);

    src -= vert_offset * src_stride;

    uint16_t* const conv_dst    = conv_params->do_average ? im_block : dst16;
    const int       conv_stride = conv_params->do_average ? MAX_SB_SIZE : dst16_stride;

    if (y_filter_taps <= 4) {
        highbd_cwp_convolve_y_4tap_neon(
            src + 2 * src_stride, src_stride, conv_dst, conv_stride, w, h, y_filter_ptr, offset_convolve);
    } else if (y_filter_taps == 6) {
        highbd_cwp_convolve_y_6tap_neon(
            src + src_stride, src_stride, conv_dst, conv_stride, w, h, y_filter_ptr, offset_convolve);
    } else {
        highbd_cwp_convolve_y_8tap_neon(src, src_stride, conv_dst, conv_stride, w, h, y_filter_ptr, offset_convolve);
    }

    if (conv_params->do_average) {
        if (is_uneven_wtd_comp_avg(conv_params)) {
            highbd_cwp_wtd_avg_sve(im_block, MAX_SB_SIZE, dst, dst_stride, w, h, conv_params, bd);
        } else {
            highbd_cwp_avg_neon(im_block, MAX_SB_SIZE, dst, dst_stride, w, h, conv_params, bd);
        }
    }
}
