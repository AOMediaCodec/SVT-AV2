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

// NEON TCQ trellis loop (AArch64), same output as
// av2_trellis_loop_diagonal_st8_c(). The state decision is branchless (64-bit
// lane compares and selects), rates stay in registers from the cost lookup to
// the decision, cost tables are gathered with TBL, the per-coefficient state
// update works from registers, and the per-diagonal context update handles two
// positions per vector.
#include <arm_neon.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "avm/avm_integer.h"
#include "av2/common/av2_common_int.h"
#include "av2/common/quant_common.h"
#include "av2/encoder/trellis_quant.h"
#include "av2/encoder/rd.h"
#include "mem_neon.h"

static const int8_t kStateId[8] = {0, 1, 2, 3, 4, 5, 6, 7};

// clang-format off
// Store twice the length.
static const uint8_t kGolombHrLength[256] = {
   0,  0,  0,  0,  4,  4,  4,  4,  4,  4,  4,  4,  6,  6,  6,  6,
   6,  6,  6,  6,  8,  8,  8,  8,  8,  8,  8,  8, 10, 10, 10, 10,
  10, 10, 10, 10, 12, 12, 12, 12, 12, 12, 12, 12, 16, 16, 16, 16,
  16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 20, 20, 20, 20,
  20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
  20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
  24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
  24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
  24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
  24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 28, 28, 28, 28,
  28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
  28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
  28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
  28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
  28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
  28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28,
};

// Place the length in byte 1 to apply the cost scale of 512.
static const int8_t kGolombShuf[64] = {
  -1, 0, -1, -1,  -1, 2, -1, -1,  -1, 0, -1, -1,  -1, 2, -1, -1,
  -1, 3, -1, -1,  -1, 1, -1, -1,  -1, 3, -1, -1,  -1, 1, -1, -1,
  -1, 2, -1, -1,  -1, 0, -1, -1,  -1, 2, -1, -1,  -1, 0, -1, -1,
  -1, 1, -1, -1,  -1, 3, -1, -1,  -1, 1, -1, -1,  -1, 3, -1, -1
};

// Byte offsets for Q0 states (0, 1, 4, 5) and Q1 states (2, 3, 6, 7).
static const uint8_t kZeroCostByteOffsets[16] = {
   0,  1,  0,  1,
  16, 17, 16, 17,
   0,  1,  0,  1,
  16, 17, 16, 17,
};

static const uint8_t kPermAbsLevel0033[16] = {
   0,  1,  2,  3,
   0,  1,  2,  3,
  12, 13, 14, 15,
  12, 13, 14, 15,
};

static const uint8_t kPermAbsLevel2211[16] = {
  8,  9, 10, 11,
  8,  9, 10, 11,
  4,  5,  6,  7,
  4,  5,  6,  7,
};

static const uint8_t kPermAbsLevel02xx[16] = {
    0,   1,   2,   3,
    8,   9,  10,  11,
  255, 255, 255, 255,
  255, 255, 255, 255,
};

static const uint8_t  kPermRate0257[16] = {
   0,  1,  2,  3,
   8,  9, 10, 11,
  20, 21, 22, 23,
  28, 29, 30, 31
};

static const uint8_t  kPermRate3164[16] = {
  12, 13, 14, 15,
   4,  5,  6,  7,
  24, 25, 26, 27,
  16, 17, 18, 19,
};

static const uint8_t kExtractRate[16] = {
   8,  9, 10, 11, // prev[i].rate
  24, 25, 26, 27, // prev[i + 1].rate
  40, 41, 42, 43, // prev[i + 2].rate
  56, 57, 58, 59, // prev[i + 3].rate
};

static const uint8_t kExtractLevel[16] = {
   0,  1,  8,  9,
  20, 21, 28, 29,
   4,  5, 12, 13,
  16, 17, 24, 25,
};

static const uint8_t kExtractPrevId[8] = {
  3, 11, 23, 31, 7, 15, 19, 27,
};
// clang-format on

static AVM_FORCE_INLINE int get_dqv(const int32_t* dequant, int coeff_idx, const qm_val_t* iqmatrix) {
    int dqv = dequant[!!coeff_idx];
    if (iqmatrix != NULL) {
        dqv = ((iqmatrix[coeff_idx] * dqv) + (1 << (AVM_QM_BITS - 1))) >> AVM_QM_BITS;
    }
    return dqv;
}

static AVM_FORCE_INLINE int get_diag_ctx_neon(int lf, int blk_pos, int scan_pos, int bwl) {
    int diag_ctx;
    if (lf) {
        diag_ctx = get_nz_map_ctx_from_stats_lf(0, blk_pos, bwl, TX_CLASS_2D);
        if (scan_pos > 0) {
            diag_ctx += 7 << 8;
        }
    } else {
        diag_ctx = get_nz_map_ctx_from_stats(0, blk_pos, bwl, TX_CLASS_2D, 0);
    }
    return diag_ctx;
}

// Same qIdx as av2_pre_quant_c(): one below the rounded-down quantized value,
// clamped to [1, INT16_MAX].
static AVM_FORCE_INLINE int32_t get_qidx(tran_low_t tqc, const int32_t* quant, int scan_pos, int log_scale) {
    const int     shift = 16 - log_scale + QUANT_FP_BITS;
    const int32_t add   = -((2 << shift) >> 1);
    const int64_t q     = ((int64_t)abs(tqc) * quant[scan_pos != 0] + add) >> shift;
    return (int32_t)AVMMAX(1, AVMMIN(INT16_MAX, q));
}

// Distortion change of the four trellis candidates, as av2_pre_quant_c()
// computes them: candidate qc = qIdx..qIdx + 3 goes to slot qc & 3, with level
// (qc + 1) >> 1. deltaDist[] is stored pre-shifted by RDDIV_BITS.
static AVM_FORCE_INLINE void quant_candidates(tran_low_t tqc, prequant_t* pq, int32_t qIdx, int dqv, int log_scale,
                                              int64x2_t* d01_out, int64x2_t* d23_out, uint32x4_t* lvl_out) {
    const int32x4_t slot = vcombine_s32(vcreate_s32(0x100000000ULL), vcreate_s32(0x300000002ULL));
    const int32x4_t q    = vdupq_n_s32(qIdx);
    const int32x4_t qc   = vaddq_s32(q, vandq_s32(vsubq_s32(slot, q), vdupq_n_s32(3)));
    pq->qIdx             = qIdx;
    const int32x4_t lvl  = vshrq_n_s32(vaddq_s32(qc, vdupq_n_s32(1)), 1);
    vst1q_s32(pq->absLevel, lvl);
    *lvl_out = vreinterpretq_u32_s32(lvl);

    // dq = (tran_low_t)ROUND_POWER_OF_TWO_64(qc * dqv, QUANT_TABLE_BITS) >> log_scale
    const int32x2_t dqv_lo = vdup_n_s32(dqv);
    const int32x4_t dqv_q  = vdupq_n_s32(dqv);
    int32x4_t       dq = vcombine_s32(vmovn_s64(vrshrq_n_s64(vmull_s32(vget_low_s32(qc), dqv_lo), QUANT_TABLE_BITS)),
                                      vmovn_s64(vrshrq_n_s64(vmull_high_s32(qc, dqv_q), QUANT_TABLE_BITS)));
    dq                 = vshlq_s32(dq, vdupq_n_s32(-log_scale));

    // get_coeff_dist(abs, dq, log_scale - 1) - get_coeff_dist(abs, 0, log_scale - 1)
    const int32_t   abs_tqc = abs(tqc);
    const int32x4_t diff    = vshlq_s32(vsubq_s32(vdupq_n_s32(abs_tqc), dq), vdupq_n_s32(log_scale - 1));
    const int32x2_t a       = vdup_n_s32(abs_tqc << (log_scale - 1));
    const int64x2_t dist0   = vmull_s32(a, a);
    const int64x2_t d01     = vsubq_s64(vmull_s32(vget_low_s32(diff), vget_low_s32(diff)), dist0);
    const int64x2_t d23     = vsubq_s64(vmull_high_s32(diff, diff), dist0);
    *d01_out                = vshlq_n_s64(d01, RDDIV_BITS);
    *d23_out                = vshlq_n_s64(d23, RDDIV_BITS);
}

// get_adaptive_hr_length(hr, 0) inlined: ctx 0 gives a truncated Rice code with
// m = 1 and cmax = 5, then exp-Golomb of order 2.
static AVM_FORCE_INLINE int hr_length(int hr) {
    return (hr >> 1) < 5 ? (hr >> 1) + 2 : 5 + get_exp_golomb_length(hr - 10, 2);
}

// High-range (Golomb) part of a level's cost, as get_br_cost_tcq() and
// get_br_lf_cost_tcq() add it: only once the low range is saturated.
static AVM_FORCE_INLINE uint32_t golomb_cost(int level, int lf) {
    if (get_low_range(level, lf) < COEFF_BASE_RANGE - 1) {
        return 0;
    }
    return av2_cost_literal(hr_length(get_high_range(level, lf)));
}

// Cost of a nonzero level at the 2D luma DC position (get_coeff_cost_general()
// with limits set), for the base costs of its context. The low-range part is
// get_br_lf_cost_tcq() with its Golomb term inlined.
static AVM_FORCE_INLINE uint32_t dc_level_cost(int base_cost, const int* lps, int level, int sign_cost) {
    int cost = base_cost + sign_cost;
    if (level > LF_NUM_BASE_LEVELS) {
        cost += lps[get_low_range(level, 1)] + (int)golomb_cost(level, 1);
    }
    return (uint32_t)cost;
}

static inline int8x8_t map_state(int8x8_t prev_st, int8x8_t state) {
    return vqtbx1_s8(vdup_n_s8(-1), vcombine_s8(prev_st, vdup_n_s8(0)), vreinterpret_u8_s8(state));
}

static AVM_FORCE_INLINE void update_diag_ctx(tcq_ctx_t* tcq_ctx, uint8x8_t orig_st, int row, int col, int bwl) {
    int diag      = row + col;
    int idx_start = col;
    int idx_end   = AVMMIN(diag + 1, 1 << bwl);
    int idx0      = AVMMAX(idx_start - 2, 0);

    int                 max2       = diag < 6 ? 5 : 3;
    static const int8_t max_tbl[4] = {0, 8, 6, 4};
    int                 base_max   = max_tbl[AVMMIN(diag, 3)];

    const uint8x16_t max2_vecq     = vdupq_n_u8(max2);
    const uint8x16_t base_max_vecq = vdupq_n_u8(base_max);
    const uint8x8_t  max2_vec      = vget_low_u8(max2_vecq);
    const uint8x8_t  base_max_vec  = vget_low_u8(base_max_vecq);

    const uint8x16_t orig_stq = vcombine_u8(orig_st, vorr_u8(orig_st, vdup_n_u8(8)));

    int8x8_t  cur_st1 = vld1_s8(tcq_ctx->prev_st[idx0]);
    uint8x8_t lev0    = vld1_u8(tcq_ctx->lev_new[idx0]);
    uint8x8_t lev1    = vld1_u8(tcq_ctx->lev_new[idx0 + 1]);
    lev1              = vtbl1_u8(lev1, vreinterpret_u8_s8(cur_st1));
    uint8x16_t lev01  = vcombine_u8(lev0, lev1);

    int i = idx0;
    for (; i + 1 < idx_end; i += 2) {
        int8x8_t  prev_st1 = vld1_s8(tcq_ctx->prev_st[i + 1]);
        int8x8_t  cur_st2  = map_state(prev_st1, cur_st1);
        uint8x8_t lev2     = vld1_u8(tcq_ctx->lev_new[i + 2]);
        lev2               = vtbl1_u8(lev2, vreinterpret_u8_s8(cur_st2));

        int8x8_t  prev_st2 = vld1_s8(tcq_ctx->prev_st[i + 2]);
        int8x8_t  cur_st3  = map_state(prev_st2, cur_st2);
        uint8x8_t lev3     = vld1_u8(tcq_ctx->lev_new[i + 3]);
        lev3               = vtbl1_u8(lev3, vreinterpret_u8_s8(cur_st3));

        uint8x16_t lev12 = vcombine_u8(lev1, lev2);
        uint8x16_t lev23 = vcombine_u8(lev2, lev3);

        uint8x16_t base = vld1q_u8(tcq_ctx->mag_base[i]);
        uint8x16_t mid  = vld1q_u8(tcq_ctx->mag_mid[i]);

        base = vqtbl1q_u8(base, orig_stq);
        mid  = vqtbl1q_u8(mid, orig_stq);

        uint8x16_t lev01_max2 = vminq_u8(lev01, max2_vecq);
        uint8x16_t lev12_max2 = vminq_u8(lev12, max2_vecq);
        uint8x16_t lev23_max2 = vminq_u8(lev23, max2_vecq);
        uint8x16_t base_sum3  = vaddq_u8(lev01_max2, lev12_max2);

        uint8x16_t base_sum2;
        // base_sum2 can reuse the first two terms of base_sum3 unless max1
        // differs from max2, which only occurs for diag == 5, when max1 is 3
        // and max2 is 5.
        if (diag == 5) {
            uint8x16_t lev01_max1 = vminq_u8(lev01, vdupq_n_u8(3));
            uint8x16_t lev12_max1 = vminq_u8(lev12, vdupq_n_u8(3));
            base_sum2             = vaddq_u8(lev01_max1, lev12_max1);
        } else {
            base_sum2 = base_sum3;
        }

        base = vrhaddq_u8(base, base_sum2);
        base = vminq_u8(base, base_max_vecq);

        uint8x16_t mid_sum2 = vaddq_u8(lev01, lev12);
        mid                 = vrhaddq_u8(mid, mid_sum2);
        mid                 = vminq_u8(mid, vdupq_n_u8(6));

        uint8x16_t ctx = vsliq_n_u8(base, mid, 4);
        vst1q_u8(tcq_ctx->ctx[i], ctx);

        base_sum3 = vaddq_u8(base_sum3, lev23_max2);

        vst1q_u8(tcq_ctx->mag_base[i], base_sum3);
        vst1q_u8(tcq_ctx->mag_mid[i], lev12);

        cur_st1 = cur_st3;
        lev0    = lev2;
        lev1    = lev3;
        lev01   = lev23;
    }

    if (i < idx_end) {
        uint8x8_t base = vld1_u8(tcq_ctx->mag_base[i]);
        uint8x8_t mid  = vld1_u8(tcq_ctx->mag_mid[i]);

        base = vtbl1_u8(base, orig_st);
        mid  = vtbl1_u8(mid, orig_st);

        int8x8_t  prev_st1 = vld1_s8(tcq_ctx->prev_st[i + 1]);
        int8x8_t  cur_st2  = map_state(prev_st1, cur_st1);
        uint8x8_t lev2     = vld1_u8(tcq_ctx->lev_new[i + 2]);
        lev2               = vtbl1_u8(lev2, vreinterpret_u8_s8(cur_st2));

        uint8x8_t lev0_max2 = vmin_u8(lev0, max2_vec);
        uint8x8_t lev1_max2 = vmin_u8(lev1, max2_vec);
        uint8x8_t lev2_max2 = vmin_u8(lev2, max2_vec);
        uint8x8_t base_sum3 = vadd_u8(lev0_max2, lev1_max2);

        uint8x8_t base_sum2;
        // base_sum2 can reuse the first two terms of base_sum3 unless max1
        // differs from max2, which only occurs for diag == 5, when max1 is 3
        // and max2 is 5.
        if (diag == 5) {
            uint8x8_t lev0_max1 = vmin_u8(lev0, vdup_n_u8(3));
            uint8x8_t lev1_max1 = vmin_u8(lev1, vdup_n_u8(3));
            base_sum2           = vadd_u8(lev0_max1, lev1_max1);
        } else {
            base_sum2 = base_sum3;
        }

        base = vrhadd_u8(base, base_sum2);
        base = vmin_u8(base, base_max_vec);

        uint8x8_t mid_sum2 = vadd_u8(lev0, lev1);
        mid                = vrhadd_u8(mid, mid_sum2);
        mid                = vmin_u8(mid, vdup_n_u8(6));

        uint8x8_t ctx = vsli_n_u8(base, mid, 4);
        vst1_u8(tcq_ctx->ctx[i], ctx);

        base_sum3 = vadd_u8(base_sum3, lev2_max2);

        vst1_u8(tcq_ctx->mag_base[i], base_sum3);
        vst1_u8(tcq_ctx->mag_mid[i], lev1);
    }

    const int8x8_t state_id = vld1_s8(kStateId);
    vst1_s8(tcq_ctx->orig_st, state_id);
}

// Byte offsets of the two uint16 rates of state i inside a [ctx][TCQ_CTXS][2]
// table entry (8 bytes); state i uses quantizer tcq_quant(i) = (i >> 1) & 1.
static const uint8_t kPairOff[16] = {0, 1, 2, 3, 0, 1, 2, 3, 4, 5, 6, 7, 4, 5, 6, 7};
static const uint8_t kRep4Lo[16]  = {0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3};
static const uint8_t kRep4Hi[16]  = {4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7};
static const uint8_t kRep2[16]    = {0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7};
// uint16 zero-cost table: {Q0 entries 0-15, Q1 entries 0-15}, 2 bytes each.
static const uint8_t kZeroOff16[16] = {0, 1, 0, 1, 32, 33, 32, 33, 0, 1, 0, 1, 32, 33, 32, 33};

// rates[2 * i], rates[2 * i + 1] of state i = tbl[c_i][tcq_quant(i)][0..1],
// with c_i <= 7 and tbl pointing at the first context of the window.
static AVM_FORCE_INLINE void lookup_pairs(const uint16_t* tbl, uint8x8_t c, uint32x4_t r[4]) {
    const uint8x16x4_t t    = vld1q_u8_x4((const uint8_t*)tbl);
    const uint8x16_t   c8   = vcombine_u8(vshl_n_u8(c, 3), vdup_n_u8(0));
    const uint8x16_t   off  = vld1q_u8(kPairOff);
    const uint8x16_t   i_lo = vaddq_u8(vqtbl1q_u8(c8, vld1q_u8(kRep4Lo)), off);
    const uint8x16_t   i_hi = vaddq_u8(vqtbl1q_u8(c8, vld1q_u8(kRep4Hi)), off);
    const uint16x8_t   v_lo = vreinterpretq_u16_u8(vqtbl4q_u8(t, i_lo));
    const uint16x8_t   v_hi = vreinterpretq_u16_u8(vqtbl4q_u8(t, i_hi));
    r[0]                    = vmovl_u16(vget_low_u16(v_lo));
    r[1]                    = vmovl_high_u16(v_lo);
    r[2]                    = vmovl_u16(vget_low_u16(v_hi));
    r[3]                    = vmovl_high_u16(v_hi);
}

static AVM_FORCE_INLINE uint8x16x2_t load_zero_def(const LV_MAP_COEFF_COST* txb_costs, int bd) {
    const int32_t (*cost_zero)[SIG_COEF_CONTEXTS] = txb_costs->base_cost_zero;

    int32x4_t cost_zero_q0_0123 = vld1q_s32(cost_zero[0] + bd + 0);
    int32x4_t cost_zero_q0_4567 = vld1q_s32(cost_zero[0] + bd + 4);
    int32x4_t cost_zero_q1_0123 = vld1q_s32(cost_zero[1] + bd + 0);
    int32x4_t cost_zero_q1_4567 = vld1q_s32(cost_zero[1] + bd + 4);

    assert(vmaxvq_s32(vmaxq_s32(cost_zero_q0_0123, cost_zero_q0_4567)) <= UINT16_MAX &&
           vmaxvq_s32(vmaxq_s32(cost_zero_q1_0123, cost_zero_q1_4567)) <= UINT16_MAX &&
           "Zero-coefficient costs must fit in uint16_t");

    uint16x8_t cost_zero_q0    = vreinterpretq_u16_s32(cost_zero_q0_0123);
    cost_zero_q0               = vuzp1q_u16(cost_zero_q0, vreinterpretq_u16_s32(cost_zero_q0_4567));
    uint16x8_t cost_zero_q1    = vreinterpretq_u16_s32(cost_zero_q1_0123);
    cost_zero_q1               = vuzp1q_u16(cost_zero_q1, vreinterpretq_u16_s32(cost_zero_q1_4567));
    uint8x16x2_t cost_zero_q01 = {
        vreinterpretq_u8_u16(cost_zero_q0),
        vreinterpretq_u8_u16(cost_zero_q1),
    };
    return cost_zero_q01;
}

static AVM_FORCE_INLINE uint8x16x4_t load_zero_lf(const LV_MAP_COEFF_COST* txb_costs, int bd) {
    uint8x16x4_t t;
    t.val[0] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[0][bd]);
    t.val[1] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[0][bd + 8]);
    t.val[2] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[1][bd]);
    t.val[3] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[1][bd + 8]);
    return t;
}

// rate_zero[i] = base_cost_zero[tcq_quant(i)][bd + c_i], c_i <= 4.
static AVM_FORCE_INLINE void rate_zero_def(uint8x16x2_t zt, uint8x8_t c, uint32x4_t* rz0, uint32x4_t* rz1) {
    const uint8x16_t byte_offsets = vld1q_u8(kZeroCostByteOffsets);
    // Each cost is 2 bytes; multiply context indices by 2 to get byte offsets.
    const uint8x16_t coef_ctx_padded = vcombine_u8(vshl_n_u8(c, 1), vdup_n_u8(0));
    uint8x16_t       idx             = vzip1q_u8(coef_ctx_padded, coef_ctx_padded);
    idx                              = vaddq_u8(idx, byte_offsets);

    const uint16x8_t rate_zero = vreinterpretq_u16_u8(vqtbl2q_u8(zt, idx));

    *rz0 = vmovl_u16(vget_low_u16(rate_zero));
    *rz1 = vmovl_u16(vget_high_u16(rate_zero));
}

// rate_zero[i] = base_lf_cost_zero[tcq_quant(i)][bd + c_i], c_i <= 15.
static AVM_FORCE_INLINE void rate_zero_lf(uint8x16x4_t zt, uint8x8_t c, uint32x4_t* rz0, uint32x4_t* rz1) {
    const uint8x16_t c2  = vcombine_u8(vshl_n_u8(c, 1), vdup_n_u8(0));
    const uint8x16_t idx = vaddq_u8(vqtbl1q_u8(c2, vld1q_u8(kRep2)), vld1q_u8(kZeroOff16));
    const uint16x8_t z   = vreinterpretq_u16_u8(vqtbl4q_u8(zt, idx));
    *rz0                 = vmovl_u16(vget_low_u16(z));
    *rz1                 = vmovl_high_u16(z);
}

static AVM_FORCE_INLINE uint32x2_t load_rate_pair(const uint16_t* p) {
    return vget_low_u32(vmovl_u16(vreinterpret_u16_u32(vld1_lane_u32((const uint32_t*)p, vdup_n_u32(0), 0))));
}

#if (COEFF_BASE_RANGE & 1) == 0
#error "golomb_cost4() assumes an odd COEFF_BASE_RANGE (see get_low_range())"
#endif
// golomb_cost() of the four candidate levels at once: low range
// min(level, br_max) - (base_levels - 1) with br_max one lower for odd levels,
// high range h = (level - low - (base_levels - 1)) >> 1, and hr_length(h) =
// (h >> 1) + 2 below 10, else 4 + 2 * msb(h - 6).
static AVM_FORCE_INLINE uint32x4_t golomb_cost4(int32x4_t lvl, int lf) {
    const int        base_levels = lf ? 6 : 4;
    const int32x4_t  one         = vdupq_n_s32(1);
    const int32x4_t  br_max      = vsubq_s32(vdupq_n_s32(COEFF_BASE_RANGE + base_levels - 1), vandq_s32(lvl, one));
    const int32x4_t  low         = vsubq_s32(vminq_s32(lvl, br_max), vdupq_n_s32(base_levels - 1));
    const int32x4_t  h           = vshrq_n_s32(vsubq_s32(vsubq_s32(lvl, low), vdupq_n_s32(base_levels - 1)), 1);
    const int32x4_t  rice        = vaddq_s32(vshrq_n_s32(h, 1), vdupq_n_s32(2));
    const int32x4_t  msb         = vsubq_s32(vdupq_n_s32(31), vclzq_s32(vmaxq_s32(vsubq_s32(h, vdupq_n_s32(6)), one)));
    const int32x4_t  eg          = vaddq_s32(vdupq_n_s32(4), vshlq_n_s32(msb, 1));
    const int32x4_t  len         = vbslq_s32(vcltq_s32(h, vdupq_n_s32(10)), rice, eg);
    const uint32x4_t sat         = vcgeq_s32(low, vdupq_n_s32(COEFF_BASE_RANGE - 1));
    return vandq_u32(vreinterpretq_u32_s32(vshlq_n_s32(len, AV2_PROB_COST_SHIFT)), sat);
}

// Adds the Golomb costs of the four candidate levels. Slot 0/2 levels are the
// even/odd candidates of Q0 states and the eob candidates, slot 1/3 those of
// Q1 states.
static AVM_FORCE_INLINE void add_golomb(uint32x4_t lvl, int lf, uint32x4_t r[4], uint32x2_t* re) {
    const uint32x4_t g    = golomb_cost4(vreinterpretq_s32_u32(lvl), lf);
    const uint32x2_t lo   = vget_low_u32(vuzp1q_u32(g, g)); // slots 0, 2
    const uint32x2_t hi   = vget_low_u32(vuzp2q_u32(g, g)); // slots 1, 3
    const uint32x4_t v_lo = vcombine_u32(lo, lo);
    const uint32x4_t v_hi = vcombine_u32(hi, hi);
    r[0]                  = vaddq_u32(r[0], v_lo);
    r[1]                  = vaddq_u32(r[1], v_hi);
    r[2]                  = vaddq_u32(r[2], v_lo);
    r[3]                  = vaddq_u32(r[3], v_hi);
    *re                   = vadd_u32(*re, lo);
}

static inline void get_high_range_cost_neon(int qIdx, int32x4_t absLevels, int32x4_t* hr_cost0202,
                                            int32x4_t* hr_cost1313) {
    // Use precalculated table when possible.
    const int gol_idx = qIdx - 5;
    if (gol_idx <= 248) {
        uint8x8_t  golomb_hr_length_tbl = vld1_u8(&kGolombHrLength[gol_idx]);
        uint8x16_t golomb_shuf0202      = vld1q_u8((const uint8_t*)kGolombShuf + (qIdx & 3) * 16);
        uint8x16_t golomb_shuf1313      = vld1q_u8((const uint8_t*)kGolombShuf + ((qIdx + 3) & 3) * 16);

        uint8x16_t hr_cost0202_u8 = vqtbl1q_u8(vcombine_u8(golomb_hr_length_tbl, vdup_n_u8(0)), golomb_shuf0202);
        uint8x16_t hr_cost1313_u8 = vqtbl1q_u8(vcombine_u8(golomb_hr_length_tbl, vdup_n_u8(0)), golomb_shuf1313);

        *hr_cost0202 = vreinterpretq_s32_u8(hr_cost0202_u8);
        *hr_cost1313 = vreinterpretq_s32_u8(hr_cost1313_u8);
        return;
    }

    // Exp-Golomb applies when (hr >> 1) >= 5, i.e. absLevel >= 25;
    // qIdx >= 49 guarantees all four candidates use Exp-Golomb.
    // hr - 6 = (absLevel - 5) / 2 - 6 = (absLevel - 17) / 2.
    int32x4_t t = vhsubq_s32(absLevels, vdupq_n_s32(17));
    // (5 + 2 * get_msb(hr - 6) - 1) << 9 = (33 - clz(hr - 6)) << 10.
    int32x4_t leading_zeros = vclzq_s32(t);
    int32x4_t hr_cost       = vsubq_s32(vdupq_n_s32(33), leading_zeros);
    hr_cost                 = vshlq_n_s32(hr_cost, 10);

    *hr_cost0202 = vuzp1q_s32(hr_cost, hr_cost);
    *hr_cost1313 = vuzp2q_s32(hr_cost, hr_cost);
}

static AVM_FORCE_INLINE void rates_def(const LV_MAP_COEFF_COST* txb_costs, int qIdx, uint32x4_t lvl, uint8x8_t coef,
                                       int bd, int eob_ctx, int eob_rate, uint32x4_t r[4], uint32x2_t* re) {
    const int base_idx = AVMMIN(qIdx - 1, 4);

    uint16x4_t eob_cost_u16 = load_u16_2x1(txb_costs->base_eob_cost_tbl[base_idx][eob_ctx]);
    uint32x4_t eob_cost     = vaddw_u16(vdupq_n_u32(eob_rate), eob_cost_u16);

    lookup_pairs(&txb_costs->base_cost_low_tbl[base_idx][bd][0][0], vand_u8(coef, vdup_n_u8(0x0F)), r);

    if (qIdx > 1) {
        const int mid_idx = AVMMIN(qIdx - 1, 10);

        uint16x4_t mid_eob_cost = load_u16_2x1(txb_costs->mid_cost_tbl[mid_idx][0][0]);
        eob_cost                = vaddw_u16(eob_cost, mid_eob_cost);

        uint32x4_t m[4];
        lookup_pairs(&txb_costs->mid_cost_tbl[mid_idx][0][0][0], vshr_n_u8(coef, 4), m);
        r[0] = vaddq_u32(r[0], m[0]);
        r[1] = vaddq_u32(r[1], m[1]);
        r[2] = vaddq_u32(r[2], m[2]);
        r[3] = vaddq_u32(r[3], m[3]);

        if (qIdx >= 6) {
            int32x4_t hr_cost0202, hr_cost1313;
            get_high_range_cost_neon(qIdx, vreinterpretq_s32_u32(lvl), &hr_cost0202, &hr_cost1313);

            eob_cost = vaddq_u32(eob_cost, vreinterpretq_u32_s32(hr_cost0202));
            r[0]     = vaddq_u32(r[0], vreinterpretq_u32_s32(hr_cost0202));
            r[1]     = vaddq_u32(r[1], vreinterpretq_u32_s32(hr_cost1313));
            r[2]     = vaddq_u32(r[2], vreinterpretq_u32_s32(hr_cost0202));
            r[3]     = vaddq_u32(r[3], vreinterpretq_u32_s32(hr_cost1313));
        }
    }
    *re = vget_low_u32(eob_cost);
}

static AVM_FORCE_INLINE void rates_lf(const LV_MAP_COEFF_COST* txb_costs, const prequant_t* pq, int qIdx,
                                      uint32x4_t lvl, uint8x8_t coef, int bd, int md, int eob_ctx, int eob_rate,
                                      int blk_pos, int coeff_sign, int dc_sign_ctx, uint32x4_t r[4], uint32x2_t* re) {
    const int idx = AVMMIN(qIdx - 1, 8);
    if (blk_pos != 0) {
        *re = vadd_u32(load_rate_pair(&txb_costs->base_lf_eob_cost_tbl[idx][eob_ctx][0]),
                       vdup_n_u32((uint32_t)eob_rate));
        // Base context <= 6 off DC, so an 8-entry window covers it.
        lookup_pairs(&txb_costs->base_lf_cost_low_tbl[idx][bd][0][0], vand_u8(coef, vdup_n_u8(0x0F)), r);
        if (qIdx > 5) {
            const int mid_idx = AVMMIN(qIdx - 1, 14);
            *re               = vadd_u32(*re, load_rate_pair(&txb_costs->mid_lf_cost_tbl[mid_idx][7][0][0]));
            uint32x4_t m[4];
            lookup_pairs(&txb_costs->mid_lf_cost_tbl[mid_idx][md][0][0], vshr_n_u8(coef, 4), m);
            r[0] = vaddq_u32(r[0], m[0]);
            r[1] = vaddq_u32(r[1], m[1]);
            r[2] = vaddq_u32(r[2], m[2]);
            r[3] = vaddq_u32(r[3], m[3]);
            if (qIdx >= 10) {
                add_golomb(lvl, 1, r, re);
            }
        }
    } else {
        // DC: costs as get_coeff_cost_general() and get_coeff_cost_eob() give
        // them (the base context can reach 8 here). Once per block, scalar.
        const int sign_cost = txb_costs->dc_sign_cost[0][dc_sign_ctx][coeff_sign];
        uint8_t   cc[8];
        vst1_u8(cc, coef);
        uint32_t rate[16];
        for (int i = 0; i < TCQ_N_STATES; i++) {
            const int  q    = (i >> 1) & 1;
            const int* base = txb_costs->base_lf_cost[bd + (cc[i] & 0x0F)][q];
            const int* lps  = txb_costs->lps_lf_cost[md + (cc[i] >> 4)];
            const int  l0   = pq->absLevel[q];
            const int  l1   = pq->absLevel[q + 2];
            rate[2 * i]     = dc_level_cost(base[AVMMIN(l0, LF_BASE_SYMBOLS - 1)], lps, l0, sign_cost);
            rate[2 * i + 1] = dc_level_cost(base[AVMMIN(l1, LF_BASE_SYMBOLS - 1)], lps, l1, sign_cost);
        }
        r[0]                    = vld1q_u32(&rate[0]);
        r[1]                    = vld1q_u32(&rate[4]);
        r[2]                    = vld1q_u32(&rate[8]);
        r[3]                    = vld1q_u32(&rate[12]);
        const int*     base_eob = txb_costs->base_lf_eob_cost[eob_ctx];
        const int*     lps_eob  = txb_costs->lps_lf_cost[get_br_ctx_lf_eob(0, TX_CLASS_2D)];
        const int      e0       = pq->absLevel[0];
        const int      e2       = pq->absLevel[2];
        const uint32_t c0       = dc_level_cost(base_eob[AVMMIN(e0, LF_BASE_SYMBOLS - 1) - 1], lps_eob, e0, sign_cost);
        const uint32_t c2       = dc_level_cost(base_eob[AVMMIN(e2, LF_BASE_SYMBOLS - 1) - 1], lps_eob, e2, sign_cost);
        *re = vadd_u32(vcreate_u32((uint64_t)c0 | ((uint64_t)c2 << 32)), vdup_n_u32((uint32_t)eob_rate));
    }
}

static AVM_FORCE_INLINE int64x2_t rd_cost(int64x2_t prev_rdcost, int32x2_t rate, int64x2_t distortion,
                                          uint32x2_t v_rdm) {
    const int64x2_t rd_cost = vreinterpretq_s64_u64(vmull_u32(vreinterpret_u32_s32(rate), v_rdm));
    const int64x2_t sum     = vaddq_s64(prev_rdcost, distortion);

    return vrsraq_n_s64(sum, rd_cost, AV2_PROB_COST_SHIFT);
}

static AVM_FORCE_INLINE void decide4(const tcq_node_t* prev, const uint32x4_t r[2], uint32x4_t rz, uint32x2_t re,
                                     int64x2_t d01, int64x2_t d23, const int64x2_t distortion[4], int try_eob,
                                     uint32x2_t v_rdm, int32x4_t levelId0415_zero, int32x4_t levelId0415_even,
                                     int32x4_t levelId0415_odd, int32x4_t levelId04xx_eob, uint8x16_t rate0257_perm_tbl,
                                     uint8x16_t rate3164_perm_tbl, uint8x16_t extract_rate_tbl,
                                     tcq_node_t* decision0_ptr, tcq_node_t* decision4_ptr, uint8x16_t* levelId) {
    const int32x4_t    rate_zero0123 = vreinterpretq_s32_u32(rz);
    const uint8x16x2_t rate01234567  = {{vreinterpretq_u8_u32(r[0]), vreinterpretq_u8_u32(r[1])}};

    // Permute rates to align with state transitions.
    // Destination   0/6                 4/2                 1/7                 5/3
    // Even          rate[0]/rate[8]     rate[2]/rate[10]    rate[5]/rate[13]    rate[7]/rate[15]
    // Odd           rate[3]/rate[11]    rate[1]/rate[9]     rate[6]/rate[14]    rate[4]/rate[12]
    const int32x4_t rate0257 = vreinterpretq_s32_u8(vqtbl2q_u8(rate01234567, rate0257_perm_tbl));
    const int32x4_t rate3164 = vreinterpretq_s32_u8(vqtbl2q_u8(rate01234567, rate3164_perm_tbl));

    const uint64x2_t prev0 = vld1q_u64((const uint64_t*)&prev[0]);
    const uint64x2_t prev1 = vld1q_u64((const uint64_t*)&prev[1]);
    const uint64x2_t prev2 = vld1q_u64((const uint64_t*)&prev[2]);
    const uint64x2_t prev3 = vld1q_u64((const uint64_t*)&prev[3]);

    const uint8x16x4_t prevs0123 = {{
        vreinterpretq_u8_u64(prev0),
        vreinterpretq_u8_u64(prev1),
        vreinterpretq_u8_u64(prev2),
        vreinterpretq_u8_u64(prev3),
    }};

    int32x4_t prev_rate0123 = vreinterpretq_s32_u8(vqtbl4q_u8(prevs0123, extract_rate_tbl));

    // Extract previous rdCost from the prev structs.
    // | rdCost: 64 | rate: 32 | absLevel: 24 | prevId: 8 |
    int64x2_t prev_rdCost01 = vreinterpretq_s64_u64(vzip1q_u64(prev0, prev1));
    int64x2_t prev_rdCost10 = vreinterpretq_s64_u64(vzip1q_u64(prev1, prev0));
    int64x2_t prev_rdCost23 = vreinterpretq_s64_u64(vzip1q_u64(prev2, prev3));
    int64x2_t prev_rdCost32 = vreinterpretq_s64_u64(vzip1q_u64(prev3, prev2));

    // Compiler removes add 0 in rd_cost().
    int64x2_t rd_cost_zero01 = rd_cost(prev_rdCost01, vget_low_s32(rate_zero0123), vdupq_n_s64(0), v_rdm);
    int64x2_t rd_cost_zero23 = rd_cost(prev_rdCost23, vget_high_s32(rate_zero0123), vdupq_n_s64(0), v_rdm);
    int64x2_t rd_cost02      = rd_cost(prev_rdCost01, vget_low_s32(rate0257), distortion[0], v_rdm);
    int64x2_t rd_cost31      = rd_cost(prev_rdCost10, vget_low_s32(rate3164), distortion[2], v_rdm);
    int64x2_t rd_cost57      = rd_cost(prev_rdCost23, vget_high_s32(rate0257), distortion[3], v_rdm);
    int64x2_t rd_cost64      = rd_cost(prev_rdCost32, vget_high_s32(rate3164), distortion[1], v_rdm);

    // Compare rd costs (Zero vs Even).
    uint64x2_t mask_use_zero04   = vcltq_s64(rd_cost_zero01, rd_cost02);
    uint64x2_t mask_use_zero15   = vcltq_s64(rd_cost_zero23, rd_cost57);
    uint32x4_t mask_use_zero0415 = vuzp1q_u32(vreinterpretq_u32_u64(mask_use_zero04),
                                              vreinterpretq_u32_u64(mask_use_zero15));

    int64x2_t decision_cost04      = vbslq_s64(mask_use_zero04, rd_cost_zero01, rd_cost02);
    int64x2_t decision_cost15      = vbslq_s64(mask_use_zero15, rd_cost_zero23, rd_cost57);
    int32x4_t decision_levelId0415 = vbslq_s32(mask_use_zero0415, levelId0415_zero, levelId0415_even);
    int32x4_t decision_rate0415    = vbslq_s32(mask_use_zero0415, rate_zero0123, rate0257);

    // Compare rd costs (Even/Zero vs Odd).
    uint64x2_t mask_use_odd04   = vcltq_s64(rd_cost31, decision_cost04);
    uint64x2_t mask_use_odd15   = vcltq_s64(rd_cost64, decision_cost15);
    uint32x4_t mask_use_odd0415 = vuzp1q_u32(vreinterpretq_u32_u64(mask_use_odd04),
                                             vreinterpretq_u32_u64(mask_use_odd15));

    decision_cost04      = vbslq_s64(mask_use_odd04, rd_cost31, decision_cost04);
    decision_cost15      = vbslq_s64(mask_use_odd15, rd_cost64, decision_cost15);
    decision_levelId0415 = vbslq_s32(mask_use_odd0415, levelId0415_odd, decision_levelId0415);
    decision_rate0415    = vbslq_s32(mask_use_odd0415, rate3164, decision_rate0415);

    // Swap adjacent predecessor rates to get prev rates when odd wins.
    int32x4_t prev_rate1032          = vrev64q_s32(prev_rate0123);
    int32x4_t decision_prev_rate0415 = vbslq_s32(mask_use_odd0415, prev_rate1032, prev_rate0123);
    decision_rate0415                = vaddq_s32(decision_rate0415, decision_prev_rate0415);

    // Compare rd costs (Even/Zero/Odd vs EOB).
    if (try_eob) {
        int32x2_t rd_rate_eob = vreinterpret_s32_u32(re);

        int64x2_t pq_deltaDist02 = vzip1q_s64(d01, d23);
        // Compiler removes add 0 in rd_cost().
        int64x2_t rd_cost_eob = rd_cost(vdupq_n_s64(0), rd_rate_eob, pq_deltaDist02, v_rdm);

        uint64x2_t mask_use_eob04   = vcltq_s64(rd_cost_eob, decision_cost04);
        uint32x4_t mask_use_eob0415 = vuzp1q_u32(vreinterpretq_u32_u64(mask_use_eob04), vdupq_n_u32(0));

        decision_cost04      = vbslq_s64(mask_use_eob04, rd_cost_eob, decision_cost04);
        decision_rate0415    = vbslq_s32(mask_use_eob0415, vcombine_s32(rd_rate_eob, vdup_n_s32(0)), decision_rate0415);
        decision_levelId0415 = vbslq_s32(mask_use_eob0415, levelId04xx_eob, decision_levelId0415);
    }

    // Compact the results.
    // | rdCost: 64 | rate: 32 | absLevel: 24 | prevId: 8 |
    int64x2_t decision04 = vreinterpretq_s64_s32(vzip1q_s32(decision_rate0415, decision_levelId0415));
    int64x2_t decision15 = vreinterpretq_s64_s32(vzip2q_s32(decision_rate0415, decision_levelId0415));

    int64x2_t decision0 = vzip1q_s64(decision_cost04, decision04);
    int64x2_t decision4 = vzip2q_s64(decision_cost04, decision04);
    int64x2_t decision1 = vzip1q_s64(decision_cost15, decision15);
    int64x2_t decision5 = vzip2q_s64(decision_cost15, decision15);

    vst1q_s64((int64_t*)&decision0_ptr[0], decision0);
    vst1q_s64((int64_t*)&decision0_ptr[1], decision1);
    vst1q_s64((int64_t*)&decision4_ptr[0], decision4);
    vst1q_s64((int64_t*)&decision4_ptr[1], decision5);
    *levelId = vreinterpretq_u8_s32(decision_levelId0415);
}

static AVM_FORCE_INLINE void decide_update(const tcq_node_t* prev, const uint32x4_t r[4], uint32x4_t rz0,
                                           uint32x4_t rz1, uint32x2_t re, int64x2_t d01, int64x2_t d23, uint32x4_t lvl,
                                           int try_eob, uint32x2_t v_rdm, tcq_node_t* decision, uint8x8_t* orig,
                                           uint8_t* lev_new, int8_t* prev_st) {
    const uint8x16_t absLevel0123          = vreinterpretq_u8_u32(lvl);
    uint8x16_t       abslevel0033_perm_tbl = vld1q_u8(kPermAbsLevel0033);
    uint8x16_t       abslevel2211_perm_tbl = vld1q_u8(kPermAbsLevel2211);
    uint8x16_t       abslevel02xx_perm_tbl = vld1q_u8(kPermAbsLevel02xx);

    // Ensure absLevel lookups generate TBL instructions.
    __asm__("" : "+w"(abslevel0033_perm_tbl), "+w"(abslevel2211_perm_tbl), "+w"(abslevel02xx_perm_tbl));

    // Permute levels to align with state transitions.
    // Destination   0/6                4/2                1/7                5/3
    // Even          absLevel[0] (Q0)   absLevel[0] (Q0)   absLevel[3] (Q1)   absLevel[3] (Q1)
    // Odd           absLevel[2] (Q0)   absLevel[2] (Q0)   absLevel[1] (Q1)   absLevel[1] (Q1)
    const int32x4_t absLevel0033 = vreinterpretq_s32_u8(vqtbl1q_u8(absLevel0123, abslevel0033_perm_tbl));
    const int32x4_t absLevel2211 = vreinterpretq_s32_u8(vqtbl1q_u8(absLevel0123, abslevel2211_perm_tbl));
    const int32x4_t absLevel02xx = vreinterpretq_s32_u8(vqtbl1q_u8(absLevel0123, abslevel02xx_perm_tbl));

    const int64x2_t distortion[4] = {
        vdupq_laneq_s64(d01, 0), vdupq_laneq_s64(d01, 1), vdupq_laneq_s64(d23, 0), vdupq_laneq_s64(d23, 1)};

    uint8x16_t       rate0257_perm_tbl = vld1q_u8(kPermRate0257);
    uint8x16_t       rate3164_perm_tbl = vld1q_u8(kPermRate3164);
    const uint8x16_t extract_rate_tbl  = vld1q_u8(kExtractRate);

    // Ensure rate lookups generate TBL instructions.
    __asm__("" : "+w"(rate0257_perm_tbl), "+w"(rate3164_perm_tbl));

    // Pack absLevel and prevId together.
    // | absLevel: 24 | prevId: 8 |
    const int32x4_t previd0415_even  = {0, 1, 2, 3}; // PrevId if even wins.
    const int32x4_t previd0415_odd   = {1, 0, 3, 2}; // PrevId if odd wins.
    int32x4_t       levelId0415_zero = vshlq_n_s32(previd0415_even, 24);
    int32x4_t       levelId0415_even = vsliq_n_s32(absLevel0033, previd0415_even, 24);
    int32x4_t       levelId0415_odd  = vsliq_n_s32(absLevel2211, previd0415_odd, 24);
    const int32x4_t levelId04xx_eob  = vsliq_n_s32(absLevel02xx, vdupq_n_s32(-1), 24);
    const int32x4_t previd_step      = vdupq_n_s32(4 << 24);
    uint8x16x2_t    levelId;

    decide4(prev,
            r,
            rz0,
            re,
            d01,
            d23,
            distortion,
            try_eob,
            v_rdm,
            levelId0415_zero,
            levelId0415_even,
            levelId0415_odd,
            levelId04xx_eob,
            rate0257_perm_tbl,
            rate3164_perm_tbl,
            extract_rate_tbl,
            decision,
            decision + 4,
            &levelId.val[0]);

    levelId0415_zero = vaddq_s32(levelId0415_zero, previd_step);
    levelId0415_even = vaddq_s32(levelId0415_even, previd_step);
    levelId0415_odd  = vaddq_s32(levelId0415_odd, previd_step);

    decide4(prev + 4,
            r + 2,
            rz1,
            re,
            d01,
            d23,
            distortion,
            0,
            v_rdm,
            levelId0415_zero,
            levelId0415_even,
            levelId0415_odd,
            levelId04xx_eob,
            rate0257_perm_tbl,
            rate3164_perm_tbl,
            extract_rate_tbl,
            decision + 6,
            decision + 2,
            &levelId.val[1]);

    // State update from packed decisions, in state order 0..7.
    const uint8x16_t extract_level_tbl = vld1q_u8(kExtractLevel);
    const uint8x8_t  extract_id_tbl    = vld1_u8(kExtractPrevId);

    // Pre-quantized levels are at most 16385, so 16 bits are sufficient.
    uint16x8_t level   = vreinterpretq_u16_u8(vqtbl2q_u8(levelId, extract_level_tbl));
    level              = vminq_u16(level, vdupq_n_u16(MAX_VAL_BR_CTX));
    const uint8x8_t id = vqtbl2_u8(levelId, extract_id_tbl);

    vst1_u8(lev_new, vmovn_u16(level));
    vst1_u8((uint8_t*)prev_st, id);

    // Out-of-range TBL indices (0xFF = new eob) give 0; OR in the -1.
    *orig = vorr_u8(vtbl1_u8(*orig, id), vcge_u8(id, vdup_n_u8(0x80)));
}

void av2_trellis_loop_diagonal_st8_neon(const struct tcq_param_t* p, int scan_hi, int scan_lo,
                                        struct tcq_ctx_t* tcq_ctx, struct tcq_node_t* trellis) {
    const int                log_scale      = p->log_scale;
    const int                try_eob        = p->sharpness == 0;
    const int64_t            rdmult         = p->rdmult;
    const int16_t*           scan           = p->scan;
    const tran_low_t*        tcoeff         = p->tcoeff;
    const int32_t*           quant          = p->quant;
    const int32_t*           dequant        = p->dequant;
    const qm_val_t*          iqmatrix       = p->iqmatrix;
    const uint16_t*          block_eob_rate = p->block_eob_rate;
    const LV_MAP_COEFF_COST* txb_costs      = p->txb_costs;
    const int                bwl            = p->bwl;
    const int                height         = p->txb_height;
    assert(p->plane == 0);
    assert(p->tx_class == TX_CLASS_2D);
    assert((rdmult >> 32) == 0);

    const int        dc_coeff_sign = tcoeff[0] < 0;
    const int        dc_sign_ctx   = p->dc_sign_ctx;
    const int        blk_pos_inc   = (1 << bwl) - 1;
    const uint32x2_t v_rdm         = vdup_n_u32((uint32_t)rdmult);
    int              blk_pos, row, col;

    while (scan_hi >= 10) {
        blk_pos                     = scan[scan_hi];
        row                         = blk_pos >> bwl;
        col                         = blk_pos - (row << bwl);
        scan_lo                     = scan_hi - AVMMIN(height - 1 - row, col);
        const int          diag_ctx = get_diag_ctx_neon(0, blk_pos, scan_lo, bwl);
        const int          bd       = get_base_diag_ctx(diag_ctx);
        const uint8x16x2_t zt       = load_zero_def(txb_costs, bd);
        uint8x8_t          orig     = vld1_u8((const uint8_t*)tcq_ctx->orig_st);

        for (int scan_pos = scan_hi; scan_pos >= scan_lo; --scan_pos) {
            tcq_node_t*      decision = &trellis[scan_pos << TCQ_N_STATES_LOG];
            const tran_low_t tqc      = tcoeff[blk_pos];
            prequant_t       pq;
            int64x2_t        d01, d23;
            uint32x4_t       lvl;
            const int32_t    qIdx = get_qidx(tqc, quant, scan_pos, log_scale);
            quant_candidates(tqc, &pq, qIdx, get_dqv(dequant, scan[scan_pos], iqmatrix), log_scale, &d01, &d23, &lvl);
            const uint8x8_t coef = vtbl1_u8(vld1_u8(tcq_ctx->ctx[col]), orig);
            uint32x4_t      r[4], rz0, rz1;
            uint32x2_t      re;
            rate_zero_def(zt, vand_u8(coef, vdup_n_u8(0x0F)), &rz0, &rz1);
            rates_def(txb_costs,
                      qIdx,
                      lvl,
                      coef,
                      bd,
                      get_lower_levels_ctx_eob(bwl, height, scan_pos),
                      block_eob_rate[scan_pos],
                      r,
                      &re);
            decide_update(decision + TCQ_N_STATES,
                          r,
                          rz0,
                          rz1,
                          re,
                          d01,
                          d23,
                          lvl,
                          try_eob,
                          v_rdm,
                          decision,
                          &orig,
                          tcq_ctx->lev_new[col],
                          tcq_ctx->prev_st[col]);
            blk_pos += blk_pos_inc;
            --col;
            ++row;
        }
        update_diag_ctx(tcq_ctx, orig, row - 1, col + 1, bwl);
        scan_hi = scan_lo - 1;
    }

    while (scan_hi >= 0) {
        blk_pos                     = scan[scan_hi];
        row                         = blk_pos >> bwl;
        col                         = blk_pos - (row << bwl);
        scan_lo                     = scan_hi - AVMMIN(height - 1 - row, col);
        const int          diag_ctx = get_diag_ctx_neon(1, blk_pos, scan_lo, bwl);
        const int          bd       = get_base_diag_ctx(diag_ctx);
        const int          md       = get_mid_diag_ctx(diag_ctx);
        const uint8x16x4_t zt       = load_zero_lf(txb_costs, bd);
        uint8x8_t          orig     = vld1_u8((const uint8_t*)tcq_ctx->orig_st);

        for (int scan_pos = scan_hi; scan_pos >= scan_lo; --scan_pos) {
            tcq_node_t*      decision = &trellis[scan_pos << TCQ_N_STATES_LOG];
            const tran_low_t tqc      = tcoeff[blk_pos];
            prequant_t       pq;
            int64x2_t        d01, d23;
            uint32x4_t       lvl;
            const int32_t    qIdx = get_qidx(tqc, quant, scan_pos, log_scale);
            quant_candidates(tqc, &pq, qIdx, get_dqv(dequant, scan[scan_pos], iqmatrix), log_scale, &d01, &d23, &lvl);
            const uint8x8_t coef = vtbl1_u8(vld1_u8(tcq_ctx->ctx[col]), orig);
            uint32x4_t      r[4], rz0, rz1;
            uint32x2_t      re;
            rate_zero_lf(zt, vand_u8(coef, vdup_n_u8(0x0F)), &rz0, &rz1);
            rates_lf(txb_costs,
                     &pq,
                     qIdx,
                     lvl,
                     coef,
                     bd,
                     md,
                     get_lower_levels_ctx_eob(bwl, height, scan_pos),
                     block_eob_rate[scan_pos],
                     blk_pos,
                     dc_coeff_sign,
                     dc_sign_ctx,
                     r,
                     &re);
            decide_update(decision + TCQ_N_STATES,
                          r,
                          rz0,
                          rz1,
                          re,
                          d01,
                          d23,
                          lvl,
                          try_eob,
                          v_rdm,
                          decision,
                          &orig,
                          tcq_ctx->lev_new[col],
                          tcq_ctx->prev_st[col]);
            blk_pos += blk_pos_inc;
            --col;
            ++row;
        }
        if (scan_hi != 0) {
            update_diag_ctx(tcq_ctx, orig, row - 1, col + 1, bwl);
        }
        scan_hi = scan_lo - 1;
    }
}
