/*
 * Copyright(c) 2026 Intel Corporation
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
 * @file AvmLbdIntraPredTest.cc
 *
 * @brief Unit test for the 8-bit AV2 non-directional intra predictors:
 * - avm_{v, h, paeth, smooth, smooth_v, smooth_h, dc_128, dc_left, dc_top, dc,
 *   ibp_dc_left, ibp_dc_top, ibp_dc}_predictor_wxh_c
 * - svt_aom_{v, h, paeth, dc_128, dc_left, dc_top}_predictor_wxh_c and the
 *   square svt_aom_dc_predictor_wxh_c, which the 8-bit AV2 path reuses (their
 *   SIMD versions are checked against them in intrapred_test.cc)
 * - avm_{smooth, smooth_v, smooth_h}_predictor_wxh_avx2 and the rectangular
 *   avm_dc_predictor_wxh_avx2
 *
 * Test strategy:
 * The 8-bit predictor must produce exactly the samples of its
 * avm_highbd_ twin at bd = 8, which is what the encoder runs today for 8-bit
 * content. Both get the same random (and extreme) 8-bit neighbours; the IBP
 * predictors blend into the destination in place, so both destinations start
 * from the same random 8-bit block.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "avm_dsp/intrapred.h"
#include "random.h"
#include "svt_time.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using LbdPredFunc = void (*)(uint8_t *dst, ptrdiff_t stride,
                             const uint8_t *above, const uint8_t *left);
using HbdPredFunc = void (*)(uint16_t *dst, ptrdiff_t stride,
                             const uint16_t *above, const uint16_t *left,
                             int32_t bd);

using AvmLbdIntraPredParam = std::tuple<int,         /**< width */
                                        int,         /**< height */
                                        HbdPredFunc, /**< reference */
                                        LbdPredFunc, /**< test function */
                                        bool>;       /**< in-place blend */

// The predictors read above[-1] (top-left) up to above[128] / left[128].
static const int kNbrOffset = 16;
static const int kNbrSize = kNbrOffset + 2 * 64 + 16;
static const int kDstStride = 72;
static const int kMaxSize = 64;

class AvmLbdIntraPredTest
    : public ::testing::TestWithParam<AvmLbdIntraPredParam> {
  public:
    AvmLbdIntraPredTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          ref_func_(TEST_GET_PARAM(2)),
          tst_func_(TEST_GET_PARAM(3)),
          in_place_(TEST_GET_PARAM(4)) {
    }

    void SetUp() override {
        // The svt_aom_ C predictors copy rows with svt_memcpy, an RTCD function
        svt_aom_setup_common_rtcd_internal(svt_aom_get_cpu_flags_to_use());
    }

    void fill_random() {
        for (int i = 0; i < kNbrSize; ++i) {
            above8_[i] = (uint8_t)rnd_.random();
            left8_[i] = (uint8_t)rnd_.random();
        }
        for (int i = 0; i < kDstStride * kMaxSize; ++i)
            dst8_[i] = (uint8_t)rnd_.random();
    }

    void fill_const(uint8_t above_val, uint8_t left_val, uint8_t dst_val) {
        memset(above8_, above_val, sizeof(above8_));
        memset(left8_, left_val, sizeof(left8_));
        memset(dst8_, dst_val, sizeof(dst8_));
    }

    void check() {
        for (int i = 0; i < kNbrSize; ++i) {
            above16_[i] = above8_[i];
            left16_[i] = left8_[i];
        }
        for (int i = 0; i < kDstStride * kMaxSize; ++i)
            dst16_[i] = dst8_[i];
        ref_func_(
            dst16_, kDstStride, above16_ + kNbrOffset, left16_ + kNbrOffset, 8);
        tst_func_(dst8_, kDstStride, above8_ + kNbrOffset, left8_ + kNbrOffset);
        for (int r = 0; r < height_; ++r) {
            for (int c = 0; c < width_; ++c) {
                ASSERT_EQ(dst16_[r * kDstStride + c], dst8_[r * kDstStride + c])
                    << width_ << "x" << height_ << " mismatch at (" << r << ", "
                    << c << ")" << (in_place_ ? " (in-place)" : "");
            }
        }
    }

    void run_match_test(int times) {
        for (int i = 0; i < times; ++i) {
            fill_random();
            check();
        }
    }

    void run_extreme_test() {
        static const uint8_t kVals[] = {0, 1, 128, 254, 255};
        for (uint8_t a : kVals) {
            for (uint8_t l : kVals) {
                fill_const(a, l, 255);
                check();
                fill_const(a, l, 0);
                check();
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const HbdPredFunc ref_func_;
    const LbdPredFunc tst_func_;
    const bool in_place_;
    uint8_t above8_[kNbrSize];
    uint8_t left8_[kNbrSize];
    uint16_t above16_[kNbrSize];
    uint16_t left16_[kNbrSize];
    uint8_t dst8_[kDstStride * kMaxSize];
    uint16_t dst16_[kDstStride * kMaxSize];
};

TEST_P(AvmLbdIntraPredTest, MatchTest) {
    run_match_test(1000);
}

TEST_P(AvmLbdIntraPredTest, ExtremeTest) {
    run_extreme_test();
}

// Lists of the 25 AV2 TX sizes, and of the 20 rectangular ones
#define ALL_SIZES(P, type, arg)                                   \
    P(type, 4, 4, arg), P(type, 8, 8, arg), P(type, 16, 16, arg), \
        P(type, 32, 32, arg), P(type, 64, 64, arg), RECT_SIZES(P, type, arg)
#define RECT_SIZES(P, type, arg)                                         \
    P(type, 4, 8, arg), P(type, 8, 4, arg), P(type, 8, 16, arg),         \
        P(type, 16, 8, arg), P(type, 16, 32, arg), P(type, 32, 16, arg), \
        P(type, 32, 64, arg), P(type, 64, 32, arg), P(type, 4, 16, arg), \
        P(type, 16, 4, arg), P(type, 8, 32, arg), P(type, 32, 8, arg),   \
        P(type, 16, 64, arg), P(type, 64, 16, arg), P(type, 4, 32, arg), \
        P(type, 32, 4, arg), P(type, 8, 64, arg), P(type, 64, 8, arg),   \
        P(type, 4, 64, arg), P(type, 64, 4, arg)

#define AVM_PARAM(type, w, h, in_place)                           \
    std::make_tuple(w,                                            \
                    h,                                            \
                    &avm_highbd_##type##_predictor_##w##x##h##_c, \
                    &avm_##type##_predictor_##w##x##h##_c,        \
                    in_place)

#define AVM_PARAMS_ALL_SIZES(type, in_place) \
    ALL_SIZES(AVM_PARAM, type, in_place)

INSTANTIATE_TEST_SUITE_P(
    AVM, AvmLbdIntraPredTest,
    ::testing::Values(
        AVM_PARAMS_ALL_SIZES(v, false), AVM_PARAMS_ALL_SIZES(h, false),
        AVM_PARAMS_ALL_SIZES(paeth, false), AVM_PARAMS_ALL_SIZES(smooth, false),
        AVM_PARAMS_ALL_SIZES(smooth_v, false),
        AVM_PARAMS_ALL_SIZES(smooth_h, false),
        AVM_PARAMS_ALL_SIZES(dc_128, false),
        AVM_PARAMS_ALL_SIZES(dc_left, false),
        AVM_PARAMS_ALL_SIZES(dc_top, false), AVM_PARAMS_ALL_SIZES(dc, false),
        AVM_PARAMS_ALL_SIZES(ibp_dc_left, true),
        AVM_PARAMS_ALL_SIZES(ibp_dc_top, true),
        AVM_PARAMS_ALL_SIZES(ibp_dc, true)));

#define SVT_PARAM(type, w, h)                                     \
    std::make_tuple(w,                                            \
                    h,                                            \
                    &avm_highbd_##type##_predictor_##w##x##h##_c, \
                    &svt_aom_##type##_predictor_##w##x##h##_c,    \
                    false)

// The 19 sizes the svt_aom_ (AV1) 8-bit predictors exist for.
#define SVT_PARAMS_AV1_SIZES(type)                                            \
    SVT_PARAM(type, 4, 4), SVT_PARAM(type, 8, 8), SVT_PARAM(type, 16, 16),    \
        SVT_PARAM(type, 32, 32), SVT_PARAM(type, 64, 64),                     \
        SVT_PARAM(type, 4, 8), SVT_PARAM(type, 8, 4), SVT_PARAM(type, 8, 16), \
        SVT_PARAM(type, 16, 8), SVT_PARAM(type, 16, 32),                      \
        SVT_PARAM(type, 32, 16), SVT_PARAM(type, 32, 64),                     \
        SVT_PARAM(type, 64, 32), SVT_PARAM(type, 4, 16),                      \
        SVT_PARAM(type, 16, 4), SVT_PARAM(type, 8, 32),                       \
        SVT_PARAM(type, 32, 8), SVT_PARAM(type, 16, 64),                      \
        SVT_PARAM(type, 64, 16)

// svt_aom_dc_predictor is reused for square blocks only: the AV2 rectangular
// DC divides with resolve_divisor_32(), which differs from the exact division
// of the AV1 one.
INSTANTIATE_TEST_SUITE_P(
    SVT, AvmLbdIntraPredTest,
    ::testing::Values(SVT_PARAMS_AV1_SIZES(v), SVT_PARAMS_AV1_SIZES(h),
                      SVT_PARAMS_AV1_SIZES(paeth), SVT_PARAMS_AV1_SIZES(dc_128),
                      SVT_PARAMS_AV1_SIZES(dc_left),
                      SVT_PARAMS_AV1_SIZES(dc_top), SVT_PARAM(dc, 4, 4),
                      SVT_PARAM(dc, 8, 8), SVT_PARAM(dc, 16, 16),
                      SVT_PARAM(dc, 32, 32), SVT_PARAM(dc, 64, 64)));

#ifdef ARCH_X86_64
#define AVX2_PARAM(type, w, h, unused)                            \
    std::make_tuple(w,                                            \
                    h,                                            \
                    &avm_highbd_##type##_predictor_##w##x##h##_c, \
                    &avm_##type##_predictor_##w##x##h##_avx2,     \
                    false)

INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdIntraPredTest,
                         ::testing::Values(ALL_SIZES(AVX2_PARAM, smooth, 0),
                                           ALL_SIZES(AVX2_PARAM, smooth_v, 0),
                                           ALL_SIZES(AVX2_PARAM, smooth_h, 0),
                                           RECT_SIZES(AVX2_PARAM, dc, 0)));

using AvmLbdIntraPredSpeedParam = std::tuple<int,         /**< width */
                                             int,         /**< height */
                                             LbdPredFunc, /**< C function */
                                             LbdPredFunc, /**< SIMD function */
                                             const char *>; /**< name */

class AvmLbdIntraPredSpeedTest
    : public ::testing::TestWithParam<AvmLbdIntraPredSpeedParam> {
  public:
    void SetUp() override {
        svt_aom_setup_common_rtcd_internal(svt_aom_get_cpu_flags_to_use());
    }
};

// Times the C and SIMD versions on the same random neighbours
TEST_P(AvmLbdIntraPredSpeedTest, DISABLED_Speed) {
    const int width = TEST_GET_PARAM(0);
    const int height = TEST_GET_PARAM(1);
    const LbdPredFunc c_func = TEST_GET_PARAM(2);
    const LbdPredFunc simd_func = TEST_GET_PARAM(3);
    SVTRandom rnd(8, false);
    uint8_t above[kNbrSize], left[kNbrSize];
    uint8_t dst_c[kDstStride * kMaxSize], dst_simd[kDstStride * kMaxSize];
    for (int i = 0; i < kNbrSize; ++i) {
        above[i] = (uint8_t)rnd.random();
        left[i] = (uint8_t)rnd.random();
    }
    const int num_loop = 50000000 / (width * height);
    double time[2];
    for (int k = 0; k < 2; ++k) {
        const LbdPredFunc func = k ? simd_func : c_func;
        uint8_t *const dst = k ? dst_simd : dst_c;
        uint64_t start_s, start_us, end_s, end_us;
        svt_av2_get_time(&start_s, &start_us);
        for (int i = 0; i < num_loop; ++i)
            func(dst, kDstStride, above + kNbrOffset, left + kNbrOffset);
        svt_av2_get_time(&end_s, &end_us);
        time[k] = svt_av2_compute_overall_elapsed_time_ms(
            start_s, start_us, end_s, end_us);
    }
    for (int r = 0; r < height; ++r)
        ASSERT_EQ(
            0,
            memcmp(dst_c + r * kDstStride, dst_simd + r * kDstStride, width));
    printf("%-10s %2dx%-2d  C %8.1f ms  SIMD %8.1f ms  x%.2f\n",
           TEST_GET_PARAM(4),
           width,
           height,
           time[0],
           time[1],
           time[0] / time[1]);
}

#define SPEED_PARAM(type, w, h, unused)                       \
    std::make_tuple(w,                                        \
                    h,                                        \
                    &avm_##type##_predictor_##w##x##h##_c,    \
                    &avm_##type##_predictor_##w##x##h##_avx2, \
                    #type)

INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdIntraPredSpeedTest,
                         ::testing::Values(ALL_SIZES(SPEED_PARAM, smooth, 0),
                                           ALL_SIZES(SPEED_PARAM, smooth_v, 0),
                                           ALL_SIZES(SPEED_PARAM, smooth_h, 0),
                                           RECT_SIZES(SPEED_PARAM, dc, 0)));
#endif  // ARCH_X86_64

}  // namespace
