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
#include "aom_dsp_rtcd.h"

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

// State of each surviving path one row further back: prev_st[] of the row,
// or -1 once the path started at a new eob (TBL gives 0 there, so the sign is
// ORed back in).
static AVM_FORCE_INLINE uint8x8_t trace_state(const int8_t* prev_row, uint8x8_t s) {
    const uint8x8_t neg = vreinterpret_u8_s8(vshr_n_s8(vreinterpret_s8_u8(s), 7));
    return vorr_u8(vtbl1_u8(vld1_u8((const uint8_t*)prev_row), s), neg);
}

// Levels of rows i and i + 1 on each path, given its states s0 and s1 there
// (0 for a path that started later). Both rows come from one 16-byte table.
static AVM_FORCE_INLINE uint8x16_t path_levels(const tcq_ctx_t* c, int i, uint8x8_t s0, uint8x8_t s1) {
    return vqtbl1q_u8(vld1q_u8(c->lev_new[i]), vcombine_u8(s0, vorr_u8(s1, vdup_n_u8(8))));
}

// After a diagonal, refreshes the base/mid contexts and the neighbor sums of
// the positions the next diagonal reads, as av2_update_nbr_diagonal_c() does.
// Two positions are handled per 128-bit vector. orig holds the starting state
// of each path on the diagonal just decided.
static AVM_FORCE_INLINE void update_diag_ctx(tcq_ctx_t* c, uint8x8_t orig, int row, int col, int bwl) {
    static const uint8_t kBaseMax[4] = {0, 8, 6, 4};
    const int            diag        = row + col;
    const int            idx0        = AVMMAX(col - 2, 0);
    const int            n           = AVMMIN(diag + 1, 1 << bwl) - idx0;
    const uint8x16_t     max1        = vdupq_n_u8(diag < 5 ? 5 : 3);
    const uint8x16_t     max2        = vdupq_n_u8(diag < 6 ? 5 : 3);
    const uint8x16_t     base_max    = vdupq_n_u8(kBaseMax[AVMMIN(diag, 3)]);
    const uint8x16_t     mid_max     = vdupq_n_u8(6);
    const uint8x16_t     orig2       = vcombine_u8(orig, vorr_u8(orig, vdup_n_u8(8)));
    const uint8x8_t      identity    = vcreate_u8(0x0706050403020100ULL);

    // Path states at rows i and i + 1; the next two are traced per iteration.
    uint8x8_t  s1    = trace_state(c->prev_st[idx0], identity);
    uint8x16_t lev01 = path_levels(c, idx0, identity, s1);
    for (int k = 0; k < n; k += 2) {
        const int        i     = idx0 + k;
        const uint8x8_t  s2    = trace_state(c->prev_st[i + 1], s1);
        const uint8x8_t  s3    = trace_state(c->prev_st[i + 2], s2);
        const uint8x16_t lev23 = path_levels(c, i + 2, s2, s3);
        // Positions i and i + 1 in the low and high halves.
        const uint8x16_t lev0 = lev01;
        const uint8x16_t lev1 = vextq_u8(lev01, lev23, 8);
        const uint8x16_t lev2 = lev23;
        const uint8x16_t mb   = vqtbl1q_u8(vld1q_u8(c->mag_base[i]), orig2);
        const uint8x16_t mm   = vqtbl1q_u8(vld1q_u8(c->mag_mid[i]), orig2);
        const uint8x16_t sum1 = vaddq_u8(vminq_u8(lev0, max1), vminq_u8(lev1, max1));
        const uint8x16_t base = vminq_u8(vrhaddq_u8(mb, sum1), base_max);
        const uint8x16_t mid  = vminq_u8(vrhaddq_u8(mm, vaddq_u8(lev0, lev1)), mid_max);
        const uint8x16_t ctx  = vsliq_n_u8(base, mid, 4);
        const uint8x16_t sum2 = vaddq_u8(vaddq_u8(vminq_u8(lev0, max2), vminq_u8(lev1, max2)), vminq_u8(lev2, max2));
        // An odd count also writes row i + 1 = idx_end; no later diagonal reads
        // that row (each update stops below it), so it needs no special case.
        vst1q_u8(c->ctx[i], ctx);
        vst1q_u8(c->mag_base[i], sum2);
        vst1q_u8(c->mag_mid[i], lev1);
        lev01 = lev23;
        s1    = s3;
    }
    vst1_u8((uint8_t*)c->orig_st, identity);
}

// Byte offsets of the two uint16 rates of state i inside a [ctx][TCQ_CTXS][2]
// table entry (8 bytes); state i uses quantizer tcq_quant(i) = (i >> 1) & 1.
static const uint8_t kPairOff[16] = {0, 1, 2, 3, 0, 1, 2, 3, 4, 5, 6, 7, 4, 5, 6, 7};
static const uint8_t kRep4Lo[16]  = {0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3};
static const uint8_t kRep4Hi[16]  = {4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7};
static const uint8_t kRep2[16]    = {0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7};
// int32 zero-cost table: {Q0 entries 0-7, Q1 entries 0-7}, 4 bytes each.
static const uint8_t kZeroOff32[16] = {0, 1, 2, 3, 0, 1, 2, 3, 32, 33, 34, 35, 32, 33, 34, 35};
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

static AVM_FORCE_INLINE uint8x16x4_t load_zero_def(const LV_MAP_COEFF_COST* txb_costs, int bd) {
    uint8x16x4_t t;
    t.val[0] = vld1q_u8((const uint8_t*)&txb_costs->base_cost_zero[0][bd]);
    t.val[1] = vld1q_u8((const uint8_t*)&txb_costs->base_cost_zero[0][bd + 4]);
    t.val[2] = vld1q_u8((const uint8_t*)&txb_costs->base_cost_zero[1][bd]);
    t.val[3] = vld1q_u8((const uint8_t*)&txb_costs->base_cost_zero[1][bd + 4]);
    return t;
}

static AVM_FORCE_INLINE uint8x16x4_t load_zero_lf(const LV_MAP_COEFF_COST* txb_costs, int bd) {
    uint8x16x4_t t;
    t.val[0] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[0][bd]);
    t.val[1] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[0][bd + 8]);
    t.val[2] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[1][bd]);
    t.val[3] = vld1q_u8((const uint8_t*)&txb_costs->base_lf_cost_zero[1][bd + 8]);
    return t;
}

// rate_zero[i] = base_cost_zero[tcq_quant(i)][bd + c_i], c_i <= 7.
static AVM_FORCE_INLINE void rate_zero_def(uint8x16x4_t zt, uint8x8_t c, uint32x4_t* rz0, uint32x4_t* rz1) {
    const uint8x16_t c4   = vcombine_u8(vshl_n_u8(c, 2), vdup_n_u8(0));
    const uint8x16_t off  = vld1q_u8(kZeroOff32);
    const uint8x16_t i_lo = vaddq_u8(vqtbl1q_u8(c4, vld1q_u8(kRep4Lo)), off);
    const uint8x16_t i_hi = vaddq_u8(vqtbl1q_u8(c4, vld1q_u8(kRep4Hi)), off);
    *rz0                  = vreinterpretq_u32_u8(vqtbl4q_u8(zt, i_lo));
    *rz1                  = vreinterpretq_u32_u8(vqtbl4q_u8(zt, i_hi));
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

static AVM_FORCE_INLINE void rates_def(const LV_MAP_COEFF_COST* txb_costs, int qIdx, uint32x4_t lvl, uint8x8_t coef,
                                       int bd, int md, int eob_ctx, int eob_rate, uint32x4_t r[4], uint32x2_t* re) {
    const int idx = AVMMIN(qIdx - 1, 4);
    lookup_pairs(&txb_costs->base_cost_low_tbl[idx][bd][0][0], vand_u8(coef, vdup_n_u8(0x0F)), r);
    *re = vadd_u32(load_rate_pair(&txb_costs->base_eob_cost_tbl[idx][eob_ctx][0]), vdup_n_u32((uint32_t)eob_rate));
    if (qIdx > 1) {
        const int mid_idx = AVMMIN(qIdx - 1, 10);
        *re               = vadd_u32(*re, load_rate_pair(&txb_costs->mid_cost_tbl[mid_idx][0][0][0]));
        uint32x4_t m[4];
        lookup_pairs(&txb_costs->mid_cost_tbl[mid_idx][md][0][0], vshr_n_u8(coef, 4), m);
        r[0] = vaddq_u32(r[0], m[0]);
        r[1] = vaddq_u32(r[1], m[1]);
        r[2] = vaddq_u32(r[2], m[2]);
        r[3] = vaddq_u32(r[3], m[3]);
        if (qIdx >= 6) {
            add_golomb(lvl, 0, r, re);
        }
    }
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

static AVM_FORCE_INLINE int64x2_t rd_cost2(uint32x2_t rate, uint32x2_t v_rdm) {
    return vreinterpretq_s64_u64(vrshrq_n_u64(vmull_u32(rate, v_rdm), AV2_PROB_COST_SHIFT));
}

// One pair of target states, fed by previous states (a, b) = (2k, 2k + 1).
// Lane 0/1 of the outputs are the two targets; the even candidate (or zero)
// comes from a/b and the odd candidate from b/a.
static AVM_FORCE_INLINE void decide_pair(int64x2x2_t prev_ab, uint32x2_t rE, uint32x2_t rO, uint32x2_t rZ, int64x2_t dE,
                                         int64x2_t dO, uint32x2_t lE, uint32x2_t lO, uint32x2_t pidE, uint32x2_t v_rdm,
                                         int64x2_t* best, uint32x2_t* rate, uint32x2_t* lvl, uint32x2_t* pid) {
    const int64x2_t  pE  = prev_ab.val[0];
    const int64x2_t  pO  = vextq_s64(pE, pE, 1);
    const uint32x2_t prE = vmovn_u64(vreinterpretq_u64_s64(prev_ab.val[1]));
    const uint32x2_t prO = vrev64_u32(prE);

    const int64x2_t cE = vaddq_s64(rd_cost2(rE, v_rdm), dE);
    const int64x2_t cZ = rd_cost2(rZ, v_rdm);
    int64x2_t       cO = vaddq_s64(rd_cost2(rO, v_rdm), dO);

    // Zero wins over the even level only when strictly cheaper; odd wins over
    // the even/zero pick only when strictly cheaper (C tie-breaking).
    const uint64x2_t use_zero = vcgtq_s64(cE, cZ);
    const int64x2_t  cEv      = vaddq_s64(vbslq_s64(use_zero, cZ, cE), pE);
    cO                        = vaddq_s64(cO, pO);
    const uint64x2_t use_odd  = vcgtq_s64(cEv, cO);
    *best                     = vbslq_s64(use_odd, cO, cEv);

    const uint32x2_t uz     = vmovn_u64(use_zero);
    const uint32x2_t uo     = vmovn_u64(use_odd);
    const uint32x2_t rateEv = vbsl_u32(uz, vadd_u32(rZ, prE), vadd_u32(rE, prE));
    *rate                   = vbsl_u32(uo, vadd_u32(rO, prO), rateEv);
    *lvl                    = vbsl_u32(uo, lO, vbic_u32(lE, uz));
    *pid                    = vbsl_u32(uo, vrev64_u32(pidE), pidE);
}

static AVM_FORCE_INLINE int64x2_t pack_info(uint32x2_t rate, uint32x2_t hi) {
    const uint32x2x2_t z = vzip_u32(rate, hi);
    return vreinterpretq_s64_u32(vcombine_u32(z.val[0], z.val[1]));
}

static AVM_FORCE_INLINE void store_nodes(tcq_node_t* dst, int64x2_t rd, int64x2_t info) {
    int64x2x2_t s;
    s.val[0] = rd;
    s.val[1] = info;
    vst2q_s64((int64_t*)dst, s);
}

static AVM_FORCE_INLINE void decide_update(const tcq_node_t* prev, const uint32x4_t r[4], uint32x4_t rz0,
                                           uint32x4_t rz1, uint32x2_t re, int64x2_t d01, int64x2_t d23, uint32x4_t lvl,
                                           int try_eob, uint32x2_t v_rdm, tcq_node_t* decision, uint8x8_t* orig,
                                           uint8_t* lev_new, int8_t* prev_st) {
    const int64x2x2_t p01 = vld2q_s64((const int64_t*)&prev[0]);
    const int64x2x2_t p23 = vld2q_s64((const int64_t*)&prev[2]);
    const int64x2x2_t p45 = vld2q_s64((const int64_t*)&prev[4]);
    const int64x2x2_t p67 = vld2q_s64((const int64_t*)&prev[6]);

    const uint32x4_t ev01 = vuzp1q_u32(r[0], r[1]); // r0 r2 r4 r6
    const uint32x4_t od01 = vuzp2q_u32(r[0], r[1]); // r1 r3 r5 r7
    const uint32x4_t ev23 = vuzp1q_u32(r[2], r[3]); // r8 r10 r12 r14
    const uint32x4_t od23 = vuzp2q_u32(r[2], r[3]); // r9 r11 r13 r15

    const int64x2_t  d0 = vdupq_laneq_s64(d01, 0), d1 = vdupq_laneq_s64(d01, 1);
    const int64x2_t  d2 = vdupq_laneq_s64(d23, 0), d3 = vdupq_laneq_s64(d23, 1);
    const uint32x2_t l0 = vdup_laneq_u32(lvl, 0), l1 = vdup_laneq_u32(lvl, 1);
    const uint32x2_t l2 = vdup_laneq_u32(lvl, 2), l3 = vdup_laneq_u32(lvl, 3);

    int64x2_t  b0, b1, b2, b3;
    uint32x2_t ra0, ra1, ra2, ra3, lv0, lv1, lv2, lv3, pd0, pd1, pd2, pd3;
    // Targets (0, 4) from previous states (0, 1).
    decide_pair(p01,
                vget_low_u32(ev01),
                vrev64_u32(vget_low_u32(od01)),
                vget_low_u32(rz0),
                d0,
                d2,
                l0,
                l2,
                vcreate_u32(0x100000000ULL),
                v_rdm,
                &b0,
                &ra0,
                &lv0,
                &pd0);
    // Targets (1, 5) from (2, 3).
    decide_pair(p23,
                vget_high_u32(od01),
                vrev64_u32(vget_high_u32(ev01)),
                vget_high_u32(rz0),
                d3,
                d1,
                l3,
                l1,
                vcreate_u32(0x300000002ULL),
                v_rdm,
                &b1,
                &ra1,
                &lv1,
                &pd1);
    // Targets (6, 2) from (4, 5).
    decide_pair(p45,
                vget_low_u32(ev23),
                vrev64_u32(vget_low_u32(od23)),
                vget_low_u32(rz1),
                d0,
                d2,
                l0,
                l2,
                vcreate_u32(0x500000004ULL),
                v_rdm,
                &b2,
                &ra2,
                &lv2,
                &pd2);
    // Targets (7, 3) from (6, 7).
    decide_pair(p67,
                vget_high_u32(od23),
                vrev64_u32(vget_high_u32(ev23)),
                vget_high_u32(rz1),
                d3,
                d1,
                l3,
                l1,
                vcreate_u32(0x700000006ULL),
                v_rdm,
                &b3,
                &ra3,
                &lv3,
                &pd3);

    if (try_eob) {
        // New eob at this position for targets (0, 4).
        const int64x2_t  dEob    = vzip1q_s64(d01, d23);
        const int64x2_t  cEob    = vaddq_s64(rd_cost2(re, v_rdm), dEob);
        const uint64x2_t use_eob = vcgtq_s64(b0, cEob);
        b0                       = vbslq_s64(use_eob, cEob, b0);
        const uint32x2_t ue      = vmovn_u64(use_eob);
        ra0                      = vbsl_u32(ue, re, ra0);
        lv0                      = vbsl_u32(ue, vget_low_u32(vuzp1q_u32(lvl, lvl)), lv0);
        pd0                      = vorr_u32(pd0, ue);
    }

    const int64x2_t i0 = pack_info(ra0, vorr_u32(lv0, vshl_n_u32(pd0, 24)));
    const int64x2_t i1 = pack_info(ra1, vorr_u32(lv1, vshl_n_u32(pd1, 24)));
    const int64x2_t i2 = pack_info(ra2, vorr_u32(lv2, vshl_n_u32(pd2, 24)));
    const int64x2_t i3 = pack_info(ra3, vorr_u32(lv3, vshl_n_u32(pd3, 24)));
    store_nodes(&decision[0], vzip1q_s64(b0, b1), vzip1q_s64(i0, i1));
    store_nodes(&decision[4], vzip2q_s64(b0, b1), vzip2q_s64(i0, i1));
    store_nodes(&decision[6], vzip1q_s64(b2, b3), vzip1q_s64(i2, i3));
    store_nodes(&decision[2], vzip2q_s64(b2, b3), vzip2q_s64(i2, i3));

    // State update from registers, in decision order 0..7.
    const uint32x4_t lvA  = vcombine_u32(vzip1_u32(lv0, lv1), vzip2_u32(lv2, lv3));
    const uint32x4_t lvB  = vcombine_u32(vzip2_u32(lv0, lv1), vzip1_u32(lv2, lv3));
    const uint32x4_t pdA  = vcombine_u32(vzip1_u32(pd0, pd1), vzip2_u32(pd2, pd3));
    const uint32x4_t pdB  = vcombine_u32(vzip2_u32(pd0, pd1), vzip1_u32(pd2, pd3));
    const uint32x4_t vmax = vdupq_n_u32(MAX_VAL_BR_CTX);
    const uint16x8_t lv16 = vcombine_u16(vmovn_u32(vminq_u32(lvA, vmax)), vmovn_u32(vminq_u32(lvB, vmax)));
    vst1_u8(lev_new, vmovn_u16(lv16));
    const uint8x8_t pid8 = vmovn_u16(vcombine_u16(vmovn_u32(pdA), vmovn_u32(pdB)));
    vst1_u8((uint8_t*)prev_st, pid8);
    // Out-of-range TBL indices (0xFF = new eob) give 0; OR in the -1.
    *orig = vorr_u8(vtbl1_u8(*orig, pid8), vcge_u8(pid8, vdup_n_u8(0x80)));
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
        const int          md       = get_mid_diag_ctx(diag_ctx);
        const uint8x16x4_t zt       = load_zero_def(txb_costs, bd);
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
                      md,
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

// Lowest-cost state at scan position 0 (the first one on ties), or -2 if no
// cost is below INT64_MAX, as the first loop of av2_find_best_path_c().
static AVM_FORCE_INLINE int best_path_state(const tcq_node_t* trellis, int* min_rate, int64_t* min_cost) {
    int64_t cost  = INT64_MAX;
    int     rate  = 0;
    int     state = -2;
    for (int s = 0; s < TCQ_N_STATES; s++) {
        const int64_t c  = trellis[s].rdCost;
        const int     r  = trellis[s].rate;
        const int     lt = c < cost;
        cost             = lt ? c : cost;
        rate             = lt ? r : rate;
        state            = lt ? s : state;
    }
    *min_rate = rate;
    *min_cost = cost;
    return state;
}

// prevId of the 8 states of a trellis row: the top byte of each 16-byte node.
static AVM_FORCE_INLINE uint8x8_t row_prev_ids(const tcq_node_t* row) {
    static const uint8_t kLo[8] = {15, 31, 47, 63, 255, 255, 255, 255};
    static const uint8_t kHi[8] = {255, 255, 255, 255, 15, 31, 47, 63};
    const uint8x16x4_t   n0_3   = vld1q_u8_x4((const uint8_t*)row);
    const uint8x16x4_t   n4_7   = vld1q_u8_x4((const uint8_t*)(row + 4));
    return vqtbx4_u8(vqtbl4_u8(n0_3, vld1_u8(kLo)), n4_7, vld1_u8(kHi));
}

// Writes qcoeff / dqcoeff of scan position pos on the path through state s,
// returns the state at pos + 1 (negative after the last coefficient).
static AVM_FORCE_INLINE int path_coeff(const tcq_node_t* trellis, int pos, int s, const int16_t* scan,
                                       const int32_t* dequant, const qm_val_t* iqmatrix, const tran_low_t* tcoeff,
                                       int log_scale, tran_low_t* qcoeff, tran_low_t* dqcoeff, const int qm) {
    const tcq_node_t* d         = &trellis[(pos << TCQ_N_STATES_LOG) + s];
    const int         prev_id   = d->prevId;
    const int         abs_level = d->absLevel;
    const int         blk_pos   = scan[pos];
    const int         sign      = -(tcoeff[blk_pos] < 0);
    const int         dqv       = qm ? get_dqv(dequant, blk_pos, iqmatrix) : dequant[pos != 0];
    const int         q_i       = prev_id >= 0 ? tcq_quant(prev_id) : 0;
    const int         qc        = abs_level == 0 ? 0 : 2 * abs_level - q_i;
    const int         dqc = (tran_low_t)ROUND_POWER_OF_TWO_64((tran_high_t)qc * dqv, QUANT_TABLE_BITS) >> log_scale;
    qcoeff[blk_pos]       = (abs_level ^ sign) - sign;
    dqcoeff[blk_pos]      = (dqc ^ sign) - sign;
    return prev_id;
}

// The path is followed 4 positions at a time in a vector (each step is a TBL
// on the row's prevIds), off the latency chain of the per-position output.
// Positions written past the end of the path are cleared afterwards.
static AVM_FORCE_INLINE int find_best_path_neon(const tcq_node_t* trellis, const int16_t* scan, const int32_t* dequant,
                                                const qm_val_t* iqmatrix, const tran_low_t* tcoeff, int first_scan_pos,
                                                int log_scale, tran_low_t* qcoeff, tran_low_t* dqcoeff, int* min_rate,
                                                int64_t* min_cost, const int qm) {
    static const uint8_t kEndIdx[8] = {4, 4, 4, 4, 0, 1, 2, 3};
    const int            state      = best_path_state(trellis, min_rate, min_cost);
    int                  pos        = 0;
    int                  eob        = -1;
    if (state < 0) {
        eob = 0;
    } else {
        uint8x8_t s   = vdup_n_u8((uint8_t)state);
        int       cur = state;
        while (pos + 4 <= first_scan_pos + 1) {
            uint8x8_t next = vdup_n_u8(0);
            for (int j = 0; j < 4; j++) {
                const uint8x8_t prev = row_prev_ids(&trellis[(pos + j) << TCQ_N_STATES_LOG]);
                path_coeff(trellis, pos + j, cur, scan, dequant, iqmatrix, tcoeff, log_scale, qcoeff, dqcoeff, qm);
                s    = vtbl1_u8(prev, s);
                next = vext_u8(next, s, 1);
                cur  = vget_lane_u8(s, 0) & (TCQ_N_STATES - 1);
            }
            // Lanes 4..7 hold the states at pos + 1 .. pos + 4; the first
            // negative one ends the path.
            const uint8x8_t end   = vcltz_s8(vreinterpret_s8_u8(next));
            const int       first = vminv_u8(vbsl_u8(end, vld1_u8(kEndIdx), vdup_n_u8(4)));
            if (first < 4) {
                eob = pos + 1 + first;
                break;
            }
            pos += 4;
        }
        if (eob < 0) {
            do {
                cur = path_coeff(trellis, pos, cur, scan, dequant, iqmatrix, tcoeff, log_scale, qcoeff, dqcoeff, qm);
                pos++;
            } while (cur >= 0);
            eob = pos;
        }
    }
    for (int i = eob; i <= first_scan_pos; i++) {
        const int blk_pos = scan[i];
        qcoeff[blk_pos]   = 0;
        dqcoeff[blk_pos]  = 0;
    }
    return eob;
}

int av2_find_best_path_neon(const struct tcq_node_t* trellis, const int16_t* scan, const int32_t* dequant,
                            const qm_val_t* iqmatrix, const tran_low_t* tcoeff, int first_scan_pos, int log_scale,
                            tran_low_t* qcoeff, tran_low_t* dqcoeff, int* min_rate, int64_t* min_cost) {
    // The scalar loop is faster for short paths.
    if (first_scan_pos < 48) {
        return av2_find_best_path_c(
            trellis, scan, dequant, iqmatrix, tcoeff, first_scan_pos, log_scale, qcoeff, dqcoeff, min_rate, min_cost);
    }
    if (iqmatrix) {
        return find_best_path_neon(trellis,
                                   scan,
                                   dequant,
                                   iqmatrix,
                                   tcoeff,
                                   first_scan_pos,
                                   log_scale,
                                   qcoeff,
                                   dqcoeff,
                                   min_rate,
                                   min_cost,
                                   1);
    }
    return find_best_path_neon(
        trellis, scan, dequant, NULL, tcoeff, first_scan_pos, log_scale, qcoeff, dqcoeff, min_rate, min_cost, 0);
}
