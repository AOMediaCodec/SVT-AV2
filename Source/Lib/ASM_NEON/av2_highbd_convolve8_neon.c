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

#include "avm_dsp/avm_filter.h"
#include "config/av2_rtcd.h"
#include "mem_neon.h"

static inline int get_filter_taps_convolve8(const int16_t* filter) {
    if (filter[0] | filter[7]) {
        return 8;
    }
    if (filter[1] | filter[6]) {
        return 6;
    }
    if (filter[2] | filter[5]) {
        return 4;
    }
    return 2;
}

static inline uint16x4_t highbd_convolve4_4(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                            const int16x4_t s3, const int16x4_t filter, const uint16x4_t max) {
    int32x4_t sum = vmull_lane_s16(s0, filter, 0);
    sum           = vmlal_lane_s16(sum, s1, filter, 1);
    sum           = vmlal_lane_s16(sum, s2, filter, 2);
    sum           = vmlal_lane_s16(sum, s3, filter, 3);

    uint16x4_t res = vqrshrun_n_s32(sum, FILTER_BITS);

    return vmin_u16(res, max);
}

static inline uint16x8_t highbd_convolve4_8(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                            const int16x8_t s3, const int16x4_t filter, const uint16x8_t max) {
    // Delay widening the edge products, as their sum fits in 16 bits for bd <= 10.
    int16x8_t edge_sum = vmulq_lane_s16(s0, filter, 0);
    edge_sum           = vmlaq_lane_s16(edge_sum, s3, filter, 3);

    int32x4_t sum0 = vmull_lane_s16(vget_low_s16(s1), filter, 1);
    sum0           = vmlal_lane_s16(sum0, vget_low_s16(s2), filter, 2);
    sum0           = vaddw_s16(sum0, vget_low_s16(edge_sum));

    int32x4_t sum1 = vmull_lane_s16(vget_high_s16(s1), filter, 1);
    sum1           = vmlal_lane_s16(sum1, vget_high_s16(s2), filter, 2);
    sum1           = vaddw_s16(sum1, vget_high_s16(edge_sum));

    uint16x8_t res = vcombine_u16(vqrshrun_n_s32(sum0, FILTER_BITS), vqrshrun_n_s32(sum1, FILTER_BITS));

    return vminq_u16(res, max);
}

static inline uint16x4_t highbd_convolve8_4(const int16x4_t s0, const int16x4_t s1, const int16x4_t s2,
                                            const int16x4_t s3, const int16x4_t s4, const int16x4_t s5,
                                            const int16x4_t s6, const int16x4_t s7, const int16x8_t filter,
                                            const uint16x4_t max) {
    const int16x4_t filter_lo = vget_low_s16(filter);
    const int16x4_t filter_hi = vget_high_s16(filter);

    int32x4_t sum = vmull_lane_s16(s0, filter_lo, 0);
    sum           = vmlal_lane_s16(sum, s1, filter_lo, 1);
    sum           = vmlal_lane_s16(sum, s2, filter_lo, 2);
    sum           = vmlal_lane_s16(sum, s3, filter_lo, 3);
    sum           = vmlal_lane_s16(sum, s4, filter_hi, 0);
    sum           = vmlal_lane_s16(sum, s5, filter_hi, 1);
    sum           = vmlal_lane_s16(sum, s6, filter_hi, 2);
    sum           = vmlal_lane_s16(sum, s7, filter_hi, 3);

    uint16x4_t res = vqrshrun_n_s32(sum, FILTER_BITS);

    return vmin_u16(res, max);
}

static inline uint16x8_t highbd_convolve8_8(const int16x8_t s0, const int16x8_t s1, const int16x8_t s2,
                                            const int16x8_t s3, const int16x8_t s4, const int16x8_t s5,
                                            const int16x8_t s6, const int16x8_t s7, const int16x8_t half_filter,
                                            const uint16x8_t max) {
    // Delay widening the edge products, as their sum fits in 16 bits for bd <= 10.
    int16x8_t edge_sum = vmulq_laneq_s16(s0, half_filter, 0);
    edge_sum           = vmlaq_laneq_s16(edge_sum, s1, half_filter, 1);
    edge_sum           = vmlaq_laneq_s16(edge_sum, s2, half_filter, 2);
    edge_sum           = vmlaq_laneq_s16(edge_sum, s5, half_filter, 5);
    edge_sum           = vmlaq_laneq_s16(edge_sum, s6, half_filter, 6);
    edge_sum           = vmlaq_laneq_s16(edge_sum, s7, half_filter, 7);

    int32x4_t sum0 = vmull_laneq_s16(vget_low_s16(s3), half_filter, 3);
    sum0           = vmlal_laneq_s16(sum0, vget_low_s16(s4), half_filter, 4);
    sum0           = vaddw_s16(sum0, vget_low_s16(edge_sum));

    int32x4_t sum1 = vmull_laneq_s16(vget_high_s16(s3), half_filter, 3);
    sum1           = vmlal_laneq_s16(sum1, vget_high_s16(s4), half_filter, 4);
    sum1           = vaddw_s16(sum1, vget_high_s16(edge_sum));

    // We halved the filter values, so subtract 1 from the right shift.
    uint16x8_t res = vcombine_u16(vqrshrun_n_s32(sum0, FILTER_BITS - 1), vqrshrun_n_s32(sum1, FILTER_BITS - 1));

    return vminq_u16(res, max);
}

static void highbd_convolve_horiz_8tap_neon(const uint16_t* src_ptr, ptrdiff_t src_stride, uint16_t* dst_ptr,
                                            ptrdiff_t dst_stride, const int16_t* x_filter_ptr, int w, int h, int bd) {
    assert(w >= 4 && h >= 4);
    const int16x8_t x_filter = vld1q_s16(x_filter_ptr);

    if (w == 4) {
        const uint16x4_t max = vdup_n_u16((1 << bd) - 1);
        const int16_t*   s   = (const int16_t*)src_ptr;
        uint16_t*        d   = dst_ptr;

        do {
            int16x4_t s0[8], s1[8], s2[8], s3[8];
            load_s16_4x8(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);
            load_s16_4x8(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3], &s1[4], &s1[5], &s1[6], &s1[7]);
            load_s16_4x8(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3], &s2[4], &s2[5], &s2[6], &s2[7]);
            load_s16_4x8(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3], &s3[4], &s3[5], &s3[6], &s3[7]);

            uint16x4_t d0 = highbd_convolve8_4(s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], s0[6], s0[7], x_filter, max);
            uint16x4_t d1 = highbd_convolve8_4(s1[0], s1[1], s1[2], s1[3], s1[4], s1[5], s1[6], s1[7], x_filter, max);
            uint16x4_t d2 = highbd_convolve8_4(s2[0], s2[1], s2[2], s2[3], s2[4], s2[5], s2[6], s2[7], x_filter, max);
            uint16x4_t d3 = highbd_convolve8_4(s3[0], s3[1], s3[2], s3[3], s3[4], s3[5], s3[6], s3[7], x_filter, max);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h >= 4);

        while (h-- != 0) {
            int16x4_t s0[8];
            load_s16_4x8(s, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);

            uint16x4_t d0 = highbd_convolve8_4(s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], s0[6], s0[7], x_filter, max);

            vst1_u16(d, d0);

            s += src_stride;
            d += dst_stride;
        }
    } else {
        // Filter values are even, so halve them to keep the 8-tap filter edge product sum in 16 bits.
        const int16x8_t  half_filter = vshrq_n_s16(x_filter, 1);
        const uint16x8_t max         = vdupq_n_u16((1 << bd) - 1);
        int              height      = h;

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
                    s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], s0[6], s0[7], half_filter, max);
                uint16x8_t d1 = highbd_convolve8_8(
                    s1[0], s1[1], s1[2], s1[3], s1[4], s1[5], s1[6], s1[7], half_filter, max);
                uint16x8_t d2 = highbd_convolve8_8(
                    s2[0], s2[1], s2[2], s2[3], s2[4], s2[5], s2[6], s2[7], half_filter, max);
                uint16x8_t d3 = highbd_convolve8_8(
                    s3[0], s3[1], s3[2], s3[3], s3[4], s3[5], s3[6], s3[7], half_filter, max);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s += 8;
                d += 8;
                width -= 8;
            } while (width > 0);
            src_ptr += 4 * src_stride;
            dst_ptr += 4 * dst_stride;
            height -= 4;
        } while (height >= 4);

        while (height-- != 0) {
            int            width = w;
            const int16_t* s     = (const int16_t*)src_ptr;
            uint16_t*      d     = dst_ptr;

            do {
                int16x8_t s0[8];
                load_s16_8x8(s, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);

                uint16x8_t d0 = highbd_convolve8_8(
                    s0[0], s0[1], s0[2], s0[3], s0[4], s0[5], s0[6], s0[7], half_filter, max);
                vst1q_u16(d, d0);

                s += 8;
                d += 8;
                width -= 8;
            } while (width > 0);
            src_ptr += src_stride;
            dst_ptr += dst_stride;
        }
    }
}

static void highbd_convolve_horiz_4tap_neon(const uint16_t* src_ptr, ptrdiff_t src_stride, uint16_t* dst_ptr,
                                            ptrdiff_t dst_stride, const int16_t* x_filter_ptr, int w, int h, int bd) {
    assert(w >= 4 && h >= 4);
    const int16x4_t x_filter = vld1_s16(x_filter_ptr + 2);

    if (w == 4) {
        const uint16x4_t max = vdup_n_u16((1 << bd) - 1);
        const int16_t*   s   = (const int16_t*)src_ptr;
        uint16_t*        d   = dst_ptr;

        do {
            int16x4_t s0[4], s1[4], s2[4], s3[4];
            load_s16_4x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
            load_s16_4x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
            load_s16_4x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
            load_s16_4x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

            uint16x4_t d0 = highbd_convolve4_4(s0[0], s0[1], s0[2], s0[3], x_filter, max);
            uint16x4_t d1 = highbd_convolve4_4(s1[0], s1[1], s1[2], s1[3], x_filter, max);
            uint16x4_t d2 = highbd_convolve4_4(s2[0], s2[1], s2[2], s2[3], x_filter, max);
            uint16x4_t d3 = highbd_convolve4_4(s3[0], s3[1], s3[2], s3[3], x_filter, max);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h >= 4);

        while (h-- != 0) {
            int16x4_t s0[4];
            load_s16_4x4(s, 1, &s0[0], &s0[1], &s0[2], &s0[3]);

            uint16x4_t d0 = highbd_convolve4_4(s0[0], s0[1], s0[2], s0[3], x_filter, max);
            vst1_u16(d, d0);

            s += src_stride;
            d += dst_stride;
        }
    } else {
        const uint16x8_t max    = vdupq_n_u16((1 << bd) - 1);
        int              height = h;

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

                uint16x8_t d0 = highbd_convolve4_8(s0[0], s0[1], s0[2], s0[3], x_filter, max);
                uint16x8_t d1 = highbd_convolve4_8(s1[0], s1[1], s1[2], s1[3], x_filter, max);
                uint16x8_t d2 = highbd_convolve4_8(s2[0], s2[1], s2[2], s2[3], x_filter, max);
                uint16x8_t d3 = highbd_convolve4_8(s3[0], s3[1], s3[2], s3[3], x_filter, max);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s += 8;
                d += 8;
                width -= 8;
            } while (width > 0);
            src_ptr += 4 * src_stride;
            dst_ptr += 4 * dst_stride;
            height -= 4;
        } while (height >= 4);

        while (height-- != 0) {
            int            width = w;
            const int16_t* s     = (const int16_t*)src_ptr;
            uint16_t*      d     = dst_ptr;

            do {
                int16x8_t s0[4];
                load_s16_8x4(s, 1, &s0[0], &s0[1], &s0[2], &s0[3]);

                uint16x8_t d0 = highbd_convolve4_8(s0[0], s0[1], s0[2], s0[3], x_filter, max);
                vst1q_u16(d, d0);

                s += 8;
                d += 8;
                width -= 8;
            } while (width > 0);
            src_ptr += src_stride;
            dst_ptr += dst_stride;
        }
    }
}

static inline void highbd_convolve8_horiz_2tap_neon(const uint16_t* src_ptr, ptrdiff_t src_stride, uint16_t* dst_ptr,
                                                    ptrdiff_t dst_stride, const int16_t* x_filter_ptr, int w, int h,
                                                    int bd) {
    // Bilinear filter values are all positive and multiples of 8. Divide by 8 to
    // reduce intermediate precision requirements and allow the use of non
    // widening multiply.
    const uint16x8_t f0 = vdupq_n_u16((uint16_t)x_filter_ptr[3] / 8);
    const uint16x8_t f1 = vdupq_n_u16((uint16_t)x_filter_ptr[4] / 8);

    const uint16x8_t max = vdupq_n_u16((1 << bd) - 1);

    if (w == 4) {
        do {
            uint16x8_t s0 = load_unaligned_u16_4x2(src_ptr + 0 * src_stride + 0, (int)src_stride);
            uint16x8_t s1 = load_unaligned_u16_4x2(src_ptr + 0 * src_stride + 1, (int)src_stride);
            uint16x8_t s2 = load_unaligned_u16_4x2(src_ptr + 2 * src_stride + 0, (int)src_stride);
            uint16x8_t s3 = load_unaligned_u16_4x2(src_ptr + 2 * src_stride + 1, (int)src_stride);

            uint16x8_t sum01 = vmulq_u16(s0, f0);
            sum01            = vmlaq_u16(sum01, s1, f1);
            uint16x8_t sum23 = vmulq_u16(s2, f0);
            sum23            = vmlaq_u16(sum23, s3, f1);

            // We divided filter taps by 8 so subtract 3 from right shift.
            sum01 = vrshrq_n_u16(sum01, FILTER_BITS - 3);
            sum23 = vrshrq_n_u16(sum23, FILTER_BITS - 3);

            sum01 = vminq_u16(sum01, max);
            sum23 = vminq_u16(sum23, max);

            store_u16x4_strided_x2(dst_ptr + 0 * dst_stride, (int)dst_stride, sum01);
            store_u16x4_strided_x2(dst_ptr + 2 * dst_stride, (int)dst_stride, sum23);

            src_ptr += 4 * src_stride;
            dst_ptr += 4 * dst_stride;
            h -= 4;
        } while (h >= 4);

        while (h-- != 0) {
            uint16x4_t s0 = vld1_u16(src_ptr + 0);
            uint16x4_t s1 = vld1_u16(src_ptr + 1);

            uint16x4_t sum = vmul_u16(s0, vget_low_u16(f0));
            sum            = vmla_u16(sum, s1, vget_low_u16(f1));
            sum            = vrshr_n_u16(sum, FILTER_BITS - 3);
            sum            = vmin_u16(sum, vget_low_u16(max));

            vst1_u16(dst_ptr, sum);

            src_ptr += src_stride;
            dst_ptr += dst_stride;
        }
    } else {
        do {
            int             width = w;
            const uint16_t* s     = src_ptr;
            uint16_t*       d     = dst_ptr;

            do {
                uint16x8_t s0 = vld1q_u16(s + 0 * src_stride + 0);
                uint16x8_t s1 = vld1q_u16(s + 0 * src_stride + 1);
                uint16x8_t s2 = vld1q_u16(s + 1 * src_stride + 0);
                uint16x8_t s3 = vld1q_u16(s + 1 * src_stride + 1);

                uint16x8_t sum01 = vmulq_u16(s0, f0);
                sum01            = vmlaq_u16(sum01, s1, f1);
                uint16x8_t sum23 = vmulq_u16(s2, f0);
                sum23            = vmlaq_u16(sum23, s3, f1);

                // We divided filter taps by 8 so subtract 3 from right shift.
                sum01 = vrshrq_n_u16(sum01, FILTER_BITS - 3);
                sum23 = vrshrq_n_u16(sum23, FILTER_BITS - 3);

                sum01 = vminq_u16(sum01, max);
                sum23 = vminq_u16(sum23, max);

                vst1q_u16(d + 0 * dst_stride, sum01);
                vst1q_u16(d + 1 * dst_stride, sum23);

                s += 8;
                d += 8;
                width -= 8;
            } while (width != 0);
            src_ptr += 2 * src_stride;
            dst_ptr += 2 * dst_stride;
            h -= 2;
        } while (h >= 2);

        while (h-- != 0) {
            int             width = w;
            const uint16_t* s     = src_ptr;
            uint16_t*       d     = dst_ptr;

            do {
                uint16x8_t s0, s1;
                load_u16_8x2(s, 1, &s0, &s1);

                uint16x8_t sum = vmulq_u16(s0, f0);
                sum            = vmlaq_u16(sum, s1, f1);
                sum            = vrshrq_n_u16(sum, FILTER_BITS - 3);
                sum            = vminq_u16(sum, max);

                vst1q_u16(d, sum);

                s += 8;
                d += 8;
                width -= 8;
            } while (width != 0);
            src_ptr += src_stride;
            dst_ptr += dst_stride;
        }
    }
}

void avm_highbd_convolve8_horiz_neon(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                     const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                     int w, int h, int bd) {
    if (x_step_q4 != 16 || (w != 4 && (w & 7)) || h < 4) {
        avm_highbd_convolve8_horiz_c(
            src, src_stride, dst, dst_stride, filter_x, x_step_q4, filter_y, y_step_q4, w, h, bd);
        return;
    }

    assert(w == 4 || !(w & 7));
    assert(h >= 4);
    (void)filter_y;
    (void)y_step_q4;

    src -= SUBPEL_TAPS / 2 - 1;

    const int filter_taps = get_filter_taps_convolve8(filter_x);

    if (filter_taps == 2) {
        highbd_convolve8_horiz_2tap_neon(src + 3, src_stride, dst, dst_stride, filter_x, w, h, bd);
    } else if (filter_taps == 4) {
        highbd_convolve_horiz_4tap_neon(src + 2, src_stride, dst, dst_stride, filter_x, w, h, bd);
    } else {
        highbd_convolve_horiz_8tap_neon(src, src_stride, dst, dst_stride, filter_x, w, h, bd);
    }
}

static void highbd_convolve_vert_8tap_neon(const uint16_t* src_ptr, ptrdiff_t src_stride, uint16_t* dst_ptr,
                                           ptrdiff_t dst_stride, const int16_t* y_filter_ptr, int w, int h, int bd) {
    assert(w >= 4 && h >= 4);
    const int16x8_t y_filter = vld1q_s16(y_filter_ptr);

    if (w == 4) {
        const uint16x4_t max = vdup_n_u16((1 << bd) - 1);
        const int16_t*   s   = (const int16_t*)src_ptr;
        uint16_t*        d   = dst_ptr;

        int16x4_t s0, s1, s2, s3, s4, s5, s6;
        load_s16_4x7(s, src_stride, &s0, &s1, &s2, &s3, &s4, &s5, &s6);
        s += 7 * src_stride;

        do {
            int16x4_t s7, s8, s9, s10;
            load_s16_4x4(s, src_stride, &s7, &s8, &s9, &s10);

            uint16x4_t d0 = highbd_convolve8_4(s0, s1, s2, s3, s4, s5, s6, s7, y_filter, max);
            uint16x4_t d1 = highbd_convolve8_4(s1, s2, s3, s4, s5, s6, s7, s8, y_filter, max);
            uint16x4_t d2 = highbd_convolve8_4(s2, s3, s4, s5, s6, s7, s8, s9, y_filter, max);
            uint16x4_t d3 = highbd_convolve8_4(s3, s4, s5, s6, s7, s8, s9, s10, y_filter, max);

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
        } while (h >= 4);

        while (h-- != 0) {
            int16x4_t s7 = vld1_s16(s);

            uint16x4_t d0 = highbd_convolve8_4(s0, s1, s2, s3, s4, s5, s6, s7, y_filter, max);
            vst1_u16(d, d0);

            s0 = s1;
            s1 = s2;
            s2 = s3;
            s3 = s4;
            s4 = s5;
            s5 = s6;
            s6 = s7;

            s += src_stride;
            d += dst_stride;
        }
    } else {
        // Filter values are even, so halve them to keep the 8-tap filter edge product sum in 16 bits.
        const int16x8_t  half_filter = vshrq_n_s16(y_filter, 1);
        const uint16x8_t max         = vdupq_n_u16((1 << bd) - 1);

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

                uint16x8_t d0 = highbd_convolve8_8(s0, s1, s2, s3, s4, s5, s6, s7, half_filter, max);
                uint16x8_t d1 = highbd_convolve8_8(s1, s2, s3, s4, s5, s6, s7, s8, half_filter, max);
                uint16x8_t d2 = highbd_convolve8_8(s2, s3, s4, s5, s6, s7, s8, s9, half_filter, max);
                uint16x8_t d3 = highbd_convolve8_8(s3, s4, s5, s6, s7, s8, s9, s10, half_filter, max);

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
            } while (height >= 4);

            while (height-- != 0) {
                int16x8_t s7 = vld1q_s16(s);

                uint16x8_t d0 = highbd_convolve8_8(s0, s1, s2, s3, s4, s5, s6, s7, half_filter, max);
                vst1q_u16(d, d0);

                s0 = s1;
                s1 = s2;
                s2 = s3;
                s3 = s4;
                s4 = s5;
                s5 = s6;
                s6 = s7;

                s += src_stride;
                d += dst_stride;
            }
            src_ptr += 8;
            dst_ptr += 8;
            w -= 8;
        } while (w > 0);
    }
}

static inline void highbd_convolve8_vert_4tap_neon(const uint16_t* src_ptr, ptrdiff_t src_stride, uint16_t* dst_ptr,
                                                   ptrdiff_t dst_stride, const int16_t* y_filter_ptr, int w, int h,
                                                   int bd) {
    assert(w >= 4 && h >= 4);
    const int16x4_t y_filter = vld1_s16(y_filter_ptr + 2);

    if (w == 4) {
        const uint16x4_t max = vdup_n_u16((1 << bd) - 1);
        const int16_t*   s   = (const int16_t*)src_ptr;
        uint16_t*        d   = dst_ptr;

        int16x4_t s0, s1, s2;
        load_s16_4x3(s, src_stride, &s0, &s1, &s2);
        s += 3 * src_stride;

        do {
            int16x4_t s3, s4, s5, s6;
            load_s16_4x4(s, src_stride, &s3, &s4, &s5, &s6);

            uint16x4_t d0 = highbd_convolve4_4(s0, s1, s2, s3, y_filter, max);
            uint16x4_t d1 = highbd_convolve4_4(s1, s2, s3, s4, y_filter, max);
            uint16x4_t d2 = highbd_convolve4_4(s2, s3, s4, s5, y_filter, max);
            uint16x4_t d3 = highbd_convolve4_4(s3, s4, s5, s6, y_filter, max);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s0 = s4;
            s1 = s5;
            s2 = s6;

            s += 4 * src_stride;
            d += 4 * dst_stride;
            h -= 4;
        } while (h >= 4);

        while (h-- != 0) {
            int16x4_t s3 = vld1_s16(s);

            uint16x4_t d0 = highbd_convolve4_4(s0, s1, s2, s3, y_filter, max);
            vst1_u16(d, d0);

            s0 = s1;
            s1 = s2;
            s2 = s3;

            s += src_stride;
            d += dst_stride;
        }
    } else {
        const uint16x8_t max = vdupq_n_u16((1 << bd) - 1);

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

                uint16x8_t d0 = highbd_convolve4_8(s0, s1, s2, s3, y_filter, max);
                uint16x8_t d1 = highbd_convolve4_8(s1, s2, s3, s4, y_filter, max);
                uint16x8_t d2 = highbd_convolve4_8(s2, s3, s4, s5, y_filter, max);
                uint16x8_t d3 = highbd_convolve4_8(s3, s4, s5, s6, y_filter, max);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s0 = s4;
                s1 = s5;
                s2 = s6;

                s += 4 * src_stride;
                d += 4 * dst_stride;
                height -= 4;
            } while (height >= 4);

            while (height-- != 0) {
                int16x8_t s3 = vld1q_s16(s);

                uint16x8_t d0 = highbd_convolve4_8(s0, s1, s2, s3, y_filter, max);
                vst1q_u16(d, d0);

                s0 = s1;
                s1 = s2;
                s2 = s3;

                s += src_stride;
                d += dst_stride;
            }
            src_ptr += 8;
            dst_ptr += 8;
            w -= 8;
        } while (w > 0);
    }
}

static inline void highbd_convolve8_vert_2tap_neon(const uint16_t* src_ptr, ptrdiff_t src_stride, uint16_t* dst_ptr,
                                                   ptrdiff_t dst_stride, const int16_t* x_filter_ptr, int w, int h,
                                                   int bd) {
    // Bilinear filter values are all positive and multiples of 8. Divide by 8 to reduce intermediate precision
    // requirements and allow the use of non widening multiply.
    const uint16x8_t f0 = vdupq_n_u16((uint16_t)x_filter_ptr[3] / 8);
    const uint16x8_t f1 = vdupq_n_u16((uint16_t)x_filter_ptr[4] / 8);

    const uint16x8_t max = vdupq_n_u16((1 << bd) - 1);

    if (w == 4) {
        do {
            uint16x8_t s0 = load_unaligned_u16_4x2(src_ptr + 0 * src_stride, (int)src_stride);
            uint16x8_t s1 = load_unaligned_u16_4x2(src_ptr + 1 * src_stride, (int)src_stride);
            uint16x8_t s2 = load_unaligned_u16_4x2(src_ptr + 2 * src_stride, (int)src_stride);
            uint16x8_t s3 = load_unaligned_u16_4x2(src_ptr + 3 * src_stride, (int)src_stride);

            uint16x8_t sum01 = vmulq_u16(s0, f0);
            sum01            = vmlaq_u16(sum01, s1, f1);
            uint16x8_t sum23 = vmulq_u16(s2, f0);
            sum23            = vmlaq_u16(sum23, s3, f1);

            // We divided filter taps by 8 so subtract 3 from right shift.
            sum01 = vrshrq_n_u16(sum01, FILTER_BITS - 3);
            sum23 = vrshrq_n_u16(sum23, FILTER_BITS - 3);

            sum01 = vminq_u16(sum01, max);
            sum23 = vminq_u16(sum23, max);

            store_u16x4_strided_x2(dst_ptr + 0 * dst_stride, (int)dst_stride, sum01);
            store_u16x4_strided_x2(dst_ptr + 2 * dst_stride, (int)dst_stride, sum23);

            src_ptr += 4 * src_stride;
            dst_ptr += 4 * dst_stride;
            h -= 4;
        } while (h >= 4);

        while (h-- != 0) {
            uint16x4_t s0 = vld1_u16(src_ptr + 0 * src_stride);
            uint16x4_t s1 = vld1_u16(src_ptr + 1 * src_stride);

            uint16x4_t sum = vmul_u16(s0, vget_low_u16(f0));
            sum            = vmla_u16(sum, s1, vget_low_u16(f1));
            sum            = vrshr_n_u16(sum, FILTER_BITS - 3);
            sum            = vmin_u16(sum, vget_low_u16(max));

            vst1_u16(dst_ptr, sum);

            src_ptr += src_stride;
            dst_ptr += dst_stride;
        }
    } else {
        do {
            int             width = w;
            const uint16_t* s     = src_ptr;
            uint16_t*       d     = dst_ptr;

            do {
                uint16x8_t s0, s1, s2;
                load_u16_8x3(s, src_stride, &s0, &s1, &s2);

                uint16x8_t sum01 = vmulq_u16(s0, f0);
                sum01            = vmlaq_u16(sum01, s1, f1);
                uint16x8_t sum23 = vmulq_u16(s1, f0);
                sum23            = vmlaq_u16(sum23, s2, f1);

                // We divided filter taps by 8 so subtract 3 from right shift.
                sum01 = vrshrq_n_u16(sum01, FILTER_BITS - 3);
                sum23 = vrshrq_n_u16(sum23, FILTER_BITS - 3);

                sum01 = vminq_u16(sum01, max);
                sum23 = vminq_u16(sum23, max);

                vst1q_u16(d + 0 * dst_stride, sum01);
                vst1q_u16(d + 1 * dst_stride, sum23);

                s += 8;
                d += 8;
                width -= 8;
            } while (width != 0);
            src_ptr += 2 * src_stride;
            dst_ptr += 2 * dst_stride;
            h -= 2;
        } while (h >= 2);

        while (h-- != 0) {
            int             width = w;
            const uint16_t* s     = src_ptr;
            uint16_t*       d     = dst_ptr;

            do {
                uint16x8_t s0, s1;
                load_u16_8x2(s, src_stride, &s0, &s1);

                uint16x8_t sum = vmulq_u16(s0, f0);
                sum            = vmlaq_u16(sum, s1, f1);
                sum            = vrshrq_n_u16(sum, FILTER_BITS - 3);
                sum            = vminq_u16(sum, max);

                vst1q_u16(d, sum);

                s += 8;
                d += 8;
                width -= 8;
            } while (width != 0);
            src_ptr += src_stride;
            dst_ptr += dst_stride;
        }
    }
}

void avm_highbd_convolve8_vert_neon(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                    const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                    int w, int h, int bd) {
    if (y_step_q4 != 16 || (w != 4 && (w & 7)) || h < 4) {
        avm_highbd_convolve8_vert_c(
            src, src_stride, dst, dst_stride, filter_x, x_step_q4, filter_y, y_step_q4, w, h, bd);
        return;
    }
    (void)filter_x;
    (void)x_step_q4;

    src -= (SUBPEL_TAPS / 2 - 1) * src_stride;

    const int filter_taps = get_filter_taps_convolve8(filter_y);

    if (filter_taps == 2) {
        highbd_convolve8_vert_2tap_neon(src + 3 * src_stride, src_stride, dst, dst_stride, filter_y, w, h, bd);
    } else if (filter_taps == 4) {
        highbd_convolve8_vert_4tap_neon(src + 2 * src_stride, src_stride, dst, dst_stride, filter_y, w, h, bd);
    } else {
        highbd_convolve_vert_8tap_neon(src, src_stride, dst, dst_stride, filter_y, w, h, bd);
    }
}
