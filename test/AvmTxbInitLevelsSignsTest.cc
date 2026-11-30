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
 * @file AvmTxbInitLevelsSignsTest.cc
 *
 * @brief Unit test for the FSC level/sign initialization kernels
 * (av2_txb_init_levels_signs) against the C reference:
 * - av2_txb_init_levels_signs_sse4_1
 * - av2_txb_init_levels_signs_avx2
 * - av2_txb_init_levels_signs_neon
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "av2/common/enums.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using InitLevelsSignsFunc = void (*)(const tran_low_t *const coeff,
                                     const int width, const int height,
                                     uint8_t *const levels,
                                     int8_t *const signs);

struct InitLevelsSignsParam {
    InitLevelsSignsFunc tst_func;
    SvtCpuFlags required;
};

class AvmTxbInitLevelsSignsTest
    : public ::testing::TestWithParam<InitLevelsSignsParam> {
  public:
    AvmTxbInitLevelsSignsTest() : rnd_(0, 1 << 30), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    // Mostly zeros and small levels (the FSC case), plus values beyond the
    // int8 saturation point. Like avm test/encodetxb_test.cc, magnitudes stay
    // within the int16 range: the x86 kernels saturate through int16.
    tran_low_t RandomCoeff() {
        const uint32_t r = rnd_.random();
        const int sign = (r & 1) ? -1 : 1;
        switch ((r >> 1) % 8) {
        case 0:
        case 1:
        case 2: return 0;
        case 3:
        case 4: return sign * (tran_low_t)((r >> 4) % 4);
        case 5: return sign * (tran_low_t)((r >> 4) % 200);
        case 6: return sign * (tran_low_t)((r >> 4) % 2000);
        default: return sign * (tran_low_t)((r >> 4) % 32767);
        }
    }

    void RunOne(int width, int height) {
        const int stride = width + TX_PAD_LEFT;
        for (int i = 0; i < width * height; ++i) {
            coeff_[i] = RandomCoeff();
        }
        memset(ref_levels_, 0xAA, sizeof(ref_levels_));
        memset(tst_levels_, 0x55, sizeof(tst_levels_));
        memset(ref_signs_, 0xAA, sizeof(ref_signs_));
        memset(tst_signs_, 0x55, sizeof(tst_signs_));
        av2_txb_init_levels_signs_c(
            coeff_, width, height, ref_levels_, ref_signs_);
        p_.tst_func(coeff_, width, height, tst_levels_, tst_signs_);

        // Levels: the whole padded area (top, left and bottom padding included)
        // is read by the context derivation.
        const int rows = TX_PAD_TOP + height + TX_PAD_BOTTOM;
        for (int i = 0; i < rows * stride; ++i) {
            ASSERT_EQ(ref_levels_[i], tst_levels_[i])
                << "levels mismatch " << width << "x" << height << " at row "
                << i / stride << " col " << i % stride;
        }
        // Signs: only read where the level is nonzero (get_sign_skip).
        for (int r = 0; r < height; ++r) {
            for (int c = 0; c < width; ++c) {
                const int idx = (TX_PAD_TOP + r) * stride + TX_PAD_LEFT + c;
                if (ref_levels_[idx]) {
                    ASSERT_EQ(ref_signs_[idx], tst_signs_[idx])
                        << "signs mismatch " << width << "x" << height << " at "
                        << r << "," << c;
                }
            }
        }
    }

    void RunRandomTest(int iterations) {
        static const int kDims[] = {4, 8, 16, 32};
        for (int w : kDims) {
            for (int h : kDims) {
                for (int iter = 0; iter < iterations; ++iter) {
                    RunOne(w, h);
                    if (HasFatalFailure())
                        return;
                }
            }
        }
    }

    SVTRandom rnd_;
    InitLevelsSignsParam p_;
    tran_low_t coeff_[32 * 32];
    uint8_t ref_levels_[TX_PAD_2D];
    uint8_t tst_levels_[TX_PAD_2D];
    int8_t ref_signs_[TX_PAD_2D];
    int8_t tst_signs_[TX_PAD_2D];
};

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmTxbInitLevelsSignsTest);

TEST_P(AvmTxbInitLevelsSignsTest, MatchesC) {
    RunRandomTest(200);
}

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSE4_1, AvmTxbInitLevelsSignsTest,
                         ::testing::Values(InitLevelsSignsParam{
                             av2_txb_init_levels_signs_sse4_1,
                             SVT_CPU_FLAGS_SSE4_1}));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmTxbInitLevelsSignsTest,
                         ::testing::Values(InitLevelsSignsParam{
                             av2_txb_init_levels_signs_avx2,
                             SVT_CPU_FLAGS_AVX2}));
#endif  // ARCH_X86_64

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmTxbInitLevelsSignsTest,
                         ::testing::Values(InitLevelsSignsParam{
                             av2_txb_init_levels_signs_neon,
                             SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
