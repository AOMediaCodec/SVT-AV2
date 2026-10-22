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
 * @file CflPredictTest.cc
 *
 * @brief Unit test for the high bitdepth CfL prediction kernels returned by
 * av2_cfl_get_predict_hbd_fn():
 * - av2_cfl_get_predict_hbd_fn_ssse3
 * - av2_cfl_get_predict_hbd_fn_avx2
 * - av2_cfl_get_predict_hbd_fn_neon
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/cfl.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using GetPredictFunc = av2_cfl_predict_hbd_fn (*)(TX_SIZE tx_size);

struct CflPredictParam {
    GetPredictFunc get_func;
    SvtCpuFlags required;
};

// Transform sizes in the order of the table in av2_cfl_get_predict_hbd_fn_*.
// av2_cfl_predict_block() only calls the table for sizes up to 32x32.
struct TxDims {
    int tx_size;
    int width;
    int height;
};
static const TxDims kTxDims[] = {{0, 4, 4},
                                 {1, 8, 8},
                                 {2, 16, 16},
                                 {3, 32, 32},
                                 {5, 4, 8},
                                 {6, 8, 4},
                                 {7, 8, 16},
                                 {8, 16, 8},
                                 {9, 16, 32},
                                 {10, 32, 16},
                                 {13, 4, 16},
                                 {14, 16, 4},
                                 {15, 8, 32},
                                 {16, 32, 8},
                                 {19, 4, 32},
                                 {20, 32, 4}};

static const int kBitDepths[] = {8, 10, 12};
// Signalled alphas are at most 16 << CFL_ADD_BITS_ALPHA, derived ones are
// clamped to +-511.
static const int kMaxAlpha = 16 << CFL_ADD_BITS_ALPHA;
static const int kDstStride = 40;
static const int kDstSize = 32 * kDstStride;

class CflPredictTest : public ::testing::TestWithParam<CflPredictParam> {
  public:
    CflPredictTest() : rnd_(0, 65535), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    // pattern 0: random prediction, AC and alpha; 1: flat prediction (the
    // DC case); 2: extreme prediction, AC and alpha values.
    void RunTest(int iterations, int pattern) {
        for (int iter = 0; iter < iterations; ++iter) {
            const int bd = kBitDepths[iter % 3];
            const TxDims &tx =
                kTxDims[(iter / 3) % (sizeof(kTxDims) / sizeof(kTxDims[0]))];
            const int max = (1 << bd) - 1;
            // The AC buffer holds luma in Q3 minus its average.
            const int max_ac = max << 3;

            int alpha;
            if (pattern == 2) {
                alpha = (rnd_.random() & 1) ? kMaxAlpha : -kMaxAlpha;
            } else {
                alpha = (int)(rnd_.random() % (2 * kMaxAlpha + 1)) - kMaxAlpha;
            }
            for (int i = 0; i < CFL_BUF_SQUARE; ++i) {
                if (pattern == 2) {
                    ac_[i] = (int16_t)((rnd_.random() & 1) ? max_ac : -max_ac);
                } else {
                    ac_[i] = (int16_t)((int)(rnd_.random() % (2 * max_ac + 1)) -
                                       max_ac);
                }
            }
            const uint16_t flat = (uint16_t)(rnd_.random() & max);
            for (int i = 0; i < kDstSize; ++i) {
                uint16_t v;
                if (pattern == 1) {
                    v = flat;
                } else if (pattern == 2) {
                    v = (rnd_.random() & 1) ? (uint16_t)max : 0;
                } else {
                    v = (uint16_t)(rnd_.random() & max);
                }
                dst_ref_[i] = dst_tst_[i] = v;
            }

            av2_cfl_get_predict_hbd_fn_c((TX_SIZE)tx.tx_size)(
                ac_, dst_ref_, kDstStride, alpha, bd);
            p_.get_func((TX_SIZE)tx.tx_size)(
                ac_, dst_tst_, kDstStride, alpha, bd);
            // Compare the whole buffer to catch writes outside the block.
            for (int i = 0; i < kDstSize; ++i) {
                ASSERT_EQ(dst_ref_[i], dst_tst_[i])
                    << "iter " << iter << " pattern " << pattern << " bd " << bd
                    << " " << tx.width << "x" << tx.height << " alpha " << alpha
                    << " row " << i / kDstStride << " col " << i % kDstStride;
            }
        }
    }

    SVTRandom rnd_;
    CflPredictParam p_;
    int16_t ac_[CFL_BUF_SQUARE];
    uint16_t dst_ref_[kDstSize];
    uint16_t dst_tst_[kDstSize];
};
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(CflPredictTest);

TEST_P(CflPredictTest, RandomValues) {
    RunTest(10000, 0);
}

TEST_P(CflPredictTest, FlatPrediction) {
    RunTest(2000, 1);
}

TEST_P(CflPredictTest, ExtremeValues) {
    RunTest(2000, 2);
}

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSSE3, CflPredictTest,
                         ::testing::Values(CflPredictParam{
                             av2_cfl_get_predict_hbd_fn_ssse3,
                             SVT_CPU_FLAGS_SSSE3}));
INSTANTIATE_TEST_SUITE_P(AVX2, CflPredictTest,
                         ::testing::Values(CflPredictParam{
                             av2_cfl_get_predict_hbd_fn_avx2,
                             SVT_CPU_FLAGS_AVX2}));
#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, CflPredictTest,
                         ::testing::Values(CflPredictParam{
                             av2_cfl_get_predict_hbd_fn_neon,
                             SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
