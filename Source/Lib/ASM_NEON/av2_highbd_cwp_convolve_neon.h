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

#ifndef AVM_HIGHBD_CWP_CONVOLVE_NEON_H_
#define AVM_HIGHBD_CWP_CONVOLVE_NEON_H_

#include <arm_neon.h>
#include <assert.h>

#include "av2/common/convolve2.h"
#include "definitions.h"
#include "mem_neon.h"

#define ROUND_SHIFT (2 * FILTER_BITS - ROUND0_BITS - COMPOUND_ROUND1_BITS)

static inline void highbd_cwp_avg_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr, int dst_stride,
                                       int w, int h, ConvolveParams* conv_params, const int bd) {
    const int offset_bits = bd + 2 * FILTER_BITS - ROUND0_BITS;
    // Fold the rounding constant into the offset to use a non-rounding shift.
    const int round_offset = (1 << (offset_bits - COMPOUND_ROUND1_BITS)) +
        (1 << (offset_bits - COMPOUND_ROUND1_BITS - 1)) - (1 << (ROUND_SHIFT - 1));

    CONV_BUF_TYPE*   ref_ptr          = conv_params->dst;
    const int        ref_stride       = conv_params->dst_stride;
    const uint16x8_t round_offset_vec = vdupq_n_u16((uint16_t)round_offset);
    const uint16x8_t max              = vdupq_n_u16((1 << bd) - 1);

    if (w == 4) {
        do {
            const uint16x4_t s0 = vld1_u16(src_ptr);
            const uint16x4_t r0 = vld1_u16(ref_ptr);

            uint16x4_t d0_u16 = vqsub_u16(vhadd_u16(s0, r0), vget_low_u16(round_offset_vec));
            d0_u16            = vshr_n_u16(d0_u16, ROUND_SHIFT);
            d0_u16            = vmin_u16(d0_u16, vget_low_u16(max));

            vst1_u16(dst_ptr, d0_u16);

            src_ptr += src_stride;
            ref_ptr += ref_stride;
            dst_ptr += dst_stride;
        } while (--h != 0);
    } else {
        do {
            int             width = w;
            const uint16_t* src   = src_ptr;
            const uint16_t* ref   = ref_ptr;
            uint16_t*       dst   = dst_ptr;
            do {
                const uint16x8_t s0 = vld1q_u16(src);
                const uint16x8_t r0 = vld1q_u16(ref);

                uint16x8_t d0 = vqsubq_u16(vhaddq_u16(s0, r0), round_offset_vec);
                d0            = vshrq_n_u16(d0, ROUND_SHIFT);
                d0            = vminq_u16(d0, max);

                vst1q_u16(dst, d0);

                src += 8;
                ref += 8;
                dst += 8;
                width -= 8;
            } while (width != 0);

            src_ptr += src_stride;
            ref_ptr += ref_stride;
            dst_ptr += dst_stride;
        } while (--h != 0);
    }
}

static inline uint16x4_t highbd_convolve4_4_2d_v(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                                 const int16x4_t s3, const int16x4_t filter, const int32x4_t offset) {
    int32x4_t sum = vmlal_lane_s16(offset, s0, filter, 0);
    sum           = vmlal_lane_s16(sum, s1, filter, 1);
    sum           = vmlal_lane_s16(sum, s2, filter, 2);
    sum           = vmlal_lane_s16(sum, s3, filter, 3);

    return vqrshrun_n_s32(sum, COMPOUND_ROUND1_BITS);
}

static inline uint16x8_t highbd_convolve4_8_2d_v(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                                 const int16x8_t s3, const int16x4_t filter, const int32x4_t offset) {
    int32x4_t sum0 = vmlal_lane_s16(offset, vget_low_s16(s0), filter, 0);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s1), filter, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s2), filter, 2);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s3), filter, 3);

    int32x4_t sum1 = vmlal_lane_s16(offset, vget_high_s16(s0), filter, 0);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s1), filter, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s2), filter, 2);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s3), filter, 3);

    return vcombine_u16(vqrshrun_n_s32(sum0, COMPOUND_ROUND1_BITS), vqrshrun_n_s32(sum1, COMPOUND_ROUND1_BITS));
}

static inline void highbd_cwp_convolve_2d_vert_4tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                         int dst_stride, int w, int h, const int16_t* y_filter_ptr,
                                                         const int offset) {
    const int16x4_t y_filter   = vld1_s16(y_filter_ptr + 2);
    const int32x4_t offset_vec = vdupq_n_s32(offset);

    if (w == 4) {
        const int16_t* s = (const int16_t*)src_ptr;
        uint16_t*      d = dst_ptr;

        int16x4_t s0, s1, s2;
        load_s16_4x3(s, src_stride, &s0, &s1, &s2);
        s += 3 * src_stride;

        do {
            int16x4_t s3, s4, s5, s6;
            load_s16_4x4(s, src_stride, &s3, &s4, &s5, &s6);

            uint16x4_t d0 = highbd_convolve4_4_2d_v(s0, s1, s2, s3, y_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve4_4_2d_v(s1, s2, s3, s4, y_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve4_4_2d_v(s2, s3, s4, s5, y_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve4_4_2d_v(s3, s4, s5, s6, y_filter, offset_vec);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s0 = s4;
            s1 = s5;
            s2 = s6;

            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h != 0);
    } else {
        do {
            int            height = h;
            const int16_t* s      = (const int16_t*)src_ptr;
            uint16_t*      d      = dst_ptr;

            int16x8_t s0, s1, s2;
            load_s16_8x3(s, src_stride, &s0, &s1, &s2);
            s += 3 * src_stride;

            do {
                int16x8_t s3, s4, s5, s6;
                load_s16_8x4(s, src_stride, &s3, &s4, &s5, &s6);

                uint16x8_t d0 = highbd_convolve4_8_2d_v(s0, s1, s2, s3, y_filter, offset_vec);
                uint16x8_t d1 = highbd_convolve4_8_2d_v(s1, s2, s3, s4, y_filter, offset_vec);
                uint16x8_t d2 = highbd_convolve4_8_2d_v(s2, s3, s4, s5, y_filter, offset_vec);
                uint16x8_t d3 = highbd_convolve4_8_2d_v(s3, s4, s5, s6, y_filter, offset_vec);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s0 = s4;
                s1 = s5;
                s2 = s6;

                s += 4 * src_stride;
                d += 4 * dst_stride;
                height -= 4;
            } while (height != 0);

            src_ptr += 8;
            dst_ptr += 8;
            w -= 8;
        } while (w != 0);
    }
}

static inline uint16x8_t highbd_convolve6_8_x(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                              const int16x8_t s3, const int16x8_t s4, const int16x8_t s5,
                                              const int16x8_t filter, const int32x4_t offset) {
    // Values at indices 0 and 7 of filter are zero.
    const int16x4_t filter_0_3 = vget_low_s16(filter);
    const int16x4_t filter_4_7 = vget_high_s16(filter);

    // Delay widening the products using filter[1], filter[2], filter[5], and filter[6], as their sum fits in 16
    // bits for bd <= 10.
    int16x8_t edge_sum = vmulq_lane_s16(s0, filter_0_3, 1);
    edge_sum           = vmlaq_lane_s16(edge_sum, s5, filter_4_7, 2);
    edge_sum           = vmlaq_lane_s16(edge_sum, s1, filter_0_3, 2);
    edge_sum           = vmlaq_lane_s16(edge_sum, s4, filter_4_7, 1);

    int32x4_t sum0 = vmlal_lane_s16(offset, vget_low_s16(s2), filter_0_3, 3);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s3), filter_4_7, 0);
    sum0           = vaddw_s16(sum0, vget_low_s16(edge_sum));

    int32x4_t sum1 = vmlal_lane_s16(offset, vget_high_s16(s2), filter_0_3, 3);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s3), filter_4_7, 0);
    sum1           = vaddw_high_s16(sum1, edge_sum);

    const uint16x4_t res0 = vreinterpret_u16_s16(vshrn_n_s32(sum0, ROUND0_BITS));
    const uint16x4_t res1 = vreinterpret_u16_s16(vshrn_n_s32(sum1, ROUND0_BITS));

    return vcombine_u16(res0, res1);
}

static inline uint16x8_t highbd_convolve8_8(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                            const int16x8_t s3, const int16x8_t s4, const int16x8_t s5,
                                            const int16x8_t s6, const int16x8_t s7, const int16x8_t half_filter,
                                            const int32x4_t half_offset) {
    const int16x4_t filter_0_3 = vget_low_s16(half_filter);
    const int16x4_t filter_4_7 = vget_high_s16(half_filter);

    // Delay widening the products using half_filter[0], half_filter[1], half_filter[2], half_filter[5],
    // half_filter[6], and half_filter[7], as their sum fits in 16 bits for bd <= 10.
    int16x8_t edge_sum = vmulq_lane_s16(s0, filter_0_3, 0);
    edge_sum           = vmlaq_lane_s16(edge_sum, s1, filter_0_3, 1);
    edge_sum           = vmlaq_lane_s16(edge_sum, s2, filter_0_3, 2);
    edge_sum           = vmlaq_lane_s16(edge_sum, s5, filter_4_7, 1);
    edge_sum           = vmlaq_lane_s16(edge_sum, s6, filter_4_7, 2);
    edge_sum           = vmlaq_lane_s16(edge_sum, s7, filter_4_7, 3);

    int32x4_t sum0 = vmlal_lane_s16(half_offset, vget_low_s16(s3), filter_0_3, 3);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s4), filter_4_7, 0);
    sum0           = vaddw_s16(sum0, vget_low_s16(edge_sum));

    int32x4_t sum1 = vmlal_lane_s16(half_offset, vget_high_s16(s3), filter_0_3, 3);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s4), filter_4_7, 0);
    sum1           = vaddw_high_s16(sum1, edge_sum);

    // We halved the convolution filter values so -1 from the right shift.
    const uint16x4_t res0 = vreinterpret_u16_s16(vshrn_n_s32(sum0, ROUND0_BITS - 1));
    const uint16x4_t res1 = vreinterpret_u16_s16(vshrn_n_s32(sum1, ROUND0_BITS - 1));

    return vcombine_u16(res0, res1);
}

static inline void highbd_cwp_convolve_x_6tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                   int dst_stride, int w, int h, const int16_t* x_filter_ptr,
                                                   const int offset) {
    const int32x4_t offset_vec = vdupq_n_s32(offset);
    const int16x8_t x_filter   = vld1q_s16(x_filter_ptr);

    do {
        int            width = w;
        const int16_t* s     = (const int16_t*)src_ptr;
        uint16_t*      d     = dst_ptr;

        do {
            int16x8_t s0[6], s1[6], s2[6], s3[6];
            load_s16_8x6(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5]);
            load_s16_8x6(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3], &s1[4], &s1[5]);
            load_s16_8x6(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3], &s2[4], &s2[5]);
            load_s16_8x6(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3], &s3[4], &s3[5]);

            uint16x8_t d0 = highbd_convolve6_8_x(s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], x_filter, offset_vec);
            uint16x8_t d1 = highbd_convolve6_8_x(s1[0], s1[1], s1[2], s1[3], s1[4], s1[5], x_filter, offset_vec);
            uint16x8_t d2 = highbd_convolve6_8_x(s2[0], s2[1], s2[2], s2[3], s2[4], s2[5], x_filter, offset_vec);
            uint16x8_t d3 = highbd_convolve6_8_x(s3[0], s3[1], s3[2], s3[3], s3[4], s3[5], x_filter, offset_vec);

            store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

            s += 8;
            d += 8;
            width -= 8;
        } while (width != 0);

        src_ptr += 4 * src_stride;
        dst_ptr += 4 * dst_stride;
        h -= 4;
    } while (h != 0);
}

static inline void highbd_cwp_convolve_x_8tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                   int dst_stride, int w, int h, const int16_t* x_filter_ptr,
                                                   const int offset) {
    // Filter values are even, so halve them to keep the 8-tap filter edge product sum in 16 bits.
    // Halve the offset to match halved filter values.
    const int16x8_t x_filter        = vld1q_s16(x_filter_ptr);
    const int16x8_t half_x_filter   = vshrq_n_s16(x_filter, 1);
    const int32x4_t half_offset_vec = vdupq_n_s32(offset >> 1);

    do {
        int            width = w;
        const int16_t* s     = (const int16_t*)src_ptr;
        uint16_t*      d     = dst_ptr;

        do {
            int16x8_t s0[8], s1[8], s2[8], s3[8];
            load_s16_8x8(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);
            load_s16_8x8(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3], &s1[4], &s1[5], &s1[6], &s1[7]);
            load_s16_8x8(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3], &s2[4], &s2[5], &s2[6], &s2[7]);
            load_s16_8x8(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3], &s3[4], &s3[5], &s3[6], &s3[7]);

            uint16x8_t d0 = highbd_convolve8_8(
                s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], s0[6], s0[7], half_x_filter, half_offset_vec);
            uint16x8_t d1 = highbd_convolve8_8(
                s1[0], s1[1], s1[2], s1[3], s1[4], s1[5], s1[6], s1[7], half_x_filter, half_offset_vec);
            uint16x8_t d2 = highbd_convolve8_8(
                s2[0], s2[1], s2[2], s2[3], s2[4], s2[5], s2[6], s2[7], half_x_filter, half_offset_vec);
            uint16x8_t d3 = highbd_convolve8_8(
                s3[0], s3[1], s3[2], s3[3], s3[4], s3[5], s3[6], s3[7], half_x_filter, half_offset_vec);

            store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

            s += 8;
            d += 8;
            width -= 8;
        } while (width != 0);

        src_ptr += 4 * src_stride;
        dst_ptr += 4 * dst_stride;
        h -= 4;
    } while (h != 0);
}

static inline void highbd_cwp_convolve_2d_horiz_6tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                          int dst_stride, int w, int h, const int16_t* x_filter_ptr,
                                                          const int offset) {
    // The smallest block height is 4, and the horizontal convolution needs to
    // process (clamped_y_taps - 1) extra rows for the vertical convolution.
    assert(h >= 7);
    const int32x4_t offset_vec = vdupq_n_s32(offset);

    const int16x8_t x_filter = vld1q_s16(x_filter_ptr);

    int height = h;
    do {
        int            width = w;
        const int16_t* s     = (const int16_t*)src_ptr;
        uint16_t*      d     = dst_ptr;

        do {
            int16x8_t s0[6], s1[6], s2[6], s3[6];
            load_s16_8x6(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5]);
            load_s16_8x6(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3], &s1[4], &s1[5]);
            load_s16_8x6(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3], &s2[4], &s2[5]);
            load_s16_8x6(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3], &s3[4], &s3[5]);

            uint16x8_t d0 = highbd_convolve6_8_x(s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], x_filter, offset_vec);
            uint16x8_t d1 = highbd_convolve6_8_x(s1[0], s1[1], s1[2], s1[3], s1[4], s1[5], x_filter, offset_vec);
            uint16x8_t d2 = highbd_convolve6_8_x(s2[0], s2[1], s2[2], s2[3], s2[4], s2[5], x_filter, offset_vec);
            uint16x8_t d3 = highbd_convolve6_8_x(s3[0], s3[1], s3[2], s3[3], s3[4], s3[5], x_filter, offset_vec);

            store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

            s += 8;
            d += 8;
            width -= 8;
        } while (width != 0);

        src_ptr += 4 * src_stride;
        dst_ptr += 4 * dst_stride;
        height -= 4;
    } while (height > 4);

    do {
        int            width = w;
        const int16_t* s     = (const int16_t*)src_ptr;
        uint16_t*      d     = dst_ptr;

        do {
            int16x8_t s0[6];
            load_s16_8x6(s, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5]);

            uint16x8_t d0 = highbd_convolve6_8_x(s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], x_filter, offset_vec);

            vst1q_u16(d, d0);

            s += 8;
            d += 8;
            width -= 8;
        } while (width != 0);

        src_ptr += src_stride;
        dst_ptr += dst_stride;
    } while (--height != 0);
}

static inline void highbd_cwp_convolve_2d_horiz_8tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                          int dst_stride, int w, int h, const int16_t* x_filter_ptr,
                                                          const int offset) {
    // The smallest block height is 4, and the horizontal convolution needs to
    // process (clamped_y_taps - 1) extra rows for the vertical convolution.
    assert(h >= 7);

    // Filter values are even, so halve them to keep the 8-tap filter edge product sum in 16 bits.
    // Halve the offset to match halved filter values.
    const int16x8_t x_filter        = vld1q_s16(x_filter_ptr);
    const int16x8_t half_x_filter   = vshrq_n_s16(x_filter, 1);
    const int32x4_t half_offset_vec = vdupq_n_s32(offset >> 1);
    int             height          = h;

    do {
        int            width = w;
        const int16_t* s     = (const int16_t*)src_ptr;
        uint16_t*      d     = dst_ptr;

        do {
            int16x8_t s0[8], s1[8], s2[8], s3[8];
            load_s16_8x8(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);
            load_s16_8x8(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3], &s1[4], &s1[5], &s1[6], &s1[7]);
            load_s16_8x8(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3], &s2[4], &s2[5], &s2[6], &s2[7]);
            load_s16_8x8(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3], &s3[4], &s3[5], &s3[6], &s3[7]);

            uint16x8_t d0 = highbd_convolve8_8(
                s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], s0[6], s0[7], half_x_filter, half_offset_vec);
            uint16x8_t d1 = highbd_convolve8_8(
                s1[0], s1[1], s1[2], s1[3], s1[4], s1[5], s1[6], s1[7], half_x_filter, half_offset_vec);
            uint16x8_t d2 = highbd_convolve8_8(
                s2[0], s2[1], s2[2], s2[3], s2[4], s2[5], s2[6], s2[7], half_x_filter, half_offset_vec);
            uint16x8_t d3 = highbd_convolve8_8(
                s3[0], s3[1], s3[2], s3[3], s3[4], s3[5], s3[6], s3[7], half_x_filter, half_offset_vec);

            store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

            s += 8;
            d += 8;
            width -= 8;
        } while (width != 0);

        src_ptr += 4 * src_stride;
        dst_ptr += 4 * dst_stride;
        height -= 4;
    } while (height > 4);

    do {
        int            width = w;
        const int16_t* s     = (const int16_t*)src_ptr;
        uint16_t*      d     = dst_ptr;

        do {
            int16x8_t s0[8];
            load_s16_8x8(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);

            uint16x8_t d0 = highbd_convolve8_8(
                s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], s0[6], s0[7], half_x_filter, half_offset_vec);

            vst1q_u16(d, d0);

            s += 8;
            d += 8;
            width -= 8;
        } while (width != 0);

        src_ptr += src_stride;
        dst_ptr += dst_stride;
    } while (--height != 0);
}

static inline uint16x4_t highbd_convolve4_4(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                            const int16x4_t s3, const int16x4_t filter, const int32x4_t offset) {
    int32x4_t sum = vmlal_lane_s16(offset, s0, filter, 0);
    sum           = vmlal_lane_s16(sum, s1, filter, 1);
    sum           = vmlal_lane_s16(sum, s2, filter, 2);
    sum           = vmlal_lane_s16(sum, s3, filter, 3);

    return vreinterpret_u16_s16(vshrn_n_s32(sum, ROUND0_BITS));
}

static inline uint16x4_t highbd_convolve6_4_y(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                              const int16x4_t s3, const int16x4_t s4, const int16x4_t s5,
                                              const int16x8_t filter, const int32x4_t offset) {
    // Values at indices 0 and 7 of filter are zero.
    const int16x4_t filter_0_3 = vget_low_s16(filter);
    const int16x4_t filter_4_7 = vget_high_s16(filter);

    // Delay widening the products using filter[1], filter[2], filter[5], and filter[6], as their sum fits in 16
    // bits for bd <= 10.
    int16x4_t edge_sum = vmul_lane_s16(s0, filter_0_3, 1);
    edge_sum           = vmla_lane_s16(edge_sum, s5, filter_4_7, 2);
    edge_sum           = vmla_lane_s16(edge_sum, s1, filter_0_3, 2);
    edge_sum           = vmla_lane_s16(edge_sum, s4, filter_4_7, 1);

    int32x4_t sum = vmlal_lane_s16(offset, s2, filter_0_3, 3);
    sum           = vmlal_lane_s16(sum, s3, filter_4_7, 0);
    sum           = vaddw_s16(sum, edge_sum);

    return vqshrun_n_s32(sum, ROUND0_BITS);
}

static inline uint16x8_t highbd_convolve6_8_y(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                              const int16x8_t s3, const int16x8_t s4, const int16x8_t s5,
                                              const int16x8_t filter, const int32x4_t offset) {
    // Values at indices 0 and 7 of filter are zero.
    const int16x4_t filter_0_3 = vget_low_s16(filter);
    const int16x4_t filter_4_7 = vget_high_s16(filter);

    // Delay widening the products using filter[1], filter[2], filter[5], and filter[6], as their sum fits in 16
    // bits for bd <= 10.
    int16x8_t edge_sum = vmulq_lane_s16(s0, filter_0_3, 1);
    edge_sum           = vmlaq_lane_s16(edge_sum, s5, filter_4_7, 2);
    edge_sum           = vmlaq_lane_s16(edge_sum, s1, filter_0_3, 2);
    edge_sum           = vmlaq_lane_s16(edge_sum, s4, filter_4_7, 1);

    int32x4_t sum0 = vmlal_lane_s16(offset, vget_low_s16(s2), filter_0_3, 3);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s3), filter_4_7, 0);
    sum0           = vaddw_s16(sum0, vget_low_s16(edge_sum));

    int32x4_t sum1 = vmlal_lane_s16(offset, vget_high_s16(s2), filter_0_3, 3);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s3), filter_4_7, 0);
    sum1           = vaddw_high_s16(sum1, edge_sum);

    return vcombine_u16(vqshrun_n_s32(sum0, ROUND0_BITS), vqshrun_n_s32(sum1, ROUND0_BITS));
}

static inline void highbd_cwp_convolve_y_6tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                   int dst_stride, int w, int h, const int16_t* y_filter_ptr,
                                                   const int offset) {
    const int16x8_t y_filter   = vld1q_s16(y_filter_ptr);
    const int32x4_t offset_vec = vdupq_n_s32(offset);

    if (w == 4) {
        const int16_t* s = (const int16_t*)src_ptr;
        uint16_t*      d = dst_ptr;

        int16x4_t s0, s1, s2, s3, s4;
        load_s16_4x5(s, src_stride, &s0, &s1, &s2, &s3, &s4);
        s += 5 * src_stride;

        do {
            int16x4_t s5, s6, s7, s8;
            load_s16_4x4(s, src_stride, &s5, &s6, &s7, &s8);

            uint16x4_t d0 = highbd_convolve6_4_y(s0, s1, s2, s3, s4, s5, y_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve6_4_y(s1, s2, s3, s4, s5, s6, y_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve6_4_y(s2, s3, s4, s5, s6, s7, y_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve6_4_y(s3, s4, s5, s6, s7, s8, y_filter, offset_vec);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s0 = s4;
            s1 = s5;
            s2 = s6;
            s3 = s7;
            s4 = s8;
            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h != 0);
    } else {
        do {
            int            height = h;
            const int16_t* s      = (const int16_t*)src_ptr;
            uint16_t*      d      = dst_ptr;

            int16x8_t s0, s1, s2, s3, s4;
            load_s16_8x5(s, src_stride, &s0, &s1, &s2, &s3, &s4);
            s += 5 * src_stride;

            do {
                int16x8_t s5, s6, s7, s8;
                load_s16_8x4(s, src_stride, &s5, &s6, &s7, &s8);

                uint16x8_t d0 = highbd_convolve6_8_y(s0, s1, s2, s3, s4, s5, y_filter, offset_vec);
                uint16x8_t d1 = highbd_convolve6_8_y(s1, s2, s3, s4, s5, s6, y_filter, offset_vec);
                uint16x8_t d2 = highbd_convolve6_8_y(s2, s3, s4, s5, s6, s7, y_filter, offset_vec);
                uint16x8_t d3 = highbd_convolve6_8_y(s3, s4, s5, s6, s7, s8, y_filter, offset_vec);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s0 = s4;
                s1 = s5;
                s2 = s6;
                s3 = s7;
                s4 = s8;
                s += 4 * src_stride;
                d += 4 * dst_stride;
                height -= 4;
            } while (height != 0);

            src_ptr += 8;
            dst_ptr += 8;
            w -= 8;
        } while (w != 0);
    }
}

static inline uint16x8_t highbd_convolve4_8_y(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                              const int16x8_t s3, const int16x4_t filter, const int32x4_t offset) {
    // Delay widening the products using filter[0] and filter[3], as their sum fits in 16 bits for bd <= 10.
    int16x8_t edge_sum = vmulq_lane_s16(s0, filter, 0);
    edge_sum           = vmlaq_lane_s16(edge_sum, s3, filter, 3);

    int32x4_t sum0 = vmlal_lane_s16(offset, vget_low_s16(s1), filter, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s2), filter, 2);
    sum0           = vaddw_s16(sum0, vget_low_s16(edge_sum));

    int32x4_t sum1 = vmlal_lane_s16(offset, vget_high_s16(s1), filter, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s2), filter, 2);
    sum1           = vaddw_high_s16(sum1, edge_sum);

    return vcombine_u16(vqshrun_n_s32(sum0, ROUND0_BITS), vqshrun_n_s32(sum1, ROUND0_BITS));
}

static inline void highbd_cwp_convolve_y_4tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                   int dst_stride, int w, int h, const int16_t* y_filter_ptr,
                                                   const int offset) {
    const int16x4_t y_filter   = vld1_s16(y_filter_ptr + 2);
    const int32x4_t offset_vec = vdupq_n_s32(offset);

    if (w == 4) {
        const int16_t* s = (const int16_t*)src_ptr;
        uint16_t*      d = dst_ptr;

        int16x4_t s0, s1, s2;
        load_s16_4x3(s, src_stride, &s0, &s1, &s2);
        s += 3 * src_stride;

        do {
            int16x4_t s3, s4, s5, s6;
            load_s16_4x4(s, src_stride, &s3, &s4, &s5, &s6);

            uint16x4_t d0 = highbd_convolve4_4(s0, s1, s2, s3, y_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve4_4(s1, s2, s3, s4, y_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve4_4(s2, s3, s4, s5, y_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve4_4(s3, s4, s5, s6, y_filter, offset_vec);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s0 = s4;
            s1 = s5;
            s2 = s6;
            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h != 0);
    } else {
        do {
            int            height = h;
            const int16_t* s      = (const int16_t*)src_ptr;
            uint16_t*      d      = dst_ptr;

            int16x8_t s0, s1, s2;
            load_s16_8x3(s, src_stride, &s0, &s1, &s2);
            s += 3 * src_stride;

            do {
                int16x8_t s3, s4, s5, s6;
                load_s16_8x4(s, src_stride, &s3, &s4, &s5, &s6);

                uint16x8_t d0 = highbd_convolve4_8_y(s0, s1, s2, s3, y_filter, offset_vec);
                uint16x8_t d1 = highbd_convolve4_8_y(s1, s2, s3, s4, y_filter, offset_vec);
                uint16x8_t d2 = highbd_convolve4_8_y(s2, s3, s4, s5, y_filter, offset_vec);
                uint16x8_t d3 = highbd_convolve4_8_y(s3, s4, s5, s6, y_filter, offset_vec);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s0 = s4;
                s1 = s5;
                s2 = s6;
                s += 4 * src_stride;
                d += 4 * dst_stride;
                height -= 4;
            } while (height != 0);

            src_ptr += 8;
            dst_ptr += 8;
            w -= 8;
        } while (w != 0);
    }
}

static inline uint16x4_t highbd_convolve8_4_y(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                              const int16x4_t s3, const int16x4_t s4, const int16x4_t s5,
                                              const int16x4_t s6, const int16x4_t s7, const int16x8_t filter,
                                              const int32x4_t offset) {
    const int16x4_t filter_0_3 = vget_low_s16(filter);
    const int16x4_t filter_4_7 = vget_high_s16(filter);

    int32x4_t sum = vmlal_lane_s16(offset, s0, filter_0_3, 0);
    sum           = vmlal_lane_s16(sum, s1, filter_0_3, 1);
    sum           = vmlal_lane_s16(sum, s2, filter_0_3, 2);
    sum           = vmlal_lane_s16(sum, s3, filter_0_3, 3);
    sum           = vmlal_lane_s16(sum, s4, filter_4_7, 0);
    sum           = vmlal_lane_s16(sum, s5, filter_4_7, 1);
    sum           = vmlal_lane_s16(sum, s6, filter_4_7, 2);
    sum           = vmlal_lane_s16(sum, s7, filter_4_7, 3);

    return vreinterpret_u16_s16(vshrn_n_s32(sum, ROUND0_BITS));
}

static inline void highbd_cwp_convolve_y_8tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                   int dst_stride, int w, int h, const int16_t* y_filter_ptr,
                                                   const int offset) {
    const int16x8_t y_filter = vld1q_s16(y_filter_ptr);

    if (w == 4) {
        const int32x4_t offset_vec = vdupq_n_s32(offset);

        const int16_t* s = (const int16_t*)src_ptr;
        uint16_t*      d = dst_ptr;

        int16x4_t s0, s1, s2, s3, s4, s5, s6;
        load_s16_4x7(s, src_stride, &s0, &s1, &s2, &s3, &s4, &s5, &s6);
        s += 7 * src_stride;

        do {
            int16x4_t s7, s8, s9, s10;
            load_s16_4x4(s, src_stride, &s7, &s8, &s9, &s10);

            uint16x4_t d0 = highbd_convolve8_4_y(s0, s1, s2, s3, s4, s5, s6, s7, y_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve8_4_y(s1, s2, s3, s4, s5, s6, s7, s8, y_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve8_4_y(s2, s3, s4, s5, s6, s7, s8, s9, y_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve8_4_y(s3, s4, s5, s6, s7, s8, s9, s10, y_filter, offset_vec);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s0 = s4;
            s1 = s5;
            s2 = s6;
            s3 = s7;
            s4 = s8;
            s5 = s9;
            s6 = s10;
            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h != 0);
    } else {
        // Filter values are even, so halve them to keep the 8-tap filter edge product sum in 16 bits.
        // Halve the offset to match halved filter values.
        const int16x8_t half_y_filter   = vshrq_n_s16(y_filter, 1);
        const int32x4_t half_offset_vec = vdupq_n_s32(offset >> 1);

        do {
            int            height = h;
            const int16_t* s      = (const int16_t*)src_ptr;
            uint16_t*      d      = dst_ptr;

            int16x8_t s0, s1, s2, s3, s4, s5, s6;
            load_s16_8x7(s, src_stride, &s0, &s1, &s2, &s3, &s4, &s5, &s6);
            s += 7 * src_stride;

            do {
                int16x8_t s7, s8, s9, s10;
                load_s16_8x4(s, src_stride, &s7, &s8, &s9, &s10);

                uint16x8_t d0 = highbd_convolve8_8(s0, s1, s2, s3, s4, s5, s6, s7, half_y_filter, half_offset_vec);
                uint16x8_t d1 = highbd_convolve8_8(s1, s2, s3, s4, s5, s6, s7, s8, half_y_filter, half_offset_vec);
                uint16x8_t d2 = highbd_convolve8_8(s2, s3, s4, s5, s6, s7, s8, s9, half_y_filter, half_offset_vec);
                uint16x8_t d3 = highbd_convolve8_8(s3, s4, s5, s6, s7, s8, s9, s10, half_y_filter, half_offset_vec);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s0 = s4;
                s1 = s5;
                s2 = s6;
                s3 = s7;
                s4 = s8;
                s5 = s9;
                s6 = s10;
                s += 4 * src_stride;
                d += 4 * dst_stride;
                height -= 4;
            } while (height != 0);

            src_ptr += 8;
            dst_ptr += 8;
            w -= 8;
        } while (w != 0);
    }
}

#endif // AVM_HIGHBD_CWP_CONVOLVE_NEON_H_
