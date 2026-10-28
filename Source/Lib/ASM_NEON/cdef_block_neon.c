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
// NEON CDEF SIMD kernel.
#include <arm_neon.h>
#include "av2/common/cdef_block.h"
#include "common_dsp_rtcd.h" // av2_cdef_find_dir dispatch pointer
#include "avm_dsp/avm_simd.h"
#include "mem_neon.h"
#define SIMD_FUNC(name) name##_neon
#include "av2/common/cdef_block_simd.h"
#include "cdef_block_neon.h"

static inline int16x8_t constrain16x8(int16x8_t a, int16x8_t b, int threshold, int adjdamp) {
    const uint16x8_t abs_diff = vreinterpretq_u16_s16(vabdq_s16(a, b));

    const uint16x8_t shift_abs_diff     = vshlq_u16(abs_diff, vdupq_n_s16((int16_t)-adjdamp));
    const uint16x8_t thr_shift_abs_diff = vqsubq_u16(vdupq_n_u16((uint16_t)threshold), shift_abs_diff);
    const int16x8_t  constrained        = vreinterpretq_s16_u16(vminq_u16(abs_diff, thr_shift_abs_diff));
    const int16x8_t  diff               = vsubq_s16(a, b);

    return vmaxq_s16(vnegq_s16(constrained), vminq_s16(diff, constrained));
}

void av2_cdef_filter_16_0_neon(uint16_t* const dst16, int dstride, const uint16_t* in, int pri_strength,
                               int sec_strength, int dir, int pri_damping, int sec_damping, int coeff_shift,
                               int block_width, int block_height) {
    if (block_width == 8) {
        filter_block_8xh(dst16,
                         dstride,
                         in,
                         pri_strength,
                         sec_strength,
                         dir,
                         pri_damping,
                         sec_damping,
                         coeff_shift,
                         block_height,
                         /*enable_primary=*/1,
                         /*enable_secondary=*/1);

    } else {
        filter_block_4xh(dst16,
                         dstride,
                         in,
                         pri_strength,
                         sec_strength,
                         dir,
                         pri_damping,
                         sec_damping,
                         coeff_shift,
                         block_height,
                         /*enable_primary=*/1,
                         /*enable_secondary=*/1);
    }
}

void av2_cdef_filter_16_1_neon(uint16_t* const dst16, int dstride, const uint16_t* in, int pri_strength,
                               int sec_strength, int dir, int pri_damping, int sec_damping, int coeff_shift,
                               int block_width, int block_height) {
    if (block_width == 8) {
        filter_block_8xh(dst16,
                         dstride,
                         in,
                         pri_strength,
                         sec_strength,
                         dir,
                         pri_damping,
                         sec_damping,
                         coeff_shift,
                         block_height,
                         /*enable_primary=*/1,
                         /*enable_secondary=*/0);

    } else {
        filter_block_4xh(dst16,
                         dstride,
                         in,
                         pri_strength,
                         sec_strength,
                         dir,
                         pri_damping,
                         sec_damping,
                         coeff_shift,
                         block_height,
                         /*enable_primary=*/1,
                         /*enable_secondary=*/0);
    }
}

void av2_cdef_filter_16_2_neon(uint16_t* const dst16, int dstride, const uint16_t* in, int pri_strength,
                               int sec_strength, int dir, int pri_damping, int sec_damping, int coeff_shift,
                               int block_width, int block_height) {
    if (block_width == 8) {
        filter_block_8xh(dst16,
                         dstride,
                         in,
                         pri_strength,
                         sec_strength,
                         dir,
                         pri_damping,
                         sec_damping,
                         coeff_shift,
                         block_height,
                         /*enable_primary=*/0,
                         /*enable_secondary=*/1);

    } else {
        filter_block_4xh(dst16,
                         dstride,
                         in,
                         pri_strength,
                         sec_strength,
                         dir,
                         pri_damping,
                         sec_damping,
                         coeff_shift,
                         block_height,
                         /*enable_primary=*/0,
                         /*enable_secondary=*/1);
    }
}

void av2_cdef_filter_16_3_neon(uint16_t* dst16, int dstride, const uint16_t* in, int pri_strength, int sec_strength,
                               int dir, int pri_damping, int sec_damping, int coeff_shift, int block_width,
                               int block_height) {
    (void)pri_strength;
    (void)sec_strength;
    (void)dir;
    (void)pri_damping;
    (void)sec_damping;
    (void)coeff_shift;

    if (block_width == 8) {
        do {
            const uint16x8_t row0 = vld1q_u16(in + 0 * CDEF_BSTRIDE);
            const uint16x8_t row1 = vld1q_u16(in + 1 * CDEF_BSTRIDE);
            const uint16x8_t row2 = vld1q_u16(in + 2 * CDEF_BSTRIDE);
            const uint16x8_t row3 = vld1q_u16(in + 3 * CDEF_BSTRIDE);
            vst1q_u16(dst16 + 0 * dstride, row0);
            vst1q_u16(dst16 + 1 * dstride, row1);
            vst1q_u16(dst16 + 2 * dstride, row2);
            vst1q_u16(dst16 + 3 * dstride, row3);

            in += 4 * CDEF_BSTRIDE;
            dst16 += 4 * dstride;
            block_height -= 4;
        } while (block_height != 0);

    } else {
        do {
            const uint16x4_t row0 = vld1_u16(in + 0 * CDEF_BSTRIDE);
            const uint16x4_t row1 = vld1_u16(in + 1 * CDEF_BSTRIDE);
            const uint16x4_t row2 = vld1_u16(in + 2 * CDEF_BSTRIDE);
            const uint16x4_t row3 = vld1_u16(in + 3 * CDEF_BSTRIDE);
            vst1_u16(dst16 + 0 * dstride, row0);
            vst1_u16(dst16 + 1 * dstride, row1);
            vst1_u16(dst16 + 2 * dstride, row2);
            vst1_u16(dst16 + 3 * dstride, row3);

            in += 4 * CDEF_BSTRIDE;
            dst16 += 4 * dstride;
            block_height -= 4;
        } while (block_height != 0);
    }
}

/* Direction search for two 8x8 blocks. */
void av2_cdef_find_dir_dual_neon(const uint16_t* img1, const uint16_t* img2, int stride, int32_t* var_out_1st,
                                 int32_t* var_out_2nd, int coeff_shift, int* out_dir_1st_8x8, int* out_dir_2nd_8x8) {
    // Process first 8x8.
    *out_dir_1st_8x8 = av2_cdef_find_dir(img1, stride, var_out_1st, coeff_shift);

    // Process second 8x8.
    *out_dir_2nd_8x8 = av2_cdef_find_dir(img2, stride, var_out_2nd, coeff_shift);
}
