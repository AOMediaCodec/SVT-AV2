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
#include "highbd_convolve_sve.h"
#include "neon_sve_bridge.h"

static inline uint16x4_t highbd_convolve8_4_h(int16x8_t s[4], int16x8_t filter, uint16x4_t max) {
    int64x2_t sum[4];

    sum[0] = svt_sdotq_s16(vdupq_n_s64(0), s[0], filter);
    sum[1] = svt_sdotq_s16(vdupq_n_s64(0), s[1], filter);
    sum[2] = svt_sdotq_s16(vdupq_n_s64(0), s[2], filter);
    sum[3] = svt_sdotq_s16(vdupq_n_s64(0), s[3], filter);

    int64x2_t sum01 = vpaddq_s64(sum[0], sum[1]);
    int64x2_t sum23 = vpaddq_s64(sum[2], sum[3]);

    int32x4_t sum0123 = vcombine_s32(vmovn_s64(sum01), vmovn_s64(sum23));

    uint16x4_t res = vqrshrun_n_s32(sum0123, FILTER_BITS);
    return vmin_u16(res, max);
}

static inline uint16x8_t highbd_convolve8_8_h(int16x8_t s[8], int16x8_t filter, uint16x8_t max) {
    int64x2_t sum[8];

    sum[0] = svt_sdotq_s16(vdupq_n_s64(0), s[0], filter);
    sum[1] = svt_sdotq_s16(vdupq_n_s64(0), s[1], filter);
    sum[2] = svt_sdotq_s16(vdupq_n_s64(0), s[2], filter);
    sum[3] = svt_sdotq_s16(vdupq_n_s64(0), s[3], filter);
    sum[4] = svt_sdotq_s16(vdupq_n_s64(0), s[4], filter);
    sum[5] = svt_sdotq_s16(vdupq_n_s64(0), s[5], filter);
    sum[6] = svt_sdotq_s16(vdupq_n_s64(0), s[6], filter);
    sum[7] = svt_sdotq_s16(vdupq_n_s64(0), s[7], filter);

    int64x2_t sum01 = vpaddq_s64(sum[0], sum[1]);
    int64x2_t sum23 = vpaddq_s64(sum[2], sum[3]);
    int64x2_t sum45 = vpaddq_s64(sum[4], sum[5]);
    int64x2_t sum67 = vpaddq_s64(sum[6], sum[7]);

    int32x4_t sum0123 = vcombine_s32(vmovn_s64(sum01), vmovn_s64(sum23));
    int32x4_t sum4567 = vcombine_s32(vmovn_s64(sum45), vmovn_s64(sum67));

    uint16x8_t res = vcombine_u16(vqrshrun_n_s32(sum0123, FILTER_BITS), vqrshrun_n_s32(sum4567, FILTER_BITS));
    return vminq_u16(res, max);
}

static inline void highbd_convolve8_horiz_8tap_sve(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                                   ptrdiff_t dst_stride, const int16_t* filter_x, int width, int height,
                                                   int bd) {
    const int16x8_t filter = vld1q_s16(filter_x);

    if (width == 4) {
        const uint16x4_t max = vdup_n_u16((1 << bd) - 1);
        const int16_t*   s   = (const int16_t*)src;
        uint16_t*        d   = dst;

        do {
            int16x8_t s0[4], s1[4], s2[4], s3[4];
            load_s16_8x4(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3]);
            load_s16_8x4(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3]);
            load_s16_8x4(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3]);
            load_s16_8x4(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3]);

            uint16x4_t d0 = highbd_convolve8_4_h(s0, filter, max);
            uint16x4_t d1 = highbd_convolve8_4_h(s1, filter, max);
            uint16x4_t d2 = highbd_convolve8_4_h(s2, filter, max);
            uint16x4_t d3 = highbd_convolve8_4_h(s3, filter, max);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            d += 4 * dst_stride;
            height -= 4;
        } while (height >= 4);

        while (height-- != 0) {
            int16x8_t s0[4];
            load_s16_8x4(s, 1, &s0[0], &s0[1], &s0[2], &s0[3]);

            uint16x4_t d0 = highbd_convolve8_4_h(s0, filter, max);
            vst1_u16(d, d0);

            s += src_stride;
            d += dst_stride;
        }
    } else {
        const uint16x8_t max = vdupq_n_u16((1 << bd) - 1);

        do {
            const int16_t* s = (const int16_t*)src;
            uint16_t*      d = dst;
            int            w = width;

            do {
                int16x8_t s0[8], s1[8], s2[8], s3[8];
                load_s16_8x8(s + 0 * src_stride, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);
                load_s16_8x8(s + 1 * src_stride, 1, &s1[0], &s1[1], &s1[2], &s1[3], &s1[4], &s1[5], &s1[6], &s1[7]);
                load_s16_8x8(s + 2 * src_stride, 1, &s2[0], &s2[1], &s2[2], &s2[3], &s2[4], &s2[5], &s2[6], &s2[7]);
                load_s16_8x8(s + 3 * src_stride, 1, &s3[0], &s3[1], &s3[2], &s3[3], &s3[4], &s3[5], &s3[6], &s3[7]);

                uint16x8_t d0 = highbd_convolve8_8_h(s0, filter, max);
                uint16x8_t d1 = highbd_convolve8_8_h(s1, filter, max);
                uint16x8_t d2 = highbd_convolve8_8_h(s2, filter, max);
                uint16x8_t d3 = highbd_convolve8_8_h(s3, filter, max);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s += 8;
                d += 8;
                w -= 8;
            } while (w != 0);
            src += 4 * src_stride;
            dst += 4 * dst_stride;
            height -= 4;
        } while (height >= 4);

        while (height-- != 0) {
            const int16_t* s = (const int16_t*)src;
            uint16_t*      d = dst;
            int            w = width;

            do {
                int16x8_t s0[8];
                load_s16_8x8(s, 1, &s0[0], &s0[1], &s0[2], &s0[3], &s0[4], &s0[5], &s0[6], &s0[7]);

                uint16x8_t d0 = highbd_convolve8_8_h(s0, filter, max);
                vst1q_u16(d, d0);

                s += 8;
                d += 8;
                w -= 8;
            } while (w != 0);
            src += src_stride;
            dst += dst_stride;
        }
    }
}

static inline uint16x4_t highbd_convolve4_4_h(int16x8_t s, int16x8_t filter, uint16x8x2_t permute_tbl, uint16x4_t max) {
    int16x8_t permuted_samples0 = svt_tbl_s16(s, permute_tbl.val[0]);
    int16x8_t permuted_samples1 = svt_tbl_s16(s, permute_tbl.val[1]);

    int64x2_t sum0 = svt_svdot_lane_s16(vdupq_n_s64(0), permuted_samples0, filter, 0);
    int64x2_t sum1 = svt_svdot_lane_s16(vdupq_n_s64(0), permuted_samples1, filter, 0);

    int32x4_t  res_s32 = vcombine_s32(vmovn_s64(sum0), vmovn_s64(sum1));
    uint16x4_t res     = vqrshrun_n_s32(res_s32, FILTER_BITS);

    return vmin_u16(res, max);
}

static inline uint16x8_t highbd_convolve4_8_h(int16x8_t s[4], int16x8_t filter, uint16x8_t idx, uint16x8_t max) {
    int64x2_t sum04 = svt_svdot_lane_s16(vdupq_n_s64(0), s[0], filter, 0);
    int64x2_t sum15 = svt_svdot_lane_s16(vdupq_n_s64(0), s[1], filter, 0);
    int64x2_t sum26 = svt_svdot_lane_s16(vdupq_n_s64(0), s[2], filter, 0);
    int64x2_t sum37 = svt_svdot_lane_s16(vdupq_n_s64(0), s[3], filter, 0);

    int32x4_t res0 = vcombine_s32(vmovn_s64(sum04), vmovn_s64(sum15));
    int32x4_t res1 = vcombine_s32(vmovn_s64(sum26), vmovn_s64(sum37));

    uint16x8_t res = vcombine_u16(vqrshrun_n_s32(res0, FILTER_BITS), vqrshrun_n_s32(res1, FILTER_BITS));

    res = svt_tbl_u16(res, idx);

    return vminq_u16(res, max);
}

static inline void highbd_convolve8_horiz_4tap_sve(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst,
                                                   ptrdiff_t dst_stride, const int16_t* filter_x, int width, int height,
                                                   int bd) {
    const int16x8_t filter = vcombine_s16(vld1_s16(filter_x + 2), vdup_n_s16(0));

    if (width == 4) {
        const uint16x4_t max         = vdup_n_u16((1 << bd) - 1);
        uint16x8x2_t     permute_tbl = vld1q_u16_x2(svt_kHbdDotProdTbl);

        const int16_t* s = (const int16_t*)src;
        uint16_t*      d = dst;

        do {
            int16x8_t s0, s1, s2, s3;
            load_s16_8x4(s, src_stride, &s0, &s1, &s2, &s3);

            uint16x4_t d0 = highbd_convolve4_4_h(s0, filter, permute_tbl, max);
            uint16x4_t d1 = highbd_convolve4_4_h(s1, filter, permute_tbl, max);
            uint16x4_t d2 = highbd_convolve4_4_h(s2, filter, permute_tbl, max);
            uint16x4_t d3 = highbd_convolve4_4_h(s3, filter, permute_tbl, max);

            store_u16_4x4(d, dst_stride, d0, d1, d2, d3);

            s += 4 * src_stride;
            d += 4 * dst_stride;
            height -= 4;
        } while (height >= 4);

        while (height-- != 0) {
            int16x8_t s0 = vld1q_s16(s);

            uint16x4_t d0 = highbd_convolve4_4_h(s0, filter, permute_tbl, max);
            vst1_u16(d, d0);

            s += src_stride;
            d += dst_stride;
        }
    } else {
        const uint16x8_t max = vdupq_n_u16((1 << bd) - 1);
        uint16x8_t       idx = vld1q_u16(svt_kDeinterleaveTbl);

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

                uint16x8_t d0 = highbd_convolve4_8_h(s0, filter, idx, max);
                uint16x8_t d1 = highbd_convolve4_8_h(s1, filter, idx, max);
                uint16x8_t d2 = highbd_convolve4_8_h(s2, filter, idx, max);
                uint16x8_t d3 = highbd_convolve4_8_h(s3, filter, idx, max);

                store_u16_8x4(d, dst_stride, d0, d1, d2, d3);

                s += 8;
                d += 8;
                w -= 8;
            } while (w != 0);
            src += 4 * src_stride;
            dst += 4 * dst_stride;
            height -= 4;
        } while (height >= 4);

        while (height-- != 0) {
            const int16_t* s = (const int16_t*)src;
            uint16_t*      d = dst;
            int            w = width;

            do {
                int16x8_t s0[4];
                load_s16_8x4(s, 1, &s0[0], &s0[1], &s0[2], &s0[3]);

                uint16x8_t d0 = highbd_convolve4_8_h(s0, filter, idx, max);
                vst1q_u16(d, d0);

                s += 8;
                d += 8;
                w -= 8;
            } while (w != 0);
            src += src_stride;
            dst += dst_stride;
        }
    }
}

void avm_highbd_convolve8_horiz_sve(const uint16_t* src, ptrdiff_t src_stride, uint16_t* dst, ptrdiff_t dst_stride,
                                    const int16_t* filter_x, int x_step_q4, const int16_t* filter_y, int y_step_q4,
                                    int w, int h, int bd) {
    if (x_step_q4 != 16 || (w != 4 && (w & 7)) || h < 4) {
        avm_highbd_convolve8_horiz_c(
            src, src_stride, dst, dst_stride, filter_x, x_step_q4, filter_y, y_step_q4, w, h, bd);
        return;
    }
    (void)filter_y;
    (void)y_step_q4;

    src -= SUBPEL_TAPS / 2 - 1;

    const int filter_taps = get_filter_taps_convolve8(filter_x);

    if (filter_taps == 2) {
        highbd_convolve8_horiz_2tap_neon(src + 3, src_stride, dst, dst_stride, filter_x, w, h, bd);
    } else if (filter_taps == 4) {
        highbd_convolve8_horiz_4tap_sve(src + 2, src_stride, dst, dst_stride, filter_x, w, h, bd);
    } else {
        highbd_convolve8_horiz_8tap_sve(src, src_stride, dst, dst_stride, filter_x, w, h, bd);
    }
}
