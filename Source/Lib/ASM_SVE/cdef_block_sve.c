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
// SVE CDEF SIMD kernel.
#include <arm_neon.h>
#include "av2/common/cdef_block.h"
#include "common_dsp_rtcd.h" // av2_cdef_find_dir dispatch pointer
#include "avm_dsp/avm_simd.h"
#include "av2/common/cdef.h"
#include "mem_neon.h"
#include "neon_sve_bridge.h"
#define SIMD_FUNC(name) name##_sve
#include "av2/common/cdef_block_simd.h"
#include "cdef_block_neon.h"

static inline int16x8_t constrain16x8(int16x8_t a, int16x8_t b, int threshold, int adjdamp) {
    const svbool_t sv_diff_lt0 = svt_cmplt_s16(a, b);

    const uint16x8_t abs_diff           = vreinterpretq_u16_s16(vabdq_s16(a, b));
    const uint16x8_t shift_abs_diff     = vshlq_u16(abs_diff, vdupq_n_s16((int16_t)-adjdamp));
    const uint16x8_t thr_shift_abs_diff = vqsubq_u16(vdupq_n_u16((uint16_t)threshold), shift_abs_diff);
    const int16x8_t  min                = vreinterpretq_s16_u16(vminq_u16(abs_diff, thr_shift_abs_diff));

    return svt_neg_s16(sv_diff_lt0, min);
}

void av2_cdef_filter_16_0_sve(uint16_t* const dst16, int dstride, const uint16_t* in, int pri_strength,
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

void av2_cdef_filter_16_1_sve(uint16_t* const dst16, int dstride, const uint16_t* in, int pri_strength,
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

void av2_cdef_filter_16_2_sve(uint16_t* const dst16, int dstride, const uint16_t* in, int pri_strength,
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
