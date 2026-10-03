/*
 * Copyright(c) 2019 Netflix, Inc.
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
 * @file WedgeUtilTest.cc
 *
 * @brief Unit test for util functions in wedge prediction:
 * - svt_av2_wedge_compute_delta_squares_avx2
 * - svt_av2_wedge_sse_from_residuals_avx2
 *
 * @author Cidana-Wenyao
 *
 ******************************************************************************/
#include "gtest/gtest.h"
#include "common_utils.h"
#include "utility.h"
#include "aom_dsp_rtcd.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

// Choose the mask sign for a compound predictor.
class WedgeUtilTest : public ::testing::Test {
  public:
    void SetUp() override {
        r0 = (int16_t *)svt_aom_memalign(32, MAX_SB_SQUARE * sizeof(int16_t));
        r1 = (int16_t *)svt_aom_memalign(32, MAX_SB_SQUARE * sizeof(int16_t));
        m = (uint8_t *)svt_aom_memalign(32, MAX_SB_SQUARE);
    }

    void TearDown() override {
        svt_aom_free(r0);
        svt_aom_free(r1);
        svt_aom_free(m);
    }

  protected:
    uint8_t *m;       /* mask */
    int16_t *r0, *r1; /* two predicted residual */
};

#define MAX_MASK_VALUE (1 << WEDGE_WEIGHT_BITS)

// test svt_av2_wedge_compute_delta_squares
using WedgeComputeDeltaSquaresFunc = void (*)(int16_t *d, const int16_t *a,
                                              const int16_t *b, int N);

class WedgeComputeDeltaSquaresTest
    : public WedgeUtilTest,
      public ::testing::WithParamInterface<WedgeComputeDeltaSquaresFunc> {
  protected:
    WedgeComputeDeltaSquaresTest() : test_func_(GetParam()) {
    }

    void ComputeDeltaSquareTest() {
        const int iterations = 10000;
        SVTRandom rnd(13, true);  // max residual is 13-bit
        SVTRandom n_rnd(1, MAX_SB_SQUARE / 64);
        DECLARE_ALIGNED(32, int16_t, ref_diff[MAX_SB_SQUARE]);
        DECLARE_ALIGNED(32, int16_t, tst_diff[MAX_SB_SQUARE]);

        for (int k = 0; k < iterations; ++k) {
            // populate the residual buffer randomly
            for (int i = 0; i < MAX_SB_SQUARE; ++i) {
                r0[i] = rnd.random();
                r1[i] = rnd.random();
            }
            memset(ref_diff, 0, sizeof(ref_diff));
            memset(tst_diff, 0, sizeof(ref_diff));

            // N should be multiple of 64, required by
            // svt_av2_wedge_compute_delta_squares
            const int N = 64 * n_rnd.random();

            svt_av2_wedge_compute_delta_squares_c(ref_diff, r0, r1, N);
            test_func_(tst_diff, r0, r1, N);

            // check the output
            for (int i = 0; i < N; ++i) {
                ASSERT_EQ(ref_diff[i], tst_diff[i])
                    << "unit test for svt_av2_wedge_compute_delta_squares "
                       "fail at "
                       "iteration "
                    << k;
            }
        }
    }

    WedgeComputeDeltaSquaresFunc test_func_;
};

// element-by-element calculate the difference of square
TEST_P(WedgeComputeDeltaSquaresTest, ComputeDeltaSquareTest) {
    ComputeDeltaSquareTest();
}

#if ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, WedgeComputeDeltaSquaresTest,
    ::testing::Values(svt_av2_wedge_compute_delta_squares_avx2));
#endif  // ARCH_X86_64

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, WedgeComputeDeltaSquaresTest,
    ::testing::Values(svt_av2_wedge_compute_delta_squares_neon));
#endif  // ARCH_AARCH64

// test svt_av2_wedge_sse_from_residuals
using WedgeSseFromResidualsFunc = uint64_t (*)(const int16_t *r1,
                                               const int16_t *d,
                                               const uint8_t *m, int N);

class WedgeSseFromResidualsTest
    : public WedgeUtilTest,
      public ::testing::WithParamInterface<WedgeSseFromResidualsFunc> {
  protected:
    WedgeSseFromResidualsTest() : test_func_(GetParam()) {
    }

    void SseFromResidualRandomTest() {
        const int iterations = 10000;
        SVTRandom rnd(13, true);             // max residual is 13-bit
        SVTRandom m_rnd(0, MAX_MASK_VALUE);  // [0, MAX_MASK_VALUE]
        SVTRandom n_rnd(1, MAX_SB_SQUARE / 64);

        for (int k = 0; k < iterations; ++k) {
            // populate the residual buffer randomly
            for (int i = 0; i < MAX_SB_SQUARE; ++i) {
                r0[i] = rnd.random();
                r1[i] = rnd.random();
                m[i] = m_rnd.random();
            }

            // N should be multiple of 64, required by
            // svt_av2_wedge_sse_from_residuals
            const int N = 64 * n_rnd.random();

            uint64_t ref_sse = svt_av2_wedge_sse_from_residuals_c(r0, r1, m, N);
            uint64_t tst_sse = test_func_(r0, r1, m, N);

            // check output
            ASSERT_EQ(ref_sse, tst_sse)
                << "unit test for svt_av2_wedge_sse_from_residuals fail at "
                   "iteration "
                << k;
        }
    }

    void SseFromResidualExtremeTest() {
        const int int_13bit_max = (1 << 12) - 1;
        SVTRandom rnd(13, true);             // max residual is 13-bit
        SVTRandom m_rnd(0, MAX_MASK_VALUE);  // [0, MAX_MASK_VALUE]
        SVTRandom n_rnd(1, MAX_SB_SQUARE / 64);

        for (int k = 0; k < 4; ++k) {
            switch (k) {
            case 0:
                for (int i = 0; i < MAX_SB_SQUARE; ++i) {
                    r0[i] = 0;
                    r1[i] = int_13bit_max;
                }
                break;
            case 1:
                for (int i = 0; i < MAX_SB_SQUARE; ++i) {
                    r0[i] = int_13bit_max;
                    r1[i] = 0;
                }
                break;
            case 2:
                for (int i = 0; i < MAX_SB_SQUARE; ++i) {
                    r0[i] = -int_13bit_max;
                    r1[i] = 0;
                }
                break;
            case 3:
                for (int i = 0; i < MAX_SB_SQUARE; ++i) {
                    r0[i] = 0;
                    r1[i] = -int_13bit_max;
                }
                break;
            default: assert(0); break;
            }

            for (int i = 0; i < MAX_SB_SQUARE; ++i)
                m[i] = MAX_MASK_VALUE;

            // N should be multiple of 64, required by
            // svt_av2_wedge_sse_from_residuals
            const int N = 64 * n_rnd.random();

            uint64_t ref_sse = svt_av2_wedge_sse_from_residuals_c(r0, r1, m, N);
            uint64_t tst_sse = test_func_(r0, r1, m, N);

            // check output
            ASSERT_EQ(ref_sse, tst_sse)
                << "unit test for svt_av2_wedge_sse_from_residuals fail at "
                   "iteration "
                << k;
        }
    }

    WedgeSseFromResidualsFunc test_func_;
};

// calculate the sse of two prediction combined with mask m
TEST_P(WedgeSseFromResidualsTest, RandomTest) {
    SseFromResidualRandomTest();
}

TEST_P(WedgeSseFromResidualsTest, ExtremeTest) {
    SseFromResidualExtremeTest();
}

#if ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    SSE2, WedgeSseFromResidualsTest,
    ::testing::Values(svt_av2_wedge_sse_from_residuals_sse2));

INSTANTIATE_TEST_SUITE_P(
    AVX2, WedgeSseFromResidualsTest,
    ::testing::Values(svt_av2_wedge_sse_from_residuals_avx2));
#endif  // ARCH_X86_64

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, WedgeSseFromResidualsTest,
    ::testing::Values(svt_av2_wedge_sse_from_residuals_neon));

#if HAVE_SVE
INSTANTIATE_TEST_SUITE_P(
    SVE, WedgeSseFromResidualsTest,
    ::testing::Values(svt_av2_wedge_sse_from_residuals_sve));
#endif
#endif  // ARCH_AARCH64

}  // namespace
