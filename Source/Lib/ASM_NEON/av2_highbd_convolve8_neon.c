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

#include "av2_highbd_convolve8_neon.h"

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
