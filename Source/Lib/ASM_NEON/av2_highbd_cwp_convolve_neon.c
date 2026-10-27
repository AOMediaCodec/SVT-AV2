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

#include "av2/common/convolve2.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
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

static inline void highbd_cwp_wtd_avg_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr, int dst_stride,
                                           int w, int h, ConvolveParams* conv_params, const int bd) {
    const int offset_bits = bd + 2 * FILTER_BITS - ROUND0_BITS;
    const int offset = (1 << (offset_bits - COMPOUND_ROUND1_BITS)) + (1 << (offset_bits - COMPOUND_ROUND1_BITS - 1));

    CONV_BUF_TYPE* ref_ptr    = conv_params->dst;
    const int      ref_stride = conv_params->dst_stride;
    // Scale the offset to the weighted-sum precision before the combined rounded shift.
    const int32x4_t  offset_vec = vdupq_n_s32(-(offset << DIST_PRECISION_BITS));
    const uint16x8_t max        = vdupq_n_u16((1 << bd) - 1);
    const int32_t    fwd_offset = conv_params->fwd_offset;
    const int32_t    bck_offset = conv_params->bck_offset;

    // Weighted averaging
    if (w == 4) {
        do {
            const uint16x4_t s0 = vld1_u16(src_ptr);
            const uint16x4_t r0 = vld1_u16(ref_ptr);

            const int32x4_t s0_s32 = vreinterpretq_s32_u32(vmovl_u16(s0));
            const int32x4_t r0_s32 = vreinterpretq_s32_u32(vmovl_u16(r0));

            int32x4_t d0 = vmlaq_n_s32(offset_vec, r0_s32, fwd_offset);
            d0           = vmlaq_n_s32(d0, s0_s32, bck_offset);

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
                const uint16x8_t s0 = vld1q_u16(src);
                const uint16x8_t r0 = vld1q_u16(ref);

                const int32x4_t s0_lo_s32 = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(s0)));
                const int32x4_t s0_hi_s32 = vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(s0)));
                const int32x4_t r0_lo_s32 = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(r0)));
                const int32x4_t r0_hi_s32 = vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(r0)));

                int32x4_t d0 = vmlaq_n_s32(offset_vec, r0_lo_s32, fwd_offset);
                d0           = vmlaq_n_s32(d0, s0_lo_s32, bck_offset);

                int32x4_t d1 = vmlaq_n_s32(offset_vec, r0_hi_s32, fwd_offset);
                d1           = vmlaq_n_s32(d1, s0_hi_s32, bck_offset);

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

static inline uint16x4_t highbd_convolve4_4(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                            const int16x4_t s3, const int16x4_t filter, const int32x4_t offset) {
    int32x4_t sum = vmlal_lane_s16(offset, s0, filter, 0);
    sum           = vmlal_lane_s16(sum, s1, filter, 1);
    sum           = vmlal_lane_s16(sum, s2, filter, 2);
    sum           = vmlal_lane_s16(sum, s3, filter, 3);

    return vreinterpret_u16_s16(vshrn_n_s32(sum, ROUND0_BITS));
}

static inline uint16x8_t highbd_convolve4_8_x(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                              const int16x8_t s3, const int16x4_t filter, const int32x4_t offset) {
    int16x8_t edge_sum = vmulq_lane_s16(s0, filter, 0);
    edge_sum           = vmlaq_lane_s16(edge_sum, s3, filter, 3);

    int32x4_t sum0 = vmlal_lane_s16(offset, vget_low_s16(s1), filter, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s2), filter, 2);
    sum0           = vaddw_s16(sum0, vget_low_s16(edge_sum));

    int32x4_t sum1 = vmlal_lane_s16(offset, vget_high_s16(s1), filter, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s2), filter, 2);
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

static inline uint16x4_t highbd_convolve6_4_2d_v(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                                 const int16x4_t s3, const int16x4_t s4, const int16x4_t s5,
                                                 const int16x8_t y_filter, const int32x4_t offset) {
    // Values at indices 0 and 7 of y_filter are zero.
    const int16x4_t y_filter_0_3 = vget_low_s16(y_filter);
    const int16x4_t y_filter_4_7 = vget_high_s16(y_filter);

    int32x4_t sum = vmlal_lane_s16(offset, s0, y_filter_0_3, 1);
    sum           = vmlal_lane_s16(sum, s1, y_filter_0_3, 2);
    sum           = vmlal_lane_s16(sum, s2, y_filter_0_3, 3);
    sum           = vmlal_lane_s16(sum, s3, y_filter_4_7, 0);
    sum           = vmlal_lane_s16(sum, s4, y_filter_4_7, 1);
    sum           = vmlal_lane_s16(sum, s5, y_filter_4_7, 2);

    return vqrshrun_n_s32(sum, COMPOUND_ROUND1_BITS);
}

static inline uint16x8_t highbd_convolve6_8_2d_v(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                                 const int16x8_t s3, const int16x8_t s4, const int16x8_t s5,
                                                 const int16x8_t y_filter, const int32x4_t offset) {
    // Values at indices 0 and 7 of y_filter are zero.
    const int16x4_t y_filter_0_3 = vget_low_s16(y_filter);
    const int16x4_t y_filter_4_7 = vget_high_s16(y_filter);

    int32x4_t sum0 = vmlal_lane_s16(offset, vget_low_s16(s0), y_filter_0_3, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s1), y_filter_0_3, 2);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s2), y_filter_0_3, 3);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s3), y_filter_4_7, 0);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s4), y_filter_4_7, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s5), y_filter_4_7, 2);

    int32x4_t sum1 = vmlal_lane_s16(offset, vget_high_s16(s0), y_filter_0_3, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s1), y_filter_0_3, 2);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s2), y_filter_0_3, 3);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s3), y_filter_4_7, 0);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s4), y_filter_4_7, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s5), y_filter_4_7, 2);

    return vcombine_u16(vqrshrun_n_s32(sum0, COMPOUND_ROUND1_BITS), vqrshrun_n_s32(sum1, COMPOUND_ROUND1_BITS));
}

static inline void highbd_cwp_convolve_2d_vert_6tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                         int dst_stride, int w, int h, const int16_t* y_filter_ptr,
                                                         int offset) {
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

            uint16x4_t d0 = highbd_convolve6_4_2d_v(s0, s1, s2, s3, s4, s5, y_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve6_4_2d_v(s1, s2, s3, s4, s5, s6, y_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve6_4_2d_v(s2, s3, s4, s5, s6, s7, y_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve6_4_2d_v(s3, s4, s5, s6, s7, s8, y_filter, offset_vec);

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

                uint16x8_t d0 = highbd_convolve6_8_2d_v(s0, s1, s2, s3, s4, s5, y_filter, offset_vec);
                uint16x8_t d1 = highbd_convolve6_8_2d_v(s1, s2, s3, s4, s5, s6, y_filter, offset_vec);
                uint16x8_t d2 = highbd_convolve6_8_2d_v(s2, s3, s4, s5, s6, s7, y_filter, offset_vec);
                uint16x8_t d3 = highbd_convolve6_8_2d_v(s3, s4, s5, s6, s7, s8, y_filter, offset_vec);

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

static inline uint16x4_t highbd_convolve8_4_2d_v(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                                 const int16x4_t s3, const int16x4_t s4, const int16x4_t s5,
                                                 const int16x4_t s6, const int16x4_t s7, const int16x8_t y_filter,
                                                 const int32x4_t offset) {
    const int16x4_t y_filter_0_3 = vget_low_s16(y_filter);
    const int16x4_t y_filter_4_7 = vget_high_s16(y_filter);

    int32x4_t sum = vmlal_lane_s16(offset, s0, y_filter_0_3, 0);
    sum           = vmlal_lane_s16(sum, s1, y_filter_0_3, 1);
    sum           = vmlal_lane_s16(sum, s2, y_filter_0_3, 2);
    sum           = vmlal_lane_s16(sum, s3, y_filter_0_3, 3);
    sum           = vmlal_lane_s16(sum, s4, y_filter_4_7, 0);
    sum           = vmlal_lane_s16(sum, s5, y_filter_4_7, 1);
    sum           = vmlal_lane_s16(sum, s6, y_filter_4_7, 2);
    sum           = vmlal_lane_s16(sum, s7, y_filter_4_7, 3);

    return vqrshrun_n_s32(sum, COMPOUND_ROUND1_BITS);
}

static inline uint16x8_t highbd_convolve8_8_2d_v(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                                 const int16x8_t s3, const int16x8_t s4, const int16x8_t s5,
                                                 const int16x8_t s6, const int16x8_t s7, const int16x8_t y_filter,
                                                 const int32x4_t offset) {
    const int16x4_t y_filter_0_3 = vget_low_s16(y_filter);
    const int16x4_t y_filter_4_7 = vget_high_s16(y_filter);

    int32x4_t sum0 = vmlal_lane_s16(offset, vget_low_s16(s0), y_filter_0_3, 0);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s1), y_filter_0_3, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s2), y_filter_0_3, 2);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s3), y_filter_0_3, 3);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s4), y_filter_4_7, 0);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s5), y_filter_4_7, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s6), y_filter_4_7, 2);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s7), y_filter_4_7, 3);

    int32x4_t sum1 = vmlal_lane_s16(offset, vget_high_s16(s0), y_filter_0_3, 0);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s1), y_filter_0_3, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s2), y_filter_0_3, 2);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s3), y_filter_0_3, 3);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s4), y_filter_4_7, 0);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s5), y_filter_4_7, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s6), y_filter_4_7, 2);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s7), y_filter_4_7, 3);

    return vcombine_u16(vqrshrun_n_s32(sum0, COMPOUND_ROUND1_BITS), vqrshrun_n_s32(sum1, COMPOUND_ROUND1_BITS));
}

static inline void highbd_cwp_convolve_2d_vert_8tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                         int dst_stride, int w, int h, const int16_t* y_filter_ptr,
                                                         int offset) {
    const int16x8_t y_filter   = vld1q_s16(y_filter_ptr);
    const int32x4_t offset_vec = vdupq_n_s32(offset);

    if (w <= 4) {
        const int16_t* s = (const int16_t*)src_ptr;
        uint16_t*      d = dst_ptr;

        int16x4_t s0, s1, s2, s3, s4, s5, s6;
        load_s16_4x7(s, src_stride, &s0, &s1, &s2, &s3, &s4, &s5, &s6);
        s += 7 * src_stride;

        do {
            int16x4_t s7, s8, s9, s10;
            load_s16_4x4(s, src_stride, &s7, &s8, &s9, &s10);

            uint16x4_t d0 = highbd_convolve8_4_2d_v(s0, s1, s2, s3, s4, s5, s6, s7, y_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve8_4_2d_v(s1, s2, s3, s4, s5, s6, s7, s8, y_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve8_4_2d_v(s2, s3, s4, s5, s6, s7, s8, s9, y_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve8_4_2d_v(s3, s4, s5, s6, s7, s8, s9, s10, y_filter, offset_vec);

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

                uint16x8_t d0 = highbd_convolve8_8_2d_v(s0, s1, s2, s3, s4, s5, s6, s7, y_filter, offset_vec);
                uint16x8_t d1 = highbd_convolve8_8_2d_v(s1, s2, s3, s4, s5, s6, s7, s8, y_filter, offset_vec);
                uint16x8_t d2 = highbd_convolve8_8_2d_v(s2, s3, s4, s5, s6, s7, s8, s9, y_filter, offset_vec);
                uint16x8_t d3 = highbd_convolve8_8_2d_v(s3, s4, s5, s6, s7, s8, s9, s10, y_filter, offset_vec);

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

static inline void highbd_cwp_convolve_2d_horiz_4tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                          int dst_stride, int w, int h, const int16_t* x_filter_ptr,
                                                          const int offset) {
    // The smallest block height is 4, and the horizontal convolution needs to
    // process (clamped_y_taps - 1) extra rows for the vertical convolution.
    assert(h >= 7);
    const int32x4_t offset_vec = vdupq_n_s32(offset);
    const int16x4_t x_filter   = vld1_s16(x_filter_ptr + 2);

    if (w == 4) {
        const int16_t* s = (const int16_t*)src_ptr;
        uint16_t*      d = dst_ptr;

        do {
            int16x4_t s0[4], s1[4], s2[4], s3[4];
            load_s16_4x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
            load_s16_4x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
            load_s16_4x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
            load_s16_4x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

            uint16x4_t d0 = highbd_convolve4_4(s0[0], s0[1], s0[2], s0[3], x_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve4_4(s1[0], s1[1], s1[2], s1[3], x_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve4_4(s2[0], s2[1], s2[2], s2[3], x_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve4_4(s3[0], s3[1], s3[2], s3[3], x_filter, offset_vec);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h > 4);

        do {
            int16x4_t s0[4];
            load_s16_4x4(s, 1, &s0[0], &s0[1], &s0[2], &s0[3]);

            uint16x4_t d0 = highbd_convolve4_4(s0[0], s0[1], s0[2], s0[3], x_filter, offset_vec);

            vst1_u16(d, d0);

            s += src_stride;
            d += dst_stride;
        } while (--h != 0);
    } else {
        int height = h;

        do {
            int            width = w;
            const int16_t* s     = (const int16_t*)src_ptr;
            uint16_t*      d     = dst_ptr;

            do {
                int16x8_t s0[4], s1[4], s2[4], s3[4];
                load_s16_8x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
                load_s16_8x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
                load_s16_8x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
                load_s16_8x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

                uint16x8_t d0 = highbd_convolve4_8_x(s0[0], s0[1], s0[2], s0[3], x_filter, offset_vec);
                uint16x8_t d1 = highbd_convolve4_8_x(s1[0], s1[1], s1[2], s1[3], x_filter, offset_vec);
                uint16x8_t d2 = highbd_convolve4_8_x(s2[0], s2[1], s2[2], s2[3], x_filter, offset_vec);
                uint16x8_t d3 = highbd_convolve4_8_x(s3[0], s3[1], s3[2], s3[3], x_filter, offset_vec);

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
                int16x8_t s0[4];
                load_s16_8x4(s, 1, &s0[0], &s0[1], &s0[2], &s0[3]);

                uint16x8_t d0 = highbd_convolve4_8_x(s0[0], s0[1], s0[2], s0[3], x_filter, offset_vec);

                vst1q_u16(d, d0);

                s += 8;
                d += 8;
                width -= 8;
            } while (width != 0);

            src_ptr += src_stride;
            dst_ptr += dst_stride;
        } while (--height != 0);
    }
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

static inline void highbd_cwp_convolve_x_4tap_neon(const uint16_t* src_ptr, int src_stride, uint16_t* dst_ptr,
                                                   int dst_stride, int w, int h, const int16_t* x_filter_ptr,
                                                   const int offset) {
    const int32x4_t offset_vec = vdupq_n_s32(offset);
    const int16x4_t x_filter   = vld1_s16(x_filter_ptr + 2);

    if (w == 4) {
        const int16_t* s = (const int16_t*)src_ptr;
        uint16_t*      d = dst_ptr;

        do {
            int16x4_t s0[4], s1[4], s2[4], s3[4];
            load_s16_4x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
            load_s16_4x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
            load_s16_4x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
            load_s16_4x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

            uint16x4_t d0 = highbd_convolve4_4(s0[0], s0[1], s0[2], s0[3], x_filter, offset_vec);
            uint16x4_t d1 = highbd_convolve4_4(s1[0], s1[1], s1[2], s1[3], x_filter, offset_vec);
            uint16x4_t d2 = highbd_convolve4_4(s2[0], s2[1], s2[2], s2[3], x_filter, offset_vec);
            uint16x4_t d3 = highbd_convolve4_4(s3[0], s3[1], s3[2], s3[3], x_filter, offset_vec);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h != 0);
    } else {
        do {
            int            width = w;
            const int16_t* s     = (const int16_t*)src_ptr;
            uint16_t*      d     = dst_ptr;

            do {
                int16x8_t s0[4], s1[4], s2[4], s3[4];
                load_s16_8x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
                load_s16_8x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
                load_s16_8x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
                load_s16_8x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

                uint16x8_t d0 = highbd_convolve4_8_x(s0[0], s0[1], s0[2], s0[3], x_filter, offset_vec);
                uint16x8_t d1 = highbd_convolve4_8_x(s1[0], s1[1], s1[2], s1[3], x_filter, offset_vec);
                uint16x8_t d2 = highbd_convolve4_8_x(s2[0], s2[1], s2[2], s2[3], x_filter, offset_vec);
                uint16x8_t d3 = highbd_convolve4_8_x(s3[0], s3[1], s3[2], s3[3], x_filter, offset_vec);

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

void av2_highbd_cwp_convolve_x_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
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
    const int      dst16_stride  = conv_params->dst_stride;
    const int      x_filter_taps = av2_get_filter_tap(filter_params_x, subpel_x_qn);
    const int      horiz_offset  = filter_params_x->taps / 2 - 1;
    const int offset_convolve    = (1 << (ROUND0_BITS - 1)) + (1 << (bd + FILTER_BITS)) + (1 << (bd + FILTER_BITS - 1));

    const int16_t* x_filter_ptr = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);

    src -= horiz_offset;

    uint16_t* const conv_dst    = conv_params->do_average ? im_block : dst16;
    const int       conv_stride = conv_params->do_average ? MAX_SB_SIZE : dst16_stride;

    if (x_filter_taps <= 4) {
        highbd_cwp_convolve_x_4tap_neon(
            src + 2, src_stride, conv_dst, conv_stride, w, h, x_filter_ptr, offset_convolve);
    } else if (x_filter_taps == 6) {
        highbd_cwp_convolve_x_6tap_neon(
            src + 1, src_stride, conv_dst, conv_stride, w, h, x_filter_ptr, offset_convolve);
    } else {
        highbd_cwp_convolve_x_8tap_neon(src, src_stride, conv_dst, conv_stride, w, h, x_filter_ptr, offset_convolve);
    }

    if (conv_params->do_average) {
        if (is_uneven_wtd_comp_avg(conv_params)) {
            highbd_cwp_wtd_avg_neon(im_block, MAX_SB_SIZE, dst, dst_stride, w, h, conv_params, bd);
        } else {
            highbd_cwp_avg_neon(im_block, MAX_SB_SIZE, dst, dst_stride, w, h, conv_params, bd);
        }
    }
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

void av2_highbd_cwp_convolve_y_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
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
            highbd_cwp_wtd_avg_neon(im_block, MAX_SB_SIZE, dst, dst_stride, w, h, conv_params, bd);
        } else {
            highbd_cwp_avg_neon(im_block, MAX_SB_SIZE, dst, dst_stride, w, h, conv_params, bd);
        }
    }
}

void av2_highbd_cwp_convolve_2d_neon(const uint16_t* src, int src_stride, uint16_t* dst, int dst_stride, int w, int h,
                                     const InterpFilterParams* filter_params_x,
                                     const InterpFilterParams* filter_params_y, const int subpel_x_qn,
                                     const int subpel_y_qn, ConvolveParams* conv_params, int bd) {
    assert(filter_params_x->taps < 12 && "Filter tap count must be less than 12");
    assert(filter_params_y->taps < 12 && "Filter tap count must be less than 12");
    assert((bd == 8 || bd == 10) && "Unsupported bit depth");

    if (h == 2 || w == 2) {
        av2_highbd_cwp_convolve_2d_c(src,
                                     src_stride,
                                     dst,
                                     dst_stride,
                                     w,
                                     h,
                                     filter_params_x,
                                     filter_params_y,
                                     subpel_x_qn,
                                     subpel_y_qn,
                                     conv_params,
                                     bd);
        return;
    }

    DECLARE_ALIGNED(16, uint16_t, im_block[(MAX_SB_SIZE + MAX_FILTER_TAP) * MAX_SB_SIZE]);
    DECLARE_ALIGNED(16, uint16_t, im_block2[(MAX_SB_SIZE + MAX_FILTER_TAP) * MAX_SB_SIZE]);

    const int x_filter_taps  = av2_get_filter_tap(filter_params_x, subpel_x_qn);
    const int y_filter_taps  = av2_get_filter_tap(filter_params_y, subpel_y_qn);
    const int clamped_x_taps = x_filter_taps < 4 ? 4 : x_filter_taps;
    const int clamped_y_taps = y_filter_taps < 4 ? 4 : y_filter_taps;

    const int im_h         = h + clamped_y_taps - 1;
    const int im_stride    = MAX_SB_SIZE;
    const int vert_offset  = clamped_y_taps / 2 - 1;
    const int horiz_offset = clamped_x_taps / 2 - 1;
    // The extra shim of (1 << (ROUND0_BITS - 1)) allows us to use a faster non-rounding right shift.
    const int round_offset_conv_x = (1 << (bd + FILTER_BITS - 1)) + (1 << (ROUND0_BITS - 1));
    const int y_offset_bits       = bd + 2 * FILTER_BITS - ROUND0_BITS;
    const int round_offset_conv_y = 1 << y_offset_bits;

    const uint16_t* src_ptr = src - vert_offset * src_stride - horiz_offset;

    const int16_t* x_filter_ptr = av2_get_interp_filter_subpel_kernel(filter_params_x, subpel_x_qn & SUBPEL_MASK);
    const int16_t* y_filter_ptr = av2_get_interp_filter_subpel_kernel(filter_params_y, subpel_y_qn & SUBPEL_MASK);

    // Horizontal filter
    if (x_filter_taps <= 4) {
        highbd_cwp_convolve_2d_horiz_4tap_neon(
            src_ptr, src_stride, im_block, im_stride, w, im_h, x_filter_ptr, round_offset_conv_x);
    } else if (x_filter_taps <= 6) {
        highbd_cwp_convolve_2d_horiz_6tap_neon(
            src_ptr, src_stride, im_block, im_stride, w, im_h, x_filter_ptr, round_offset_conv_x);
    } else {
        highbd_cwp_convolve_2d_horiz_8tap_neon(
            src_ptr, src_stride, im_block, im_stride, w, im_h, x_filter_ptr, round_offset_conv_x);
    }

    // Vertical filter
    CONV_BUF_TYPE* dst16        = conv_params->dst;
    int            dst16_stride = conv_params->dst_stride;
    if (y_filter_taps <= 4) {
        if (conv_params->do_average) {
            highbd_cwp_convolve_2d_vert_4tap_neon(
                im_block, im_stride, im_block2, im_stride, w, h, y_filter_ptr, round_offset_conv_y);
        } else {
            highbd_cwp_convolve_2d_vert_4tap_neon(
                im_block, im_stride, dst16, dst16_stride, w, h, y_filter_ptr, round_offset_conv_y);
        }
    } else if (y_filter_taps <= 6) {
        if (conv_params->do_average) {
            highbd_cwp_convolve_2d_vert_6tap_neon(
                im_block, im_stride, im_block2, im_stride, w, h, y_filter_ptr, round_offset_conv_y);
        } else {
            highbd_cwp_convolve_2d_vert_6tap_neon(
                im_block, im_stride, dst16, dst16_stride, w, h, y_filter_ptr, round_offset_conv_y);
        }
    } else {
        if (conv_params->do_average) {
            highbd_cwp_convolve_2d_vert_8tap_neon(
                im_block, im_stride, im_block2, im_stride, w, h, y_filter_ptr, round_offset_conv_y);
        } else {
            highbd_cwp_convolve_2d_vert_8tap_neon(
                im_block, im_stride, dst16, dst16_stride, w, h, y_filter_ptr, round_offset_conv_y);
        }
    }

    // Do the compound averaging outside the loop, avoids branching within the main loop.
    if (conv_params->do_average) {
        if (is_uneven_wtd_comp_avg(conv_params)) {
            highbd_cwp_wtd_avg_neon(im_block2, im_stride, dst, dst_stride, w, h, conv_params, bd);
        } else {
            highbd_cwp_avg_neon(im_block2, im_stride, dst, dst_stride, w, h, conv_params, bd);
        }
    }
}
