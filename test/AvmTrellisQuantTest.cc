/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

/******************************************************************************
 * @file AvmTrellisQuantTest.cc
 *
 * @brief Unit test for the TCQ trellis loop kernels
 * (av2_trellis_loop_diagonal_st8) against the C reference:
 * - av2_trellis_loop_diagonal_st8_avx2
 * - av2_trellis_loop_diagonal_st8_neon
 * and for the trellis traceback (av2_find_best_path):
 * - av2_find_best_path_neon
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "av2/common/entropy.h"
#include "av2/common/idct.h"
#include "av2/common/quant_common.h"
#include "av2/common/scan.h"
#include "av2/encoder/rd.h"
#include "av2/encoder/trellis_quant.h"
#include "random.h"
#include "svt_time.h"

// Defined in trellis_quant.c; not declared in a header.
extern "C" void trellis_first_pos(const tcq_param_t *p, int scan_pos,
                                  tcq_ctx_t *tcq_ctx, tcq_node_t *trellis);

using svt_av2_test_tool::SVTRandom;
namespace {

using TrellisLoopFunc = void (*)(const tcq_param_t *p, int scan_hi, int scan_lo,
                                 tcq_ctx_t *tcq_ctx, tcq_node_t *trellis);

struct TrellisLoopParam {
    TrellisLoopFunc tst_func;
    SvtCpuFlags required;
};

// One base qindex per coefficient CDF set (get_q_ctx() in entropy.c).
static const int kCdfQindex[4] = {60, 120, 170, 220};

class AvmTrellisQuantTest : public ::testing::TestWithParam<TrellisLoopParam> {
  public:
    AvmTrellisQuantTest() : rnd_(0, 1 << 30), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        // trellis_first_pos() goes through the RTCD pointers.
        svt_aom_setup_rtcd_internal(caps);

        // Coefficient costs built from the default CDFs, as the encoder does.
        fc_ = (FRAME_CONTEXT *)calloc(1, sizeof(*fc_));
        cm_ = (AV2_COMMON *)calloc(1, sizeof(*cm_));
        ASSERT_NE(fc_, nullptr);
        ASSERT_NE(cm_, nullptr);
        cm_->fc = fc_;
        for (int i = 0; i < 4; ++i) {
            costs_[i] = (CoeffCosts *)calloc(1, sizeof(*costs_[i]));
            ASSERT_NE(costs_[i], nullptr);
            cm_->quant_params.base_qindex = kCdfQindex[i];
            svt_av2_default_coef_probs(cm_);
            svt_av2_fill_coeff_costs(costs_[i], fc_, 1);
        }
    }

    void TearDown() override {
        for (int i = 0; i < 4; ++i)
            free(costs_[i]);
        free(cm_);
        free(fc_);
    }

  protected:
    int Rand(int n) {
        return (int)(rnd_.random() % (uint32_t)n);
    }

    // A coefficient whose TCQ index (abs * 2^(3 + log_scale) / dqv) is mostly
    // 0 to a few, sometimes in the mid and Golomb ranges (including past the
    // Golomb table), within the int16 range of real transform output.
    tran_low_t RandomCoeff(int dqv, int log_scale) {
        int qidx;
        const int r = Rand(20);
        if (r < 6)
            qidx = 0;
        else if (r < 12)
            qidx = 1 + Rand(4);
        else if (r < 17)
            qidx = 5 + Rand(36);
        else if (r < 19)
            qidx = 41 + Rand(260);
        else
            qidx = 301 + Rand(3000);
        const int step = AVMMAX(dqv >> (3 + log_scale), 1);
        int abs_coeff = qidx * step + Rand(step);
        abs_coeff = AVMMIN(abs_coeff, 32767);
        return Rand(2) ? -abs_coeff : abs_coeff;
    }

    // A coefficient at an exact distortion tie: half a reconstruction level
    // (zero ties the level) or the midpoint of two levels (the levels tie).
    tran_low_t TieCoeff(int dqv, int log_scale) {
        const int q = 1 + Rand(12);
        const int shift = 3 + log_scale;
        const int dq0 = (q * dqv + 4) >> shift;
        const int dq1 = ((q + 1) * dqv + 4) >> shift;
        int abs_coeff;
        switch (Rand(4)) {
        case 0: abs_coeff = 0; break;
        case 1: abs_coeff = (dq0 & 1) ? dq0 : dq0 >> 1; break;
        case 2: abs_coeff = ((dq0 + dq1) & 1) ? dq0 : (dq0 + dq1) >> 1; break;
        default: abs_coeff = dq0; break;
        }
        abs_coeff = AVMMIN(abs_coeff, 32767);
        return Rand(2) ? -abs_coeff : abs_coeff;
    }

    // ties: rate weight 0..2 and tie coefficients, so that the tie-breaking
    // between zero, even, odd and new-eob candidates is exercised.
    // large: very low qindex and coefficients near the int16 limit, so the
    // trellis index reaches its INT16_MAX clamp.
    void RunOne(TX_SIZE tx_size, const LV_MAP_COEFF_COST *txb_costs, bool ties,
                bool large) {
        const int bwl = get_txb_bwl(tx_size);
        const int height = get_txb_high(tx_size);
        const int n = height << bwl;
        const int16_t *scan = get_scan(tx_size, DCT_DCT)->scan;
        const int log_scale = av2_get_tx_scale(tx_size) + 1;

        const avm_bit_depth_t bd = Rand(2) ? AVM_BITS_10 : AVM_BITS_8;
        const int qindex = large ? 1 + Rand(8) : 1 + Rand(255);
        dequant_[0] = av2_dc_quant_QTX(qindex, 0, 0, bd);
        dequant_[1] = av2_ac_quant_QTX(qindex, 0, 0, bd);
        for (int i = 0; i < 2; ++i) {
            quant_[i] =
                (1 << (16 + QUANT_FP_BITS + QUANT_TABLE_BITS)) / dequant_[i];
        }

        // Real blocks mostly have a short eob; cover full blocks too.
        const int eob = Rand(2) ? 1 + Rand(AVMMIN(n, 32)) : 1 + Rand(n);
        memset(tcoeff_, 0, sizeof(tcoeff_));
        memset(tmp_sign_, 0, sizeof(tmp_sign_));
        for (int si = 0; si < eob; ++si) {
            const int pos = scan[si];
            tcoeff_[pos] = ties ? TieCoeff(dequant_[pos != 0], log_scale)
                                : RandomCoeff(dequant_[pos != 0], log_scale);
            if (large && Rand(2)) {
                tcoeff_[pos] =
                    (tran_low_t)(20000 + Rand(12768)) * (Rand(2) ? -1 : 1);
            }
            block_eob_rate_[si] = (uint16_t)Rand(6000);
        }
        const int last = scan[eob - 1];
        if (tcoeff_[last] == 0) {
            tcoeff_[last] = AVMMAX(dequant_[last != 0] >> (2 + log_scale), 1);
        }

        tcq_param_t p;
        memset(&p, 0, sizeof(p));
        p.plane = 0;
        p.bwl = bwl;
        p.txb_height = height;
        p.tx_size = tx_size;
        p.tx_class = TX_CLASS_2D;
        p.sharpness = Rand(8) == 0;
        p.rdmult = ties ? Rand(3) : 64 + Rand(1 << 22);
        p.log_scale = log_scale;
        p.dc_sign_ctx = Rand(DC_SIGN_CONTEXTS);
        p.scan = scan;
        p.tmp_sign = tmp_sign_;
        p.qcoeff = tcoeff_;
        p.tcoeff = tcoeff_;
        p.quant = quant_;
        p.dequant = dequant_;
        p.iqmatrix = NULL;
        p.block_eob_rate = block_eob_rate_;
        p.txb_costs = txb_costs;

        // Same state as av2_trellis_quant() before the loop.
        tcq_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        for (int i = 0; i < MAX_DIAG + 8; ++i) {
            for (int s = 0; s < TCQ_MAX_STATES; ++s)
                ctx.prev_st[i][s] = s;
        }
        trellis_first_pos(&p, eob - 1, &ctx, ref_trellis_);
        if (eob < 2)
            return;
        memcpy(&tst_trellis_[(eob - 1) * TCQ_MAX_STATES],
               &ref_trellis_[(eob - 1) * TCQ_MAX_STATES],
               TCQ_MAX_STATES * sizeof(tcq_node_t));
        tcq_ctx_t ref_ctx = ctx;
        tcq_ctx_t tst_ctx = ctx;
        av2_trellis_loop_diagonal_st8_c(&p, eob - 2, 0, &ref_ctx, ref_trellis_);
        p_.tst_func(&p, eob - 2, 0, &tst_ctx, tst_trellis_);

        // States that no path from a new eob reaches keep a placeholder in C
        // and the SIMD kernels may store something else there; they never win.
        // Every reachable state must match exactly.
        for (int s = 0; s < TCQ_MAX_STATES; ++s) {
            reach_[eob - 1][s] =
                ref_trellis_[(eob - 1) * TCQ_MAX_STATES + s].prevId == -1;
        }
        for (int sp = eob - 2; sp >= 0; --sp) {
            for (int s = 0; s < TCQ_MAX_STATES; ++s) {
                const tcq_node_t &a = ref_trellis_[sp * TCQ_MAX_STATES + s];
                const tcq_node_t &b = tst_trellis_[sp * TCQ_MAX_STATES + s];
                const int prev_id = a.prevId;
                reach_[sp][s] =
                    prev_id == -1 || (prev_id >= 0 && reach_[sp + 1][prev_id]);
                if (!reach_[sp][s])
                    continue;
                const int64_t ref_cost = a.rdCost, tst_cost = b.rdCost;
                const int ref_rate = a.rate, tst_rate = b.rate;
                const int ref_lvl = a.absLevel, tst_lvl = b.absLevel;
                const int tst_prev = b.prevId;
                ASSERT_EQ(ref_cost, tst_cost)
                    << "tx_size " << tx_size << " eob " << eob << " pos " << sp
                    << " state " << s;
                ASSERT_EQ(ref_rate, tst_rate)
                    << "tx_size " << tx_size << " eob " << eob << " pos " << sp
                    << " state " << s;
                ASSERT_EQ(ref_lvl, tst_lvl)
                    << "tx_size " << tx_size << " eob " << eob << " pos " << sp
                    << " state " << s;
                ASSERT_EQ(prev_id, tst_prev)
                    << "tx_size " << tx_size << " eob " << eob << " pos " << sp
                    << " state " << s;
            }
        }

        // The quantization chosen from each trellis must be identical.
        memset(ref_qcoeff_, 0, sizeof(ref_qcoeff_));
        memset(tst_qcoeff_, 0, sizeof(tst_qcoeff_));
        memset(ref_dqcoeff_, 0, sizeof(ref_dqcoeff_));
        memset(tst_dqcoeff_, 0, sizeof(tst_dqcoeff_));
        int ref_rate = 0, tst_rate = 0;
        int64_t ref_cost = INT64_MAX, tst_cost = INT64_MAX;
        const int ref_eob = av2_find_best_path_c(ref_trellis_,
                                                 scan,
                                                 dequant_,
                                                 NULL,
                                                 tcoeff_,
                                                 eob - 1,
                                                 log_scale,
                                                 ref_qcoeff_,
                                                 ref_dqcoeff_,
                                                 &ref_rate,
                                                 &ref_cost);
        const int tst_eob = av2_find_best_path_c(tst_trellis_,
                                                 scan,
                                                 dequant_,
                                                 NULL,
                                                 tcoeff_,
                                                 eob - 1,
                                                 log_scale,
                                                 tst_qcoeff_,
                                                 tst_dqcoeff_,
                                                 &tst_rate,
                                                 &tst_cost);
        ASSERT_EQ(ref_eob, tst_eob) << "tx_size " << tx_size << " eob " << eob;
        ASSERT_EQ(ref_rate, tst_rate)
            << "tx_size " << tx_size << " eob " << eob;
        ASSERT_EQ(ref_cost, tst_cost)
            << "tx_size " << tx_size << " eob " << eob;
        for (int i = 0; i < n; ++i) {
            ASSERT_EQ(ref_qcoeff_[i], tst_qcoeff_[i])
                << "tx_size " << tx_size << " eob " << eob << " at " << i;
            ASSERT_EQ(ref_dqcoeff_[i], tst_dqcoeff_[i])
                << "tx_size " << tx_size << " eob " << eob << " at " << i;
        }
    }

    void RunRandomTest(int iterations, bool ties, bool large = false) {
        for (int t = 0; t < TX_SIZES_ALL; ++t) {
            const TX_SIZE tx_size = (TX_SIZE)t;
            const TX_SIZE txs_ctx = get_txsize_entropy_ctx(tx_size);
            for (int c = 0; c < 4; ++c) {
                const LV_MAP_COEFF_COST *txb_costs =
                    &costs_[c]->coeff_costs[txs_ctx][PLANE_TYPE_Y];
                for (int iter = 0; iter < iterations; ++iter) {
                    RunOne(tx_size, txb_costs, ties, large);
                    if (HasFatalFailure())
                        return;
                }
            }
        }
    }

    SVTRandom rnd_;
    TrellisLoopParam p_;
    FRAME_CONTEXT *fc_ = nullptr;
    AV2_COMMON *cm_ = nullptr;
    CoeffCosts *costs_[4] = {nullptr, nullptr, nullptr, nullptr};
    int32_t quant_[2];
    int32_t dequant_[2];
    tran_low_t tcoeff_[MAX_TRELLIS];
    int32_t tmp_sign_[MAX_TRELLIS];
    uint16_t block_eob_rate_[MAX_TRELLIS];
    tcq_node_t ref_trellis_[MAX_TRELLIS * TCQ_MAX_STATES];
    tcq_node_t tst_trellis_[MAX_TRELLIS * TCQ_MAX_STATES];
    bool reach_[MAX_TRELLIS][TCQ_MAX_STATES];
    tran_low_t ref_qcoeff_[MAX_TRELLIS];
    tran_low_t tst_qcoeff_[MAX_TRELLIS];
    tran_low_t ref_dqcoeff_[MAX_TRELLIS];
    tran_low_t tst_dqcoeff_[MAX_TRELLIS];
};

TEST_P(AvmTrellisQuantTest, MatchesC) {
    RunRandomTest(60, false);
}

TEST_P(AvmTrellisQuantTest, MatchesCOnTies) {
    RunRandomTest(60, true);
}

TEST_P(AvmTrellisQuantTest, MatchesCOnLargeLevels) {
    RunRandomTest(60, false, true);
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmTrellisQuantTest);

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(AVX2, AvmTrellisQuantTest,
                         ::testing::Values(TrellisLoopParam{
                             av2_trellis_loop_diagonal_st8_avx2,
                             SVT_CPU_FLAGS_AVX2}));
#endif  // ARCH_X86_64

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmTrellisQuantTest,
                         ::testing::Values(TrellisLoopParam{
                             av2_trellis_loop_diagonal_st8_neon,
                             SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

using FindBestPathFunc = int (*)(const tcq_node_t *trellis, const int16_t *scan,
                                 const int32_t *dequant,
                                 const qm_val_t *iqmatrix,
                                 const tran_low_t *tcoeff, int first_scan_pos,
                                 int log_scale, tran_low_t *qcoeff,
                                 tran_low_t *dqcoeff, int *min_rate,
                                 int64_t *min_cost);

struct FindBestPathParam {
    FindBestPathFunc tst_func;
    SvtCpuFlags required;
};

static const int kPathGuard = 16;
static const tran_low_t kPathSentinel = 0x5a5a5a5a;

// av2_find_best_path kernels against av2_find_best_path_c, on trellises built
// by the C trellis loop and on random trellis states.
class AvmFindBestPathTest : public ::testing::TestWithParam<FindBestPathParam> {
  public:
    AvmFindBestPathTest() : rnd_(0, 1 << 30), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        svt_aom_setup_rtcd_internal(caps);
        fc_ = (FRAME_CONTEXT *)calloc(1, sizeof(*fc_));
        cm_ = (AV2_COMMON *)calloc(1, sizeof(*cm_));
        costs_ = (CoeffCosts *)calloc(1, sizeof(*costs_));
        ASSERT_NE(fc_, nullptr);
        ASSERT_NE(cm_, nullptr);
        ASSERT_NE(costs_, nullptr);
        cm_->fc = fc_;
        cm_->quant_params.base_qindex = 120;
        svt_av2_default_coef_probs(cm_);
        svt_av2_fill_coeff_costs(costs_, fc_, 1);
    }

    void TearDown() override {
        free(costs_);
        free(cm_);
        free(fc_);
    }

  protected:
    int Rand(int n) {
        return (int)(rnd_.random() % (uint32_t)n);
    }

    void RandomIqmatrix(int n) {
        for (int i = 0; i < n; ++i)
            iqm_[i] = (qm_val_t)(16 + Rand(240));
    }

    void Compare(const int16_t *scan, const qm_val_t *iqm, int first_scan_pos,
                 int log_scale, int n, const char *what) {
        for (int i = 0; i < n + kPathGuard; ++i) {
            ref_q_[i] = ref_dq_[i] = tst_q_[i] = tst_dq_[i] = kPathSentinel;
        }
        int ref_rate = -1, tst_rate = -1;
        int64_t ref_cost = -1, tst_cost = -1;
        const int ref_eob = av2_find_best_path_c(trellis_,
                                                 scan,
                                                 dequant_,
                                                 iqm,
                                                 tcoeff_,
                                                 first_scan_pos,
                                                 log_scale,
                                                 ref_q_,
                                                 ref_dq_,
                                                 &ref_rate,
                                                 &ref_cost);
        const int tst_eob = p_.tst_func(trellis_,
                                        scan,
                                        dequant_,
                                        iqm,
                                        tcoeff_,
                                        first_scan_pos,
                                        log_scale,
                                        tst_q_,
                                        tst_dq_,
                                        &tst_rate,
                                        &tst_cost);
        ASSERT_EQ(ref_eob, tst_eob)
            << what << " first_scan_pos " << first_scan_pos;
        ASSERT_EQ(ref_rate, tst_rate) << what;
        ASSERT_EQ(ref_cost, tst_cost) << what;
        for (int i = 0; i < n + kPathGuard; ++i) {
            ASSERT_EQ(ref_q_[i], tst_q_[i])
                << what << " qcoeff at " << i << " eob " << ref_eob
                << " first_scan_pos " << first_scan_pos;
            ASSERT_EQ(ref_dq_[i], tst_dq_[i])
                << what << " dqcoeff at " << i << " eob " << ref_eob
                << " first_scan_pos " << first_scan_pos;
        }
    }

    // A trellis from the C trellis loop for a random block; large selects
    // a very low qindex and coefficients near the int16 limit.
    void RunReal(TX_SIZE tx_size, bool use_qm, bool large) {
        const int bwl = get_txb_bwl(tx_size);
        const int height = get_txb_high(tx_size);
        const int n = height << bwl;
        const int16_t *scan = get_scan(tx_size, DCT_DCT)->scan;
        const int log_scale = av2_get_tx_scale(tx_size) + 1;
        const TX_SIZE txs_ctx = get_txsize_entropy_ctx(tx_size);
        const avm_bit_depth_t bd = Rand(2) ? AVM_BITS_10 : AVM_BITS_8;
        const int qindex = large ? 1 + Rand(8) : 1 + Rand(255);
        dequant_[0] = av2_dc_quant_QTX(qindex, 0, 0, bd);
        dequant_[1] = av2_ac_quant_QTX(qindex, 0, 0, bd);
        for (int i = 0; i < 2; ++i) {
            quant_[i] =
                (1 << (16 + QUANT_FP_BITS + QUANT_TABLE_BITS)) / dequant_[i];
        }
        if (use_qm)
            RandomIqmatrix(n);
        const qm_val_t *iqm = use_qm ? iqm_ : NULL;

        const int eob = Rand(2) ? 1 + Rand(AVMMIN(n, 48)) : 1 + Rand(n);
        memset(tcoeff_, 0, sizeof(tcoeff_));
        memset(tmp_sign_, 0, sizeof(tmp_sign_));
        for (int si = 0; si < eob; ++si) {
            const int pos = scan[si];
            const int step = AVMMAX(dequant_[pos != 0] >> (3 + log_scale), 1);
            const int r = Rand(10);
            int qidx = r < 3 ? 0 : r < 7 ? 1 + Rand(4) : 5 + Rand(60);
            if (large && Rand(2))
                qidx = 20000 + Rand(12768);
            const int abs_coeff = AVMMIN(qidx * step + Rand(step), 32767);
            tcoeff_[pos] = Rand(2) ? -abs_coeff : abs_coeff;
            block_eob_rate_[si] = (uint16_t)Rand(6000);
        }
        const int last = scan[eob - 1];
        if (tcoeff_[last] == 0)
            tcoeff_[last] = AVMMAX(dequant_[last != 0] >> (2 + log_scale), 1);

        tcq_param_t p;
        memset(&p, 0, sizeof(p));
        p.plane = 0;
        p.bwl = bwl;
        p.txb_height = height;
        p.tx_size = tx_size;
        p.tx_class = TX_CLASS_2D;
        p.sharpness = Rand(8) == 0;
        p.rdmult = 64 + Rand(1 << 22);
        p.log_scale = log_scale;
        p.dc_sign_ctx = Rand(DC_SIGN_CONTEXTS);
        p.scan = scan;
        p.tmp_sign = tmp_sign_;
        p.qcoeff = tcoeff_;
        p.tcoeff = tcoeff_;
        p.quant = quant_;
        p.dequant = dequant_;
        p.iqmatrix = iqm;
        p.block_eob_rate = block_eob_rate_;
        p.txb_costs = &costs_->coeff_costs[txs_ctx][PLANE_TYPE_Y];

        tcq_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        for (int i = 0; i < MAX_DIAG + 8; ++i) {
            for (int s = 0; s < TCQ_MAX_STATES; ++s)
                ctx.prev_st[i][s] = s;
        }
        trellis_first_pos(&p, eob - 1, &ctx, trellis_);
        if (eob >= 2)
            av2_trellis_loop_diagonal_st8_c(&p, eob - 2, 0, &ctx, trellis_);
        Compare(scan, iqm, eob - 1, log_scale, n, "real");
    }

    // Random trellis states: costs with ties and INT64_MAX, any absLevel,
    // prevId in -2..7 with every path ending by row first_scan_pos, a
    // random scan order and dequant.
    void RunRandom(bool use_qm) {
        const int n = 1 << (4 + Rand(7));
        const int first_scan_pos = Rand(4) == 0 ? Rand(8) : Rand(n);
        const int end =
            Rand(3) == 0 ? first_scan_pos : Rand(first_scan_pos + 1);
        for (int i = 0; i < n; ++i)
            scan_[i] = (int16_t)i;
        for (int i = n - 1; i > 0; --i) {
            const int j = Rand(i + 1);
            const int16_t t = scan_[i];
            scan_[i] = scan_[j];
            scan_[j] = t;
        }
        if (Rand(2)) {
            for (int i = 0; i < n; ++i) {
                if (scan_[i] == 0) {
                    scan_[i] = scan_[0];
                    scan_[0] = 0;
                }
            }
        }
        for (int i = 0; i < n; ++i)
            tcoeff_[i] = Rand(3) == 0 ? 0 : Rand(2001) - 1000;
        dequant_[0] = 4 + Rand(1 << 17);
        dequant_[1] = 4 + Rand(1 << 17);
        if (use_qm)
            RandomIqmatrix(n);
        const int log_scale = 1 + Rand(3);
        const int cost_mode = Rand(4);
        for (int r = 0; r <= first_scan_pos; ++r) {
            for (int s = 0; s < TCQ_MAX_STATES; ++s) {
                tcq_node_t *d = &trellis_[r * TCQ_MAX_STATES + s];
                d->rdCost = cost_mode == 0 ? INT64_MAX
                            : cost_mode == 1
                                ? Rand(4)
                                : (int64_t)Rand(1 << 30) << Rand(30);
                d->rate = Rand(1 << 20);
                const int lr = Rand(8);
                d->absLevel = lr < 2   ? 0
                              : lr < 6 ? Rand(64)
                              : lr < 7 ? Rand(1 << 23)
                                       : -Rand(1 << 23);
                d->prevId = r >= end        ? -1 - Rand(2)
                            : Rand(16) == 0 ? -1 - Rand(2)
                                            : Rand(TCQ_MAX_STATES);
            }
        }
        Compare(scan_,
                use_qm ? iqm_ : NULL,
                first_scan_pos,
                log_scale,
                n,
                "random");
    }

    SVTRandom rnd_;
    FindBestPathParam p_;
    FRAME_CONTEXT *fc_ = nullptr;
    AV2_COMMON *cm_ = nullptr;
    CoeffCosts *costs_ = nullptr;
    int32_t quant_[2];
    int32_t dequant_[2];
    qm_val_t iqm_[MAX_TRELLIS];
    int16_t scan_[MAX_TRELLIS];
    tran_low_t tcoeff_[MAX_TRELLIS];
    int32_t tmp_sign_[MAX_TRELLIS];
    uint16_t block_eob_rate_[MAX_TRELLIS];
    tcq_node_t trellis_[MAX_TRELLIS * TCQ_MAX_STATES];
    tran_low_t ref_q_[MAX_TRELLIS + kPathGuard];
    tran_low_t ref_dq_[MAX_TRELLIS + kPathGuard];
    tran_low_t tst_q_[MAX_TRELLIS + kPathGuard];
    tran_low_t tst_dq_[MAX_TRELLIS + kPathGuard];
};

TEST_P(AvmFindBestPathTest, MatchesCOnTrellis) {
    for (int t = 0; t < TX_SIZES_ALL; ++t) {
        for (int iter = 0; iter < 40; ++iter) {
            RunReal((TX_SIZE)t, iter & 1, false);
            if (HasFatalFailure())
                return;
        }
    }
}

TEST_P(AvmFindBestPathTest, MatchesCOnLargeLevels) {
    for (int t = 0; t < TX_SIZES_ALL; ++t) {
        for (int iter = 0; iter < 20; ++iter) {
            RunReal((TX_SIZE)t, iter & 1, true);
            if (HasFatalFailure())
                return;
        }
    }
}

TEST_P(AvmFindBestPathTest, MatchesCOnRandomStates) {
    for (int iter = 0; iter < 20000; ++iter) {
        RunRandom(iter & 1);
        if (HasFatalFailure())
            return;
    }
}

TEST_P(AvmFindBestPathTest, DISABLED_Speed) {
    static const TX_SIZE kSizes[4] = {TX_8X8, TX_16X16, TX_32X32, TX_64X64};
    static const int kLen[4] = {8, 24, 64, 400};
    for (int s = 0; s < 4; ++s) {
        const TX_SIZE tx_size = kSizes[s];
        const int16_t *scan = get_scan(tx_size, DCT_DCT)->scan;
        const int log_scale = av2_get_tx_scale(tx_size) + 1;
        // A path of about kLen positions through random states.
        const int first = AVMMIN(kLen[s], av2_get_max_eob(tx_size)) - 1;
        dequant_[0] = dequant_[1] = 1000;
        for (int i = 0; i < MAX_TRELLIS; ++i)
            tcoeff_[i] = Rand(2001) - 1000;
        for (int r = 0; r <= first; ++r) {
            for (int st = 0; st < TCQ_MAX_STATES; ++st) {
                tcq_node_t *d = &trellis_[r * TCQ_MAX_STATES + st];
                d->rdCost = Rand(1 << 30);
                d->rate = Rand(1 << 16);
                d->absLevel = Rand(4) ? Rand(20) : 0;
                d->prevId = r == first ? -1 : Rand(TCQ_MAX_STATES);
            }
        }
        const int reps = (1 << 24) / (first + 1);
        double t[2];
        for (int f = 0; f < 2; ++f) {
            const FindBestPathFunc fn = f ? p_.tst_func : av2_find_best_path_c;
            uint64_t s0, u0, s1, u1;
            int rate;
            int64_t cost;
            svt_av2_get_time(&s0, &u0);
            for (int r = 0; r < reps; ++r) {
                fn(trellis_,
                   scan,
                   dequant_,
                   NULL,
                   tcoeff_,
                   first,
                   log_scale,
                   tst_q_,
                   tst_dq_,
                   &rate,
                   &cost);
            }
            svt_av2_get_time(&s1, &u1);
            t[f] = svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
        }
        printf("tx_size %2d path %4d: c %8.2f ms  simd %8.2f ms  x%.2f\n",
               tx_size,
               first + 1,
               t[0],
               t[1],
               t[0] / t[1]);
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmFindBestPathTest);

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmFindBestPathTest,
                         ::testing::Values(FindBestPathParam{
                             av2_find_best_path_neon, SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
