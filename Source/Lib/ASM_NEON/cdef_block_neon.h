/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#ifndef CDEF_BLOCK_NEON_H_
#define CDEF_BLOCK_NEON_H_

#include <arm_neon.h>
#include <stdint.h>

#include "av2/common/cdef_block.h"
#include "avm_dsp/avm_simd.h"
#include "mem_neon.h"

static inline int16x8_t constrain16x8(int16x8_t a, int16x8_t b, int threshold, int adjdamp);

static AOM_FORCE_INLINE void update_clipping_bounds_r2_n4(const int16x8_t neighbors[2][4],
                                                          int16x8_t inv_cdef_very_large, int16x8_t* max_r0,
                                                          int16x8_t* max_r1, int16x8_t* min_r0, int16x8_t* min_r1) {
    int16x8_t max0_r0 = vmaxq_s16(vandq_s16(neighbors[0][0], inv_cdef_very_large),
                                  vandq_s16(neighbors[0][1], inv_cdef_very_large));
    int16x8_t max0_r1 = vmaxq_s16(vandq_s16(neighbors[1][0], inv_cdef_very_large),
                                  vandq_s16(neighbors[1][1], inv_cdef_very_large));
    int16x8_t max1_r0 = vmaxq_s16(vandq_s16(neighbors[0][2], inv_cdef_very_large),
                                  vandq_s16(neighbors[0][3], inv_cdef_very_large));
    int16x8_t max1_r1 = vmaxq_s16(vandq_s16(neighbors[1][2], inv_cdef_very_large),
                                  vandq_s16(neighbors[1][3], inv_cdef_very_large));

    int16x8_t min0_r0 = vminq_s16(neighbors[0][0], neighbors[0][1]);
    int16x8_t min0_r1 = vminq_s16(neighbors[1][0], neighbors[1][1]);
    int16x8_t min1_r0 = vminq_s16(neighbors[0][2], neighbors[0][3]);
    int16x8_t min1_r1 = vminq_s16(neighbors[1][2], neighbors[1][3]);

    *max_r0 = vmaxq_s16(*max_r0, vmaxq_s16(max0_r0, max1_r0));
    *max_r1 = vmaxq_s16(*max_r1, vmaxq_s16(max0_r1, max1_r1));
    *min_r0 = vminq_s16(*min_r0, vminq_s16(min0_r0, min1_r0));
    *min_r1 = vminq_s16(*min_r1, vminq_s16(min0_r1, min1_r1));
}

static AOM_FORCE_INLINE void accumulate_primary_r2_n4(const int16x8_t neighbors[2][4], int16x8_t in_r0, int16x8_t in_r1,
                                                      int strength, int damping, const int* taps, int16x8_t sum[4]) {
    int16x8_t c[2][4];
    c[0][0] = constrain16x8(neighbors[0][0], in_r0, strength, damping);
    c[1][0] = constrain16x8(neighbors[1][0], in_r1, strength, damping);
    c[0][1] = constrain16x8(neighbors[0][1], in_r0, strength, damping);
    c[1][1] = constrain16x8(neighbors[1][1], in_r1, strength, damping);
    c[0][2] = constrain16x8(neighbors[0][2], in_r0, strength, damping);
    c[1][2] = constrain16x8(neighbors[1][2], in_r1, strength, damping);
    c[0][3] = constrain16x8(neighbors[0][3], in_r0, strength, damping);
    c[1][3] = constrain16x8(neighbors[1][3], in_r1, strength, damping);

    c[0][0] = vaddq_s16(c[0][0], c[0][2]);
    c[1][0] = vaddq_s16(c[1][0], c[1][2]);
    c[0][1] = vaddq_s16(c[0][1], c[0][3]);
    c[1][1] = vaddq_s16(c[1][1], c[1][3]);

    sum[0] = vmlaq_n_s16(sum[0], c[0][0], taps[0]);
    sum[1] = vmlaq_n_s16(sum[1], c[1][0], taps[0]);
    sum[2] = vmlaq_n_s16(sum[2], c[0][1], taps[1]);
    sum[3] = vmlaq_n_s16(sum[3], c[1][1], taps[1]);
}

static AOM_FORCE_INLINE void accumulate_secondary_r2_n4(const int16x8_t neighbors[2][4], int16x8_t in_r0,
                                                        int16x8_t in_r1, int strength, int damping, int16x8_t sum[4]) {
    int16x8_t c[2][4];
    c[0][0] = constrain16x8(neighbors[0][0], in_r0, strength, damping);
    c[1][0] = constrain16x8(neighbors[1][0], in_r1, strength, damping);
    c[0][1] = constrain16x8(neighbors[0][1], in_r0, strength, damping);
    c[1][1] = constrain16x8(neighbors[1][1], in_r1, strength, damping);
    c[0][2] = constrain16x8(neighbors[0][2], in_r0, strength, damping);
    c[1][2] = constrain16x8(neighbors[1][2], in_r1, strength, damping);
    c[0][3] = constrain16x8(neighbors[0][3], in_r0, strength, damping);
    c[1][3] = constrain16x8(neighbors[1][3], in_r1, strength, damping);

    c[0][0] = vaddq_s16(c[0][0], c[0][2]);
    c[1][0] = vaddq_s16(c[1][0], c[1][2]);
    c[0][1] = vaddq_s16(c[0][1], c[0][3]);
    c[1][1] = vaddq_s16(c[1][1], c[1][3]);

    sum[0] = vmlaq_n_s16(sum[0], c[0][0], 2);
    sum[1] = vmlaq_n_s16(sum[1], c[1][0], 2);
    sum[2] = vaddq_s16(sum[2], c[0][1]);
    sum[3] = vaddq_s16(sum[3], c[1][1]);
}

static AOM_FORCE_INLINE void filter_block_8xh(uint16_t* dst, int dstride, const uint16_t* in, int pri_strength,
                                              int sec_strength, int dir, int pri_damping, int sec_damping,
                                              int coeff_shift, int height, int enable_primary, int enable_secondary) {
    const int  clipping_required = enable_primary && enable_secondary;
    const int* pri_taps          = av2_cdef_pri_taps[(pri_strength >> coeff_shift) & 1];

    const int16x8_t inv_cdef_very_large = vdupq_n_s16(~CDEF_VERY_LARGE);

    const int pri_d0 = av2_cdef_directions[dir][0];
    const int pri_d1 = av2_cdef_directions[dir][1];
    const int sec_d0 = av2_cdef_directions[dir + 2][0];
    const int sec_d1 = av2_cdef_directions[dir + 2][1];
    const int sec_d2 = av2_cdef_directions[dir - 2][0];
    const int sec_d3 = av2_cdef_directions[dir - 2][1];

    if (enable_primary && pri_strength) {
        pri_damping = AVMMAX(0, pri_damping - get_msb(pri_strength));
    }
    if (enable_secondary && sec_strength) {
        sec_damping = AVMMAX(0, sec_damping - get_msb(sec_strength));
    }

    do {
        int16x8_t in_r0;
        int16x8_t in_r1;
        load_s16_8x2((const int16_t*)in, CDEF_BSTRIDE, &in_r0, &in_r1);
        int16x8_t max_r0 = in_r0;
        int16x8_t max_r1 = in_r1;
        int16x8_t min_r0 = in_r0;
        int16x8_t min_r1 = in_r1;

        int16x8_t sum[4] = {};

        if (enable_primary) {
            int16x8_t pri[2][4];
            load_s16_8x2((const int16_t*)(in + pri_d0), CDEF_BSTRIDE, &pri[0][0], &pri[1][0]);
            load_s16_8x2((const int16_t*)(in + pri_d1), CDEF_BSTRIDE, &pri[0][1], &pri[1][1]);
            load_s16_8x2((const int16_t*)(in - pri_d0), CDEF_BSTRIDE, &pri[0][2], &pri[1][2]);
            load_s16_8x2((const int16_t*)(in - pri_d1), CDEF_BSTRIDE, &pri[0][3], &pri[1][3]);
            if (clipping_required) {
                update_clipping_bounds_r2_n4(pri, inv_cdef_very_large, &max_r0, &max_r1, &min_r0, &min_r1);
            }
            accumulate_primary_r2_n4(pri, in_r0, in_r1, pri_strength, pri_damping, pri_taps, sum);
        }

        if (enable_secondary) {
            int16x8_t sec0[2][4];
            load_s16_8x2((const int16_t*)(in + sec_d0), CDEF_BSTRIDE, &sec0[0][0], &sec0[1][0]);
            load_s16_8x2((const int16_t*)(in + sec_d1), CDEF_BSTRIDE, &sec0[0][1], &sec0[1][1]);
            load_s16_8x2((const int16_t*)(in + sec_d2), CDEF_BSTRIDE, &sec0[0][2], &sec0[1][2]);
            load_s16_8x2((const int16_t*)(in + sec_d3), CDEF_BSTRIDE, &sec0[0][3], &sec0[1][3]);
            if (clipping_required) {
                update_clipping_bounds_r2_n4(sec0, inv_cdef_very_large, &max_r0, &max_r1, &min_r0, &min_r1);
            }
            accumulate_secondary_r2_n4(sec0, in_r0, in_r1, sec_strength, sec_damping, sum);

            int16x8_t sec1[2][4];
            load_s16_8x2((const int16_t*)(in - sec_d0), CDEF_BSTRIDE, &sec1[0][0], &sec1[1][0]);
            load_s16_8x2((const int16_t*)(in - sec_d1), CDEF_BSTRIDE, &sec1[0][1], &sec1[1][1]);
            load_s16_8x2((const int16_t*)(in - sec_d2), CDEF_BSTRIDE, &sec1[0][2], &sec1[1][2]);
            load_s16_8x2((const int16_t*)(in - sec_d3), CDEF_BSTRIDE, &sec1[0][3], &sec1[1][3]);
            if (clipping_required) {
                update_clipping_bounds_r2_n4(sec1, inv_cdef_very_large, &max_r0, &max_r1, &min_r0, &min_r1);
            }
            accumulate_secondary_r2_n4(sec1, in_r0, in_r1, sec_strength, sec_damping, sum);
        }

        int16x8_t sum_r0 = vaddq_s16(sum[0], sum[2]);
        int16x8_t sum_r1 = vaddq_s16(sum[1], sum[3]);
        int16x8_t res0   = vaddq_s16(vaddq_s16(sum_r0, vdupq_n_s16(8)), vreinterpretq_s16_u16(vcltzq_s16(sum_r0)));
        int16x8_t res1   = vaddq_s16(vaddq_s16(sum_r1, vdupq_n_s16(8)), vreinterpretq_s16_u16(vcltzq_s16(sum_r1)));
        res0             = vshrq_n_s16(res0, 4);
        res1             = vshrq_n_s16(res1, 4);
        res0             = vaddq_s16(res0, in_r0);
        res1             = vaddq_s16(res1, in_r1);

        if (clipping_required) {
            res0 = vminq_s16(max_r0, res0);
            res1 = vminq_s16(max_r1, res1);
            res0 = vmaxq_s16(min_r0, res0);
            res1 = vmaxq_s16(min_r1, res1);
        }

        vst1q_u16(dst, vreinterpretq_u16_s16(res0));
        vst1q_u16(dst + dstride, vreinterpretq_u16_s16(res1));
        in += 2 * CDEF_BSTRIDE;
        dst += 2 * dstride;
        height -= 2;
    } while (height != 0);
}

static AOM_FORCE_INLINE void filter_block_4xh(uint16_t* dst, int dstride, const uint16_t* in, int pri_strength,
                                              int sec_strength, int dir, int pri_damping, int sec_damping,
                                              int coeff_shift, int height, int enable_primary, int enable_secondary) {
    const int  clipping_required = enable_primary && enable_secondary;
    const int* pri_taps          = av2_cdef_pri_taps[(pri_strength >> coeff_shift) & 1];

    const int16x8_t inv_cdef_very_large = vdupq_n_s16(~CDEF_VERY_LARGE);

    const int pri_d0 = av2_cdef_directions[dir][0];
    const int pri_d1 = av2_cdef_directions[dir][1];
    const int sec_d0 = av2_cdef_directions[dir + 2][0];
    const int sec_d1 = av2_cdef_directions[dir + 2][1];
    const int sec_d2 = av2_cdef_directions[dir - 2][0];
    const int sec_d3 = av2_cdef_directions[dir - 2][1];

    if (enable_primary && pri_strength) {
        pri_damping = AVMMAX(0, pri_damping - get_msb(pri_strength));
    }
    if (enable_secondary && sec_strength) {
        sec_damping = AVMMAX(0, sec_damping - get_msb(sec_strength));
    }

    do {
        int16x8_t in01    = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE, CDEF_BSTRIDE));
        int16x8_t in23    = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE, CDEF_BSTRIDE));
        int16x8_t max_r01 = in01;
        int16x8_t max_r23 = in23;
        int16x8_t min_r01 = in01;
        int16x8_t min_r23 = in23;

        int16x8_t sum[4] = {};

        if (enable_primary) {
            int16x8_t pri[2][4];
            pri[0][0] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE + pri_d0, CDEF_BSTRIDE));
            pri[1][0] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE + pri_d0, CDEF_BSTRIDE));
            pri[0][1] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE + pri_d1, CDEF_BSTRIDE));
            pri[1][1] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE + pri_d1, CDEF_BSTRIDE));
            pri[0][2] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE - pri_d0, CDEF_BSTRIDE));
            pri[1][2] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE - pri_d0, CDEF_BSTRIDE));
            pri[0][3] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE - pri_d1, CDEF_BSTRIDE));
            pri[1][3] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE - pri_d1, CDEF_BSTRIDE));

            if (clipping_required) {
                update_clipping_bounds_r2_n4(pri, inv_cdef_very_large, &max_r01, &max_r23, &min_r01, &min_r23);
            }
            accumulate_primary_r2_n4(pri, in01, in23, pri_strength, pri_damping, pri_taps, sum);
        }

        if (enable_secondary) {
            int16x8_t sec0[2][4];
            sec0[0][0] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE + sec_d0, CDEF_BSTRIDE));
            sec0[1][0] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE + sec_d0, CDEF_BSTRIDE));
            sec0[0][1] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE + sec_d1, CDEF_BSTRIDE));
            sec0[1][1] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE + sec_d1, CDEF_BSTRIDE));
            sec0[0][2] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE + sec_d2, CDEF_BSTRIDE));
            sec0[1][2] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE + sec_d2, CDEF_BSTRIDE));
            sec0[0][3] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE + sec_d3, CDEF_BSTRIDE));
            sec0[1][3] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE + sec_d3, CDEF_BSTRIDE));

            if (clipping_required) {
                update_clipping_bounds_r2_n4(sec0, inv_cdef_very_large, &max_r01, &max_r23, &min_r01, &min_r23);
            }
            accumulate_secondary_r2_n4(sec0, in01, in23, sec_strength, sec_damping, sum);

            int16x8_t sec1[2][4];
            sec1[0][0] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE - sec_d0, CDEF_BSTRIDE));
            sec1[1][0] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE - sec_d0, CDEF_BSTRIDE));
            sec1[0][1] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE - sec_d1, CDEF_BSTRIDE));
            sec1[1][1] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE - sec_d1, CDEF_BSTRIDE));
            sec1[0][2] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE - sec_d2, CDEF_BSTRIDE));
            sec1[1][2] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE - sec_d2, CDEF_BSTRIDE));
            sec1[0][3] = vreinterpretq_s16_u16(load_u16_4x2(in + 0 * CDEF_BSTRIDE - sec_d3, CDEF_BSTRIDE));
            sec1[1][3] = vreinterpretq_s16_u16(load_u16_4x2(in + 2 * CDEF_BSTRIDE - sec_d3, CDEF_BSTRIDE));

            if (clipping_required) {
                update_clipping_bounds_r2_n4(sec1, inv_cdef_very_large, &max_r01, &max_r23, &min_r01, &min_r23);
            }
            accumulate_secondary_r2_n4(sec1, in01, in23, sec_strength, sec_damping, sum);
        }

        int16x8_t sum_rows01 = vaddq_s16(sum[0], sum[2]);
        int16x8_t sum_rows23 = vaddq_s16(sum[1], sum[3]);
        int16x8_t res01      = vaddq_s16(vaddq_s16(sum_rows01, vdupq_n_s16(8)),
                                         vreinterpretq_s16_u16(vcltzq_s16(sum_rows01)));
        int16x8_t res23      = vaddq_s16(vaddq_s16(sum_rows23, vdupq_n_s16(8)),
                                         vreinterpretq_s16_u16(vcltzq_s16(sum_rows23)));
        res01                = vshrq_n_s16(res01, 4);
        res23                = vshrq_n_s16(res23, 4);
        res01                = vaddq_s16(res01, in01);
        res23                = vaddq_s16(res23, in23);

        if (clipping_required) {
            res01 = vminq_s16(max_r01, res01);
            res23 = vminq_s16(max_r23, res23);
            res01 = vmaxq_s16(min_r01, res01);
            res23 = vmaxq_s16(min_r23, res23);
        }

        store_u16x4_strided_x2(dst + 0 * dstride, dstride, vreinterpretq_u16_s16(res01));
        store_u16x4_strided_x2(dst + 2 * dstride, dstride, vreinterpretq_u16_s16(res23));

        in += 4 * CDEF_BSTRIDE;
        dst += 4 * dstride;
        height -= 4;
    } while (height != 0);
}

#endif // CDEF_BLOCK_NEON_H_
