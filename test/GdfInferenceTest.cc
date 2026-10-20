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
 * @file GdfInferenceTest.cc
 *
 * @brief Unit test for the GDF inference kernel (gdf_inference_unit) against
 * the C reference:
 * - gdf_inference_unit_neon
 *
 * Every unit size up to 64x64, all QP/reference-distance tables, bit depths
 * 8/10/12, random and extreme samples, gradients and classes. The whole error
 * buffer, including the stride margin, must match.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "av2/common/gdf_block.h"
#include "random.h"
#include "svt_time.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using GdfInferenceFunc = void (*)(
    const int i_min, const int i_max, const int j_min, const int j_max,
    const int qp_idx, const uint16_t *rec_pnt, const int rec_stride,
    uint16_t *const *gdf_lap_pnt, const int gdf_lap_stride,
    const uint32_t *gdf_cls_pnt, const int gdf_cls_stride, int16_t *err_pnt,
    const int err_stride, const int pxl_shift, const int ref_dst_idx);

struct GdfInferenceParam {
    GdfInferenceFunc tst_func;
    SvtCpuFlags required;
};

// Sample patterns.
enum {
    kRandom = 0,  // uniform in [0, max]
    kSmooth,      // small deviations around a random level
    kMax,         // all samples at max
    kZero,        // all samples zero
    kChecker,     // 0/max checkerboard
    kStripes,     // 0/max alternating rows
    kFull16,      // uniform 16-bit, beyond the bit depth
    kNumPatterns
};

static const int kUnit = 64;    // largest unit (GDF_TEST_STRIPE_SIZE)
static const int kBorder = 16;  // >= guided sample reach + vector overread
static const int kRecStride = kUnit + 2 * kBorder + 4;
static const int kRecRows = kUnit + 2 * kBorder;
static const int kLapStride = kUnit + 16;  // as in init_gdf()
static const int kClsStride = kUnit / 2 + 16;
static const int kErrStride = kUnit + 16;
static const int kLapRows = kUnit / 2 + 2;

class GdfInferenceTest : public ::testing::TestWithParam<GdfInferenceParam> {
  public:
    GdfInferenceTest() : rnd_(0, 0x7fffffff), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        for (int g = 0; g < GDF_NET_INP_GRD_NUM; g++) {
            lap_ptr_[g] = lap_[g];
        }
    }

  protected:
    int Rand(int n) {
        return rnd_.random() % n;
    }

    int Sample(int pattern, int max, int level, int r, int c) {
        switch (pattern) {
        case kRandom: return Rand(max + 1);
        case kSmooth: {
            const int v = level + Rand(17) - 8;
            return v < 0 ? 0 : v > max ? max : v;
        }
        case kMax: return max;
        case kZero: return 0;
        case kChecker: return ((r + c) & 1) ? max : 0;
        case kStripes: return (r & 1) ? max : 0;
        default: return Rand(65536);
        }
    }

    // bd: sample bit depth. In the encoder samples above 10 bits are shifted
    // down to 10 bits; 12-bit samples are passed here unshifted as a stress.
    void Fill(int pattern, int bd, int lap_pattern, int cls_pattern) {
        const int max = (1 << bd) - 1;
        const int level = Rand(max + 1);
        for (int r = 0; r < kRecRows; r++) {
            for (int c = 0; c < kRecStride; c++) {
                rec_[r * kRecStride + c] =
                    (uint16_t)Sample(pattern, max, level, r, c);
            }
        }
        // Gradients are 2x2 sums masked to 14 (8-bit) or 16 bits.
        const int lap_max = bd < 10 ? (1 << (16 - (10 - bd))) - 1 : 0xffff;
        const int lap_level = Rand(lap_max + 1);
        for (int g = 0; g < GDF_NET_INP_GRD_NUM; g++) {
            for (int r = 0; r < kLapRows; r++) {
                for (int c = 0; c < kLapStride; c++) {
                    lap_[g][r * kLapStride + c] =
                        (uint16_t)Sample(lap_pattern, lap_max, lap_level, r, c);
                }
            }
        }
        for (int r = 0; r < kLapRows; r++) {
            for (int c = 0; c < kClsStride; c++) {
                uint32_t v;
                if (cls_pattern < GDF_TRAIN_CLS_NUM) {
                    v = (uint32_t)cls_pattern;
                } else {
                    v = (uint32_t)Rand(GDF_TRAIN_CLS_NUM);
                }
                cls_[r * kClsStride + c] = v;
            }
        }
    }

    void RunOne(int w, int h, int qp_idx, int ref_dst_idx, int pxl_shift) {
        for (int i = 0; i < kUnit * kErrStride; i++) {
            err_ref_[i] = err_tst_[i] = (int16_t)(0x5a5a + i);
        }
        const uint16_t *rec = rec_ + kBorder * kRecStride + kBorder;
        gdf_inference_unit_c(0,
                             h,
                             0,
                             w,
                             qp_idx,
                             rec,
                             kRecStride,
                             lap_ptr_,
                             kLapStride,
                             cls_,
                             kClsStride,
                             err_ref_,
                             kErrStride,
                             pxl_shift,
                             ref_dst_idx);
        p_.tst_func(0,
                    h,
                    0,
                    w,
                    qp_idx,
                    rec,
                    kRecStride,
                    lap_ptr_,
                    kLapStride,
                    cls_,
                    kClsStride,
                    err_tst_,
                    kErrStride,
                    pxl_shift,
                    ref_dst_idx);
        for (int i = 0; i < kUnit * kErrStride; i++) {
            ASSERT_EQ(err_ref_[i], err_tst_[i])
                << "w " << w << " h " << h << " qp_idx " << qp_idx
                << " ref_dst_idx " << ref_dst_idx << " pxl_shift " << pxl_shift
                << " at row " << i / kErrStride << " col " << i % kErrStride;
        }
    }

    static int PxlShift(int bd) {
        return GDF_TEST_INP_PREC -
               (bd < GDF_TEST_INP_PREC ? bd : GDF_TEST_INP_PREC);
    }

    SVTRandom rnd_;
    GdfInferenceParam p_;
    uint16_t rec_[kRecRows * kRecStride];
    uint16_t lap_[GDF_NET_INP_GRD_NUM][kLapRows * kLapStride];
    uint16_t *lap_ptr_[GDF_NET_INP_GRD_NUM];
    uint32_t cls_[kLapRows * kClsStride];
    int16_t err_ref_[kUnit * kErrStride];
    int16_t err_tst_[kUnit * kErrStride];
};

static const int kBitDepths[3] = {8, 10, 12};

// Every unit size (even sizes as used by the encoder, plus odd ones).
TEST_P(GdfInferenceTest, AllUnitSizes) {
    int n = 0;
    for (int h = 1; h <= kUnit; h++) {
        for (int w = 1; w <= kUnit; w++, n++) {
            const int bd = kBitDepths[n % 3];
            Fill(kRandom, bd, kRandom, GDF_TRAIN_CLS_NUM);
            RunOne(w,
                   h,
                   Rand(GDF_TRAIN_QP_NUM),
                   Rand(GDF_TRAIN_REFDST_NUM + 1),
                   PxlShift(bd));
            if (HasFatalFailure()) {
                return;
            }
        }
    }
}

// Every QP / reference-distance table at each bit depth.
TEST_P(GdfInferenceTest, AllTables) {
    static const int kSizes[][2] = {
        {64, 64}, {62, 56}, {6, 10}, {64, 8}, {8, 64}, {34, 2}};
    for (int bd : kBitDepths) {
        for (int ref_dst_idx = 0; ref_dst_idx <= GDF_TRAIN_REFDST_NUM;
             ref_dst_idx++) {
            for (int qp_idx = 0; qp_idx < GDF_TRAIN_QP_NUM; qp_idx++) {
                for (const auto &s : kSizes) {
                    for (int iter = 0; iter < 2; iter++) {
                        Fill(iter ? kSmooth : kRandom,
                             bd,
                             kRandom,
                             GDF_TRAIN_CLS_NUM);
                        RunOne(s[0], s[1], qp_idx, ref_dst_idx, PxlShift(bd));
                        if (HasFatalFailure()) {
                            return;
                        }
                    }
                }
            }
        }
    }
}

// Extreme sample/gradient patterns, fixed and random classes, all tables.
TEST_P(GdfInferenceTest, ExtremeInputs) {
    for (int bd : kBitDepths) {
        for (int pattern = 0; pattern < kNumPatterns; pattern++) {
            for (int lap_pattern = 0; lap_pattern < kNumPatterns;
                 lap_pattern++) {
                for (int cls = 0; cls <= GDF_TRAIN_CLS_NUM; cls++) {
                    Fill(pattern, bd, lap_pattern, cls);
                    const int ref_dst_idx = Rand(GDF_TRAIN_REFDST_NUM + 1);
                    const int qp_idx = Rand(GDF_TRAIN_QP_NUM);
                    RunOne(kUnit, kUnit, qp_idx, ref_dst_idx, PxlShift(bd));
                    RunOne(30, 22, qp_idx, ref_dst_idx, PxlShift(bd));
                    if (HasFatalFailure()) {
                        return;
                    }
                }
            }
        }
    }
}

// Other pixel shifts (9-bit, and the largest the kernel vectorizes).
TEST_P(GdfInferenceTest, OtherShifts) {
    for (int pxl_shift = 0; pxl_shift <= 4; pxl_shift++) {
        for (int pattern = 0; pattern < kNumPatterns; pattern++) {
            Fill(pattern,
                 GDF_TEST_INP_PREC - pxl_shift,
                 pattern,
                 GDF_TRAIN_CLS_NUM);
            for (int ref_dst_idx = 0; ref_dst_idx <= GDF_TRAIN_REFDST_NUM;
                 ref_dst_idx++) {
                RunOne(kUnit,
                       kUnit,
                       Rand(GDF_TRAIN_QP_NUM),
                       ref_dst_idx,
                       pxl_shift);
                RunOne(14, 12, Rand(GDF_TRAIN_QP_NUM), ref_dst_idx, pxl_shift);
                if (HasFatalFailure()) {
                    return;
                }
            }
        }
    }
}

TEST_P(GdfInferenceTest, DISABLED_Speed) {
    const int iters = 2000;
    for (int bd : {8, 10}) {
        for (int ref_dst_idx : {0, 3}) {
            Fill(kRandom, bd, kRandom, GDF_TRAIN_CLS_NUM);
            const uint16_t *rec = rec_ + kBorder * kRecStride + kBorder;
            double t[2];
            for (int f = 0; f < 2; f++) {
                const GdfInferenceFunc fn =
                    f ? p_.tst_func : gdf_inference_unit_c;
                uint64_t s0, u0, s1, u1;
                svt_av2_get_time(&s0, &u0);
                for (int it = 0; it < iters; it++) {
                    fn(0,
                       kUnit,
                       0,
                       kUnit,
                       it % GDF_TRAIN_QP_NUM,
                       rec,
                       kRecStride,
                       lap_ptr_,
                       kLapStride,
                       cls_,
                       kClsStride,
                       err_tst_,
                       kErrStride,
                       PxlShift(bd),
                       ref_dst_idx);
                }
                svt_av2_get_time(&s1, &u1);
                t[f] = svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
            }
            printf(
                "gdf_inference_unit 64x64 bd %d %s: C %.2f ms, opt %.2f ms, "
                "x%.2f\n",
                bd,
                ref_dst_idx ? "inter" : "intra",
                t[0],
                t[1],
                t[0] / t[1]);
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(GdfInferenceTest);

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, GdfInferenceTest,
                         ::testing::Values(GdfInferenceParam{
                             gdf_inference_unit_neon, SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
