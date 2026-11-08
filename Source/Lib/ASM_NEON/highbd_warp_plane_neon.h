/*
 * Copyright (c) 2023, Alliance for Open Media. All rights reserved.
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at www.aomedia.org/license/software. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at www.aomedia.org/license/patent.
 */
#ifndef HIGHBD_WARP_PLANE_NEON_H_
#define HIGHBD_WARP_PLANE_NEON_H_

#include <arm_neon.h>
#include <assert.h>
#include <stdbool.h>

#include "definitions.h"
#include "mem_neon.h"
#include "sum_neon.h"
#include "warped_motion.h"

static AOM_FORCE_INLINE int32x4_t vertical_filter_4x1_f1(const int16x8_t* tmp, int sy);

static AOM_FORCE_INLINE int32x4x2_t vertical_filter_8x1_f1(const int16x8_t* tmp, int sy);

static AOM_FORCE_INLINE int32x4_t vertical_filter_4x1_f4(const int16x8_t* tmp, int sy, int gamma);

static AOM_FORCE_INLINE int32x4x2_t vertical_filter_8x1_f8(const int16x8_t* tmp, int sy, int gamma);

static AOM_FORCE_INLINE int16x8_t load_filters_1(int ofs) {
    const int ofs0 = ROUND_POWER_OF_TWO(ofs, WARPEDDIFF_PREC_BITS);

    const int16_t* base = (int16_t*)svt_aom_warped_filter + WARPEDPIXEL_PREC_SHIFTS * 8;
    return vld1q_s16(base + ofs0 * 8);
}

static AOM_FORCE_INLINE void load_filters_4(int16x8_t out[], int ofs, int stride) {
    const int ofs0 = ROUND_POWER_OF_TWO(ofs + stride * 0, WARPEDDIFF_PREC_BITS);
    const int ofs1 = ROUND_POWER_OF_TWO(ofs + stride * 1, WARPEDDIFF_PREC_BITS);
    const int ofs2 = ROUND_POWER_OF_TWO(ofs + stride * 2, WARPEDDIFF_PREC_BITS);
    const int ofs3 = ROUND_POWER_OF_TWO(ofs + stride * 3, WARPEDDIFF_PREC_BITS);

    const int16_t* base = (int16_t*)svt_aom_warped_filter + WARPEDPIXEL_PREC_SHIFTS * 8;
    out[0]              = vld1q_s16(base + ofs0 * 8);
    out[1]              = vld1q_s16(base + ofs1 * 8);
    out[2]              = vld1q_s16(base + ofs2 * 8);
    out[3]              = vld1q_s16(base + ofs3 * 8);
}

static AOM_FORCE_INLINE void load_filters_8(int16x8_t out[], int ofs, int stride) {
    const int ofs0 = ROUND_POWER_OF_TWO(ofs + stride * 0, WARPEDDIFF_PREC_BITS);
    const int ofs1 = ROUND_POWER_OF_TWO(ofs + stride * 1, WARPEDDIFF_PREC_BITS);
    const int ofs2 = ROUND_POWER_OF_TWO(ofs + stride * 2, WARPEDDIFF_PREC_BITS);
    const int ofs3 = ROUND_POWER_OF_TWO(ofs + stride * 3, WARPEDDIFF_PREC_BITS);
    const int ofs4 = ROUND_POWER_OF_TWO(ofs + stride * 4, WARPEDDIFF_PREC_BITS);
    const int ofs5 = ROUND_POWER_OF_TWO(ofs + stride * 5, WARPEDDIFF_PREC_BITS);
    const int ofs6 = ROUND_POWER_OF_TWO(ofs + stride * 6, WARPEDDIFF_PREC_BITS);
    const int ofs7 = ROUND_POWER_OF_TWO(ofs + stride * 7, WARPEDDIFF_PREC_BITS);

    const int16_t* base = (int16_t*)svt_aom_warped_filter + WARPEDPIXEL_PREC_SHIFTS * 8;
    out[0]              = vld1q_s16(base + ofs0 * 8);
    out[1]              = vld1q_s16(base + ofs1 * 8);
    out[2]              = vld1q_s16(base + ofs2 * 8);
    out[3]              = vld1q_s16(base + ofs3 * 8);
    out[4]              = vld1q_s16(base + ofs4 * 8);
    out[5]              = vld1q_s16(base + ofs5 * 8);
    out[6]              = vld1q_s16(base + ofs6 * 8);
    out[7]              = vld1q_s16(base + ofs7 * 8);
}

static AOM_FORCE_INLINE uint16x4_t clip_pixel_highbd_vec(int32x4_t val, int bd) {
    const int limit = (1 << bd) - 1;
    return vqmovun_s32(vminq_s32(val, vdupq_n_s32(limit)));
}

static AOM_FORCE_INLINE void highbd_vertical_filter_4x1_f4(uint16_t* pred, int p_stride, int bd, uint16_t* dst,
                                                           int dst_stride, bool is_compound, bool do_average,
                                                           bool use_dist_wtd_comp_avg, int fwd, int bwd, int16_t gamma,
                                                           const int16x8_t* tmp, int i, int sy, int j) {
    int32x4_t sum0 = gamma == 0 ? vertical_filter_4x1_f1(tmp, sy) : vertical_filter_4x1_f4(tmp, sy, gamma);

    const int offset_bits_vert = bd + 2 * FILTER_BITS - ROUND0_BITS;

    sum0 = vaddq_s32(sum0, vdupq_n_s32(1 << offset_bits_vert));

    uint16_t* dst16 = &pred[i * p_stride + j];

    if (!is_compound) {
        sum0 = vrshrq_n_s32(sum0, 2 * FILTER_BITS - ROUND0_BITS);

        const int res_sub_const = (1 << (bd - 1)) + (1 << bd);
        sum0                    = vsubq_s32(sum0, vdupq_n_s32(res_sub_const));
        uint16x4_t res0         = clip_pixel_highbd_vec(sum0, bd);
        vst1_u16(dst16, res0);
        return;
    }

    sum0 = vrshrq_n_s32(sum0, COMPOUND_ROUND1_BITS);

    uint16_t* p = &dst[i * dst_stride + j];

    if (!do_average) {
        vst1_u16(p, vqmovun_s32(sum0));
        return;
    }

    uint16x4_t p0     = vld1_u16(p);
    int32x4_t  p_vec0 = vreinterpretq_s32_u32(vmovl_u16(p0));
    if (use_dist_wtd_comp_avg) {
        p_vec0 = vmulq_n_s32(p_vec0, fwd);
        p_vec0 = vmlaq_n_s32(p_vec0, sum0, bwd);
        p_vec0 = vshrq_n_s32(p_vec0, DIST_PRECISION_BITS);
    } else {
        p_vec0 = vhaddq_s32(p_vec0, sum0);
    }

    const int offset_bits   = bd + 2 * FILTER_BITS - ROUND0_BITS;
    const int res_sub_const = (1 << (offset_bits - COMPOUND_ROUND1_BITS)) +
        (1 << (offset_bits - COMPOUND_ROUND1_BITS - 1));

    p_vec0          = vsubq_s32(p_vec0, vdupq_n_s32(res_sub_const));
    p_vec0          = vrshrq_n_s32(p_vec0, 2 * FILTER_BITS - ROUND0_BITS - COMPOUND_ROUND1_BITS);
    uint16x4_t res0 = clip_pixel_highbd_vec(p_vec0, bd);
    vst1_u16(dst16, res0);
}

static AOM_FORCE_INLINE void highbd_vertical_filter_8x1_f8(uint16_t* pred, int p_stride, int bd, uint16_t* dst,
                                                           int dst_stride, bool is_compound, bool do_average,
                                                           bool use_dist_wtd_comp_avg, int fwd, int bwd, int16_t gamma,
                                                           const int16x8_t* tmp, int i, int sy, int j) {
    int32x4x2_t sums = gamma == 0 ? vertical_filter_8x1_f1(tmp, sy) : vertical_filter_8x1_f8(tmp, sy, gamma);
    int32x4_t   sum0 = sums.val[0];
    int32x4_t   sum1 = sums.val[1];

    const int offset_bits_vert = bd + 2 * FILTER_BITS - ROUND0_BITS;

    sum0 = vaddq_s32(sum0, vdupq_n_s32(1 << offset_bits_vert));
    sum1 = vaddq_s32(sum1, vdupq_n_s32(1 << offset_bits_vert));

    uint16_t* dst16 = &pred[i * p_stride + j];

    if (!is_compound) {
        sum0 = vrshrq_n_s32(sum0, 2 * FILTER_BITS - ROUND0_BITS);
        sum1 = vrshrq_n_s32(sum1, 2 * FILTER_BITS - ROUND0_BITS);

        const int res_sub_const = (1 << (bd - 1)) + (1 << bd);
        sum0                    = vsubq_s32(sum0, vdupq_n_s32(res_sub_const));
        sum1                    = vsubq_s32(sum1, vdupq_n_s32(res_sub_const));
        uint16x4_t res0         = clip_pixel_highbd_vec(sum0, bd);
        uint16x4_t res1         = clip_pixel_highbd_vec(sum1, bd);
        vst1_u16(dst16, res0);
        vst1_u16(dst16 + 4, res1);
        return;
    }

    sum0 = vrshrq_n_s32(sum0, COMPOUND_ROUND1_BITS);
    sum1 = vrshrq_n_s32(sum1, COMPOUND_ROUND1_BITS);

    uint16_t* p = &dst[i * dst_stride + j];

    if (!do_average) {
        vst1_u16(p, vqmovun_s32(sum0));
        vst1_u16(p + 4, vqmovun_s32(sum1));
        return;
    }

    uint16x8_t p0     = vld1q_u16(p);
    int32x4_t  p_vec0 = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(p0)));
    int32x4_t  p_vec1 = vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(p0)));
    if (use_dist_wtd_comp_avg) {
        p_vec0 = vmulq_n_s32(p_vec0, fwd);
        p_vec1 = vmulq_n_s32(p_vec1, fwd);
        p_vec0 = vmlaq_n_s32(p_vec0, sum0, bwd);
        p_vec1 = vmlaq_n_s32(p_vec1, sum1, bwd);
        p_vec0 = vshrq_n_s32(p_vec0, DIST_PRECISION_BITS);
        p_vec1 = vshrq_n_s32(p_vec1, DIST_PRECISION_BITS);
    } else {
        p_vec0 = vhaddq_s32(p_vec0, sum0);
        p_vec1 = vhaddq_s32(p_vec1, sum1);
    }

    const int offset_bits   = bd + 2 * FILTER_BITS - ROUND0_BITS;
    const int res_sub_const = (1 << (offset_bits - COMPOUND_ROUND1_BITS)) +
        (1 << (offset_bits - COMPOUND_ROUND1_BITS - 1));

    p_vec0 = vsubq_s32(p_vec0, vdupq_n_s32(res_sub_const));
    p_vec1 = vsubq_s32(p_vec1, vdupq_n_s32(res_sub_const));

    p_vec0          = vrshrq_n_s32(p_vec0, 2 * FILTER_BITS - ROUND0_BITS - COMPOUND_ROUND1_BITS);
    p_vec1          = vrshrq_n_s32(p_vec1, 2 * FILTER_BITS - ROUND0_BITS - COMPOUND_ROUND1_BITS);
    uint16x4_t res0 = clip_pixel_highbd_vec(p_vec0, bd);
    uint16x4_t res1 = clip_pixel_highbd_vec(p_vec1, bd);
    vst1_u16(dst16, res0);
    vst1_u16(dst16 + 4, res1);
}

static AOM_FORCE_INLINE void warp_affine_vertical(uint16_t* pred, int p_width, int p_height, int p_stride, int bd,
                                                  uint16_t* dst, int dst_stride, bool is_compound, bool do_average,
                                                  bool use_dist_wtd_comp_avg, int fwd, int bwd, int16_t gamma,
                                                  int16_t delta, const int16x8_t* tmp, int i, int sy4, int j) {
    int limit_height = p_height > 4 ? 8 : 4;

    if (p_width > 4) {
        // p_width == 8
        for (int k = 0; k < limit_height; ++k) {
            int sy = sy4 + delta * k;
            highbd_vertical_filter_8x1_f8(pred,
                                          p_stride,
                                          bd,
                                          dst,
                                          dst_stride,
                                          is_compound,
                                          do_average,
                                          use_dist_wtd_comp_avg,
                                          fwd,
                                          bwd,
                                          gamma,
                                          tmp + k,
                                          i + k,
                                          sy,
                                          j);
        }
    } else {
        // p_width == 4
        for (int k = 0; k < limit_height; ++k) {
            int sy = sy4 + delta * k;
            highbd_vertical_filter_4x1_f4(pred,
                                          p_stride,
                                          bd,
                                          dst,
                                          dst_stride,
                                          is_compound,
                                          do_average,
                                          use_dist_wtd_comp_avg,
                                          fwd,
                                          bwd,
                                          gamma,
                                          tmp + k,
                                          i + k,
                                          sy,
                                          j);
        }
    }
}

#endif // HIGHBD_WARP_PLANE_NEON_H_
