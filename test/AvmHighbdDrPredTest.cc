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
 * @file AvmHighbdDrPredTest.cc
 *
 * @brief Unit test for the high bit-depth directional intra predictors
 * (av2_highbd_dr_prediction_z{1,2,3}) against the C reference:
 * - av2_highbd_dr_prediction_z{1,2,3}_neon
 *
 * All block sizes from 4x4 to 64x64, every derivative of
 * dr_intra_derivative[] (as used for the first and second predictors),
 * mrl_index 0-3, bit depths 8/10/12, random and extreme edges. The whole
 * destination buffer must match.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "av2/common/av2_common_int.h"
#include "random.h"
#include "svt_time.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using HbdDrPredFunc = void (*)(uint16_t *dst, ptrdiff_t stride, int bw, int bh,
                               const uint16_t *above, const uint16_t *left,
                               int dx, int dy, int bd, int mrl_index);

struct HbdDrPredParam {
    int zone;  // 1, 2 or 3
    HbdDrPredFunc ref_func;
    HbdDrPredFunc tst_func;
    SvtCpuFlags required;
};

enum { kRandom = 0, kMax, kZero, kAlternate, kRamp, kNumPatterns };

static const int kSizes[5] = {4, 8, 16, 32, 64};
static const int kEdgeOffset = 32;        // as in the encoder (above_data + 32)
static const int kEdgeLen = 64 * 2 + 64;  // NUM_INTRA_NEIGHBOUR_PIXELS
static const int kDstStride = 64 + 16;
static const int kDstRows = 64;

class AvmHighbdDrPredTest : public ::testing::TestWithParam<HbdDrPredParam> {
  public:
    AvmHighbdDrPredTest() : rnd_(0, 0x7fffffff), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    void FillEdges(int pattern, int bd) {
        const int max = (1 << bd) - 1;
        for (int i = 0; i < kEdgeLen; i++) {
            uint16_t a, l;
            switch (pattern) {
            case kRandom:
                a = (uint16_t)(rnd_.random() & max);
                l = (uint16_t)(rnd_.random() & max);
                break;
            case kMax: a = l = (uint16_t)max; break;
            case kZero: a = l = 0; break;
            case kAlternate:
                a = (uint16_t)((i & 1) ? max : 0);
                l = (uint16_t)((i & 1) ? 0 : max);
                break;
            default:
                a = (uint16_t)((i * 37) & max);
                l = (uint16_t)(max - ((i * 23) & max));
                break;
            }
            above_data_[i] = a;
            left_data_[i] = l;
        }
    }

    void RunOne(int bw, int bh, int dx, int dy, int bd, int mrl_index) {
        for (int i = 0; i < kDstRows * kDstStride; i++) {
            dst_ref_[i] = dst_tst_[i] = (uint16_t)(0xa5a5 + i);
        }
        const uint16_t *above = above_data_ + kEdgeOffset;
        const uint16_t *left = left_data_ + kEdgeOffset;
        p_.ref_func(
            dst_ref_, kDstStride, bw, bh, above, left, dx, dy, bd, mrl_index);
        p_.tst_func(
            dst_tst_, kDstStride, bw, bh, above, left, dx, dy, bd, mrl_index);
        for (int i = 0; i < kDstRows * kDstStride; i++) {
            ASSERT_EQ(dst_ref_[i], dst_tst_[i])
                << "zone " << p_.zone << " " << bw << "x" << bh << " dx " << dx
                << " dy " << dy << " bd " << bd << " mrl " << mrl_index
                << " at row " << i / kDstStride << " col " << i % kDstStride;
        }
    }

    // Calls fn(dx, dy) for every derivative pair the encoder can pass to this
    // zone.
    template <typename F>
    void ForEachDerivative(F fn) {
        for (int a = 1; a < 90; a++) {
            const int d = dr_intra_derivative[a];
            if (d == 0) {
                continue;
            }
            if (p_.zone == 1) {
                fn(d, 1);
            } else if (p_.zone == 3) {
                fn(1, d);
            } else {
                // angle 90 + a: dx = derivative[90 - a], dy = derivative[a]
                const int dx = dr_intra_derivative[90 - a];
                if (dx != 0) {
                    fn(dx, d);
                }
            }
        }
    }

    void RunAll(int pattern) {
        for (int bd : {8, 10, 12}) {
            for (int bw : kSizes) {
                for (int bh : kSizes) {
                    for (int mrl = 0; mrl < MRL_LINE_NUMBER; mrl++) {
                        FillEdges(pattern, bd);
                        ForEachDerivative([&](int dx, int dy) {
                            RunOne(bw, bh, dx, dy, bd, mrl);
                        });
                        if (HasFatalFailure()) {
                            return;
                        }
                    }
                }
            }
        }
    }

    SVTRandom rnd_;
    HbdDrPredParam p_;
    uint16_t above_data_[kEdgeLen];
    uint16_t left_data_[kEdgeLen];
    uint16_t dst_ref_[kDstRows * kDstStride];
    uint16_t dst_tst_[kDstRows * kDstStride];
};

TEST_P(AvmHighbdDrPredTest, MatchesCRandom) {
    for (int iter = 0; iter < 3; iter++) {
        RunAll(kRandom);
        if (HasFatalFailure()) {
            return;
        }
    }
}

TEST_P(AvmHighbdDrPredTest, MatchesCExtreme) {
    for (int pattern = kMax; pattern < kNumPatterns; pattern++) {
        RunAll(pattern);
        if (HasFatalFailure()) {
            return;
        }
    }
}

TEST_P(AvmHighbdDrPredTest, DISABLED_Speed) {
    FillEdges(kRandom, 10);
    for (int bw : kSizes) {
        for (int bh : kSizes) {
            if (bw * 4 < bh || bh * 4 < bw) {
                continue;
            }
            const int iters = 800000 / (bw * bh);
            double t[2];
            for (int f = 0; f < 2; f++) {
                const HbdDrPredFunc fn = f ? p_.tst_func : p_.ref_func;
                uint64_t s0, u0, s1, u1;
                svt_av2_get_time(&s0, &u0);
                for (int it = 0; it < iters; it++) {
                    ForEachDerivative([&](int dx, int dy) {
                        fn(dst_tst_,
                           kDstStride,
                           bw,
                           bh,
                           above_data_ + kEdgeOffset,
                           left_data_ + kEdgeOffset,
                           dx,
                           dy,
                           10,
                           0);
                    });
                }
                svt_av2_get_time(&s1, &u1);
                t[f] = svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
            }
            printf("z%d %2dx%-2d: C %8.2f ms, opt %8.2f ms, x%.2f\n",
                   p_.zone,
                   bw,
                   bh,
                   t[0],
                   t[1],
                   t[0] / t[1]);
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdDrPredTest);

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, AvmHighbdDrPredTest,
    ::testing::Values(HbdDrPredParam{1,
                                     av2_highbd_dr_prediction_z1_c,
                                     av2_highbd_dr_prediction_z1_neon,
                                     SVT_CPU_FLAGS_NEON},
                      HbdDrPredParam{2,
                                     av2_highbd_dr_prediction_z2_c,
                                     av2_highbd_dr_prediction_z2_neon,
                                     SVT_CPU_FLAGS_NEON},
                      HbdDrPredParam{3,
                                     av2_highbd_dr_prediction_z3_c,
                                     av2_highbd_dr_prediction_z3_neon,
                                     SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
