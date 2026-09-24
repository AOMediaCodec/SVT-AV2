/*
 * Copyright (c) 2025, Alliance for Open Media. All rights reserved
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
 * @file AvmIntraDipTest.cc
 *
 * @brief Unit test for the avm data-driven intra prediction (DIP) kernels
 * (adapted from avm test/intra_matrix_test.cc):
 * - av2_dip_matrix_multiplication_avx2
 * - resample_output_avx2
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/intra_dip.h"
#include "av2/common/intra_matrix.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using MatrixMultFunc = void (*)(const uint16_t *A, const uint16_t *B,
                                uint16_t *C, int bd);
using ResampleOutputFunc = void (*)(uint16_t *dst, int dst_stride,
                                    const uint16_t *above_row,
                                    const uint16_t *left_col,
                                    uint16_t *ml_output, int bw_log2,
                                    int bh_log2, int transpose);

static const int kBitDepths[] = {8, 10, 12};

//////////////////////////////////////////////////////////////////////////////
// av2_dip_matrix_multiplication
//////////////////////////////////////////////////////////////////////////////

struct MatrixMultParam {
    MatrixMultFunc tst_func;
    SvtCpuFlags required;
};

class AvmDipMatrixMultTest : public ::testing::TestWithParam<MatrixMultParam> {
  public:
    AvmDipMatrixMultTest() : rnd_(0, 65535), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    void RunRandomTest(int iterations) {
        for (int iter = 0; iter < iterations; ++iter) {
            const int bd = kBitDepths[iter % 3];
            const int mode = (iter / 3) % INTRA_DIP_MODE_CNT;
            // The features are averages of neighbouring pixels (< 1 << bd).
            // The kernel reads DIP_COLS of them; the ones past DIP_FEATURES
            // must not matter, so they are filled with random values too.
            for (int i = 0; i < DIP_COLS; ++i) {
                feat_[i] = (uint16_t)(rnd_.random() & ((1 << bd) - 1));
            }
            for (int i = DIP_FEATURES; i < DIP_COLS; ++i) {
                feat_[i] = (uint16_t)rnd_.random();
            }
            const uint16_t *A = &av2_intra_matrix_weights[mode][0][0];
            av2_dip_matrix_multiplication_c(A, feat_, ref_, bd);
            p_.tst_func(A, feat_, tst_, bd);
            for (int i = 0; i < DIP_ROWS; ++i) {
                ASSERT_EQ(ref_[i], tst_[i])
                    << "iter " << iter << " bd " << bd << " mode " << mode
                    << " index " << i;
            }
        }
    }

    SVTRandom rnd_;
    MatrixMultParam p_;
    uint16_t feat_[DIP_COLS];
    uint16_t ref_[DIP_ROWS];
    uint16_t tst_[DIP_ROWS];
};

TEST_P(AvmDipMatrixMultTest, RandomValues) {
    RunRandomTest(1000000);
}

//////////////////////////////////////////////////////////////////////////////
// resample_output
//////////////////////////////////////////////////////////////////////////////

struct ResampleParam {
    ResampleOutputFunc tst_func;
    SvtCpuFlags required;
};

class AvmDipResampleOutputTest
    : public ::testing::TestWithParam<ResampleParam> {
  public:
    AvmDipResampleOutputTest() : rnd_(0, 65535), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    static const int kMaxDim = 64;
    static const int kStride = kMaxDim;
    // above_row[-1] .. above_row[2 * kMaxDim - 1], same for left_col
    static const int kEdgeSize = 2 * kMaxDim + 1;

    void RunRandomTest(int iterations) {
        for (int bw_log2 = 2; bw_log2 <= 6; ++bw_log2) {
            for (int bh_log2 = 2; bh_log2 <= 6; ++bh_log2) {
                for (int transpose = 0; transpose < 2; ++transpose) {
                    for (int iter = 0; iter < iterations; ++iter) {
                        const int bd = kBitDepths[iter % 3];
                        RunOne(bw_log2, bh_log2, transpose, bd);
                        if (HasFatalFailure())
                            return;
                    }
                }
            }
        }
    }

    void RunOne(int bw_log2, int bh_log2, int transpose, int bd) {
        const int max_val = (1 << bd) - 1;
        for (int i = 0; i < kEdgeSize; ++i) {
            above_data_[i] = (uint16_t)(rnd_.random() & max_val);
            left_data_[i] = (uint16_t)(rnd_.random() & max_val);
        }
        // The top-left corner is shared between above_row[-1] and
        // left_col[-1]
        left_data_[0] = above_data_[0];
        // ml_output is clipped to the bit depth
        // (av2_dip_matrix_multiplication)
        for (int i = 0; i < 64; ++i) {
            ml_output_[i] = (uint16_t)(rnd_.random() & max_val);
        }
        // Same initial destination content, so that any pixel one of the
        // functions does not write is caught as well
        for (int i = 0; i < kMaxDim * kStride; ++i) {
            dst_ref_[i] = dst_tst_[i] = (uint16_t)rnd_.random();
        }

        resample_output_c(dst_ref_,
                          kStride,
                          above_data_ + 1,
                          left_data_ + 1,
                          ml_output_,
                          bw_log2,
                          bh_log2,
                          transpose);
        p_.tst_func(dst_tst_,
                    kStride,
                    above_data_ + 1,
                    left_data_ + 1,
                    ml_output_,
                    bw_log2,
                    bh_log2,
                    transpose);

        for (int r = 0; r < kMaxDim; ++r) {
            for (int c = 0; c < kMaxDim; ++c) {
                ASSERT_EQ(dst_ref_[r * kStride + c], dst_tst_[r * kStride + c])
                    << "mismatch at (" << c << ", " << r << ") for block "
                    << (1 << bw_log2) << "x" << (1 << bh_log2) << " transpose "
                    << transpose << " bd " << bd;
            }
        }
    }

    SVTRandom rnd_;
    ResampleParam p_;
    uint16_t above_data_[kEdgeSize];
    uint16_t left_data_[kEdgeSize];
    uint16_t ml_output_[64];
    uint16_t dst_ref_[kMaxDim * kStride];
    uint16_t dst_tst_[kMaxDim * kStride];
};

TEST_P(AvmDipResampleOutputTest, RandomValues) {
    RunRandomTest(300);
}

#ifdef ARCH_X86_64

INSTANTIATE_TEST_SUITE_P(AVX2, AvmDipMatrixMultTest,
                         ::testing::Values(MatrixMultParam{
                             av2_dip_matrix_multiplication_avx2,
                             SVT_CPU_FLAGS_AVX2}));

INSTANTIATE_TEST_SUITE_P(AVX2, AvmDipResampleOutputTest,
                         ::testing::Values(ResampleParam{resample_output_avx2,
                                                         SVT_CPU_FLAGS_AVX2}));

#endif  // ARCH_X86_64

}  // namespace
