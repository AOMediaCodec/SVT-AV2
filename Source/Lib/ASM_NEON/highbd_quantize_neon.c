/*
 * Copyright (c) 2022, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at www.aomedia.org/license/software. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at www.aomedia.org/license/patent.
 */

#include <arm_neon.h>
#include <assert.h>

#include "aom_dsp_rtcd.h"
#include "full_loop.h"
#include "mem_neon.h"
#include "sum_neon.h"

// Lane 0 holds the DC value, lanes 1..3 the AC value.
static inline int32x4_t dc_ac_s32(int32_t dc, int32_t ac) {
    return vsetq_lane_s32(dc, vdupq_n_s32(ac), 0);
}

// Smallest |coeff| that passes the dead zone of av2_highbd_quantize_fp_c():
// s1 * (|coeff| << (4 + log_scale)) >= s2 * dequant.
static inline int32_t fp_dead_zone(int32_t dequant, int log_scale, int boost) {
    const int64_t num = (int64_t)(boost ? 10 : 1) * dequant;
    const int64_t den = (int64_t)(boost ? 9 : 1) << (1 + log_scale + QUANT_TABLE_BITS);
    return num <= 0 ? 0 : (int32_t)((num + den - 1) / den);
}

// Quantizes 4 coefficients and returns the nonzero mask of abs_qcoeff. The quant
// product is unsigned 32x32->64 (|coeff| + round < 2^32, quant >= 0) and the
// dequant product signed 32x32->64, both truncated to 32 bits as in C.
static inline uint32x4_t quantize_fp_4(int32x4_t v_coeff, tran_low_t* qcoeff_ptr, tran_low_t* dqcoeff_ptr,
                                       int32x4_t v_thr, uint32x4_t v_round, uint32x4_t v_quant, int32x4_t v_dequant,
                                       const int log_scale) {
    const int32x4_t  v_sign = vshrq_n_s32(v_coeff, 31);
    const int32x4_t  v_abs  = vabsq_s32(v_coeff);
    const uint32x4_t v_pass = vcgeq_s32(v_abs, v_thr);
    const uint32x4_t v_tmp  = vaddq_u32(vreinterpretq_u32_s32(v_abs), v_round);

    const uint64x2_t v_p_lo = vmull_u32(vget_low_u32(v_tmp), vget_low_u32(v_quant));
    const uint64x2_t v_p_hi = vmull_high_u32(v_tmp, v_quant);
    uint32x4_t       v_aq;
    if (log_scale == 0) {
        v_aq = vshrn_high_n_u64(vshrn_n_u64(v_p_lo, 20), v_p_hi, 20);
    } else if (log_scale == 1) {
        v_aq = vshrn_high_n_u64(vshrn_n_u64(v_p_lo, 19), v_p_hi, 19);
    } else {
        v_aq = vshrn_high_n_u64(vshrn_n_u64(v_p_lo, 18), v_p_hi, 18);
    }
    const int32x4_t v_q = vreinterpretq_s32_u32(vandq_u32(v_aq, v_pass));

    const int64x2_t v_d_lo = vmull_s32(vget_low_s32(v_q), vget_low_s32(v_dequant));
    const int64x2_t v_d_hi = vmull_high_s32(v_q, v_dequant);
    int32x4_t       v_dq   = vrshrn_high_n_s64(vrshrn_n_s64(v_d_lo, QUANT_TABLE_BITS), v_d_hi, QUANT_TABLE_BITS);
    if (log_scale == 1) {
        v_dq = vshrq_n_s32(v_dq, 1);
    } else if (log_scale == 2) {
        v_dq = vshrq_n_s32(v_dq, 2);
    }

    vst1q_s32(qcoeff_ptr, vsubq_s32(veorq_s32(v_q, v_sign), v_sign));
    vst1q_s32(dqcoeff_ptr, vsubq_s32(veorq_s32(v_dq, v_sign), v_sign));
    return vtstq_s32(v_q, v_q);
}

static inline void highbd_quantize_fp_neon(const tran_low_t* coeff_ptr, intptr_t n_coeffs, const int32_t* round_ptr,
                                           const int32_t* quant_ptr, tran_low_t* qcoeff_ptr, tran_low_t* dqcoeff_ptr,
                                           const int32_t* dequant_ptr, uint16_t* eob_ptr, const int16_t* iscan,
                                           const int log_scale, int boost) {
    const int32_t rnd_dc = ROUND_POWER_OF_TWO(round_ptr[0], log_scale);
    const int32_t rnd_ac = ROUND_POWER_OF_TWO(round_ptr[1], log_scale);
    const int32_t thr_dc = fp_dead_zone(dequant_ptr[0], log_scale, boost);
    const int32_t thr_ac = fp_dead_zone(dequant_ptr[1], log_scale, boost);

    const int32x4_t  v_thr_ac     = vdupq_n_s32(thr_ac);
    const uint32x4_t v_round_ac   = vdupq_n_u32((uint32_t)rnd_ac);
    const uint32x4_t v_quant_ac   = vdupq_n_u32((uint32_t)quant_ptr[1]);
    const int32x4_t  v_dequant_ac = vdupq_n_s32(dequant_ptr[1]);

    // The first group carries the DC constants in lane 0.
    int32x4_t  v_thr     = dc_ac_s32(thr_dc, thr_ac);
    uint32x4_t v_round   = vreinterpretq_u32_s32(dc_ac_s32(rnd_dc, rnd_ac));
    uint32x4_t v_quant   = vreinterpretq_u32_s32(dc_ac_s32(quant_ptr[0], quant_ptr[1]));
    int32x4_t  v_dequant = dc_ac_s32(dequant_ptr[0], dequant_ptr[1]);
    int16x8_t  v_eobmax  = vdupq_n_s16(-1);

    intptr_t i = 0;
    do {
        const int32x4_t  v_coeff0 = vld1q_s32(coeff_ptr + i);
        const int32x4_t  v_coeff1 = vld1q_s32(coeff_ptr + i + 4);
        const uint32x4_t v_any    = vorrq_u32(vcgeq_s32(vabsq_s32(v_coeff0), v_thr),
                                              vcgeq_s32(vabsq_s32(v_coeff1), v_thr_ac));
        if (vmaxvq_u32(v_any) == 0) {
            // All 8 coefficients are in the dead zone.
            const int32x4_t zero = vdupq_n_s32(0);
            vst1q_s32(qcoeff_ptr + i, zero);
            vst1q_s32(qcoeff_ptr + i + 4, zero);
            vst1q_s32(dqcoeff_ptr + i, zero);
            vst1q_s32(dqcoeff_ptr + i + 4, zero);
        } else {
            const uint32x4_t v_nz0 = quantize_fp_4(
                v_coeff0, qcoeff_ptr + i, dqcoeff_ptr + i, v_thr, v_round, v_quant, v_dequant, log_scale);
            const uint32x4_t v_nz1 = quantize_fp_4(v_coeff1,
                                                   qcoeff_ptr + i + 4,
                                                   dqcoeff_ptr + i + 4,
                                                   v_thr_ac,
                                                   v_round_ac,
                                                   v_quant_ac,
                                                   v_dequant_ac,
                                                   log_scale);
            const uint16x8_t v_nz  = vcombine_u16(vmovn_u32(v_nz0), vmovn_u32(v_nz1));
            const int16x8_t  v_isc = vbslq_s16(v_nz, vld1q_s16(iscan + i), vdupq_n_s16(-1));
            v_eobmax               = vmaxq_s16(v_eobmax, v_isc);
        }
        v_thr     = v_thr_ac;
        v_round   = v_round_ac;
        v_quant   = v_quant_ac;
        v_dequant = v_dequant_ac;
        i += 8;
    } while (i < n_coeffs);

    *eob_ptr = (uint16_t)(vmaxvq_s16(v_eobmax) + 1);
}

// Raster-order version of av2_highbd_quantize_fp_c(); the eob is taken from
// iscan, so scan[0..n_coeffs-1] must be a permutation of 0..n_coeffs-1.
void av2_highbd_quantize_fp_neon(const tran_low_t* coeff_ptr, intptr_t n_coeffs, const int32_t* zbin_ptr,
                                 const int32_t* round_ptr, const int32_t* quant_ptr, const int32_t* quant_shift_ptr,
                                 tran_low_t* qcoeff_ptr, tran_low_t* dqcoeff_ptr, const int32_t* dequant_ptr,
                                 uint16_t* eob_ptr, const int16_t* scan, const int16_t* iscan, int16_t log_scale,
                                 int use_tcq_deadzone_boost) {
    (void)zbin_ptr;
    (void)quant_shift_ptr;
    (void)scan;
    const int boost = use_tcq_deadzone_boost == 1;
    switch (log_scale) {
    case 0:
        highbd_quantize_fp_neon(
            coeff_ptr, n_coeffs, round_ptr, quant_ptr, qcoeff_ptr, dqcoeff_ptr, dequant_ptr, eob_ptr, iscan, 0, boost);
        break;
    case 1:
        highbd_quantize_fp_neon(
            coeff_ptr, n_coeffs, round_ptr, quant_ptr, qcoeff_ptr, dqcoeff_ptr, dequant_ptr, eob_ptr, iscan, 1, boost);
        break;
    default:
        assert(log_scale == 2);
        highbd_quantize_fp_neon(
            coeff_ptr, n_coeffs, round_ptr, quant_ptr, qcoeff_ptr, dqcoeff_ptr, dequant_ptr, eob_ptr, iscan, 2, boost);
        break;
    }
}
