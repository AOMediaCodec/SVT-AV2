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
 * @file AvmHbdSadTest.cc
 *
 * @brief Unit test for the avm high bit-depth SAD kernels used by TIP:
 * - avm_highbd_sad{8x8,8x16}_sse2
 * - avm_highbd_sad{16x8,16x16,12x12,20x12,12x20,20x20}_avx2
 * - avm_highbd_sad{8x8,16x8,8x16,16x16,12x12,20x12,12x20,20x20}_ds_avx2
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <tuple>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "utility.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using HbdSadFunc = unsigned int (*)(const uint16_t *src, int src_stride,
                                    const uint16_t *ref, int ref_stride);

using AvmHbdSadParam = std::tuple<int,         /**< width */
                                  int,         /**< height */
                                  HbdSadFunc,  /**< reference (C) function */
                                  HbdSadFunc>; /**< test function */

static const int kSrcStride = 64;
static const int kRefStride = 40;
static const int kMaxHeight = 32;
static const int kBitDepths[] = {8, 10, 12};

class AvmHbdSadTest : public ::testing::TestWithParam<AvmHbdSadParam> {
  public:
    AvmHbdSadTest()
        : rnd_(16, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          ref_func_(TEST_GET_PARAM(2)),
          tst_func_(TEST_GET_PARAM(3)) {
        src_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(32, sizeof(uint16_t) * kSrcStride * kMaxHeight));
        ref_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(32, sizeof(uint16_t) * kRefStride * kMaxHeight));
    }

    ~AvmHbdSadTest() {
        svt_aom_free(src_);
        svt_aom_free(ref_);
    }

    void fill_random(int bd) {
        const int mask = (1 << bd) - 1;
        for (int i = 0; i < kSrcStride * kMaxHeight; ++i)
            src_[i] = rnd_.random() & mask;
        for (int i = 0; i < kRefStride * kMaxHeight; ++i)
            ref_[i] = rnd_.random() & mask;
    }

    void fill_const(uint16_t src_val, uint16_t ref_val) {
        for (int i = 0; i < kSrcStride * kMaxHeight; ++i)
            src_[i] = src_val;
        for (int i = 0; i < kRefStride * kMaxHeight; ++i)
            ref_[i] = ref_val;
    }

    void check() {
        const unsigned int expected =
            ref_func_(src_, kSrcStride, ref_, kRefStride);
        const unsigned int actual =
            tst_func_(src_, kSrcStride, ref_, kRefStride);
        ASSERT_EQ(expected, actual)
            << "SAD mismatch for " << width_ << "x" << height_;
    }

    void run_match_test(int times) {
        for (int bd : kBitDepths) {
            for (int i = 0; i < times; ++i) {
                fill_random(bd);
                check();
            }
        }
    }

    void run_extreme_test() {
        for (int bd : kBitDepths) {
            const uint16_t max_val = (uint16_t)((1 << bd) - 1);
            fill_const(0, max_val);
            check();
            fill_const(max_val, 0);
            check();
        }
    }

    void run_zero_test() {
        for (int bd : kBitDepths) {
            fill_random(bd);
            for (int r = 0; r < height_; ++r)
                for (int c = 0; c < width_; ++c)
                    ref_[r * kRefStride + c] = src_[r * kSrcStride + c];
            ASSERT_EQ(0u, tst_func_(src_, kSrcStride, ref_, kRefStride));
        }
    }

  protected:
    SVTRandom rnd_;
    int width_;
    int height_;
    HbdSadFunc ref_func_;
    HbdSadFunc tst_func_;
    uint16_t *src_;
    uint16_t *ref_;
};

TEST_P(AvmHbdSadTest, MatchTest) {
    run_match_test(200);
}

TEST_P(AvmHbdSadTest, ExtremeTest) {
    run_extreme_test();
}

TEST_P(AvmHbdSadTest, ZeroTest) {
    run_zero_test();
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHbdSadTest);

TEST(AvmHbdSadDispatch, FollowsCpuFlags) {
    svt_aom_setup_common_rtcd_internal(0);
    EXPECT_EQ(avm_highbd_sad8x8, &avm_highbd_sad8x8_c);
    EXPECT_EQ(avm_highbd_sad8x16, &avm_highbd_sad8x16_c);
    EXPECT_EQ(avm_highbd_sad16x8, &avm_highbd_sad16x8_c);
    EXPECT_EQ(avm_highbd_sad16x16, &avm_highbd_sad16x16_c);
    EXPECT_EQ(avm_highbd_sad12x12, &avm_highbd_sad12x12_c);
    EXPECT_EQ(avm_highbd_sad20x12, &avm_highbd_sad20x12_c);
    EXPECT_EQ(avm_highbd_sad12x20, &avm_highbd_sad12x20_c);
    EXPECT_EQ(avm_highbd_sad20x20, &avm_highbd_sad20x20_c);
    EXPECT_EQ(avm_highbd_sad8x8_ds, &avm_highbd_sad8x8_ds_c);
    EXPECT_EQ(avm_highbd_sad16x8_ds, &avm_highbd_sad16x8_ds_c);
    EXPECT_EQ(avm_highbd_sad8x16_ds, &avm_highbd_sad8x16_ds_c);
    EXPECT_EQ(avm_highbd_sad16x16_ds, &avm_highbd_sad16x16_ds_c);
    EXPECT_EQ(avm_highbd_sad12x12_ds, &avm_highbd_sad12x12_ds_c);
    EXPECT_EQ(avm_highbd_sad20x12_ds, &avm_highbd_sad20x12_ds_c);
    EXPECT_EQ(avm_highbd_sad12x20_ds, &avm_highbd_sad12x20_ds_c);
    EXPECT_EQ(avm_highbd_sad20x20_ds, &avm_highbd_sad20x20_ds_c);

    const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
    svt_aom_setup_common_rtcd_internal(caps);
#ifdef ARCH_X86_64
    if (caps & SVT_CPU_FLAGS_SSE2) {
        EXPECT_EQ(avm_highbd_sad8x8, &avm_highbd_sad8x8_sse2);
        EXPECT_EQ(avm_highbd_sad8x16, &avm_highbd_sad8x16_sse2);
    }
    if (caps & SVT_CPU_FLAGS_AVX2) {
        EXPECT_EQ(avm_highbd_sad16x8, &avm_highbd_sad16x8_avx2);
        EXPECT_EQ(avm_highbd_sad16x16, &avm_highbd_sad16x16_avx2);
        EXPECT_EQ(avm_highbd_sad12x12, &avm_highbd_sad12x12_avx2);
        EXPECT_EQ(avm_highbd_sad20x12, &avm_highbd_sad20x12_avx2);
        EXPECT_EQ(avm_highbd_sad12x20, &avm_highbd_sad12x20_avx2);
        EXPECT_EQ(avm_highbd_sad20x20, &avm_highbd_sad20x20_avx2);
        EXPECT_EQ(avm_highbd_sad8x8_ds, &avm_highbd_sad8x8_ds_avx2);
        EXPECT_EQ(avm_highbd_sad16x8_ds, &avm_highbd_sad16x8_ds_avx2);
        EXPECT_EQ(avm_highbd_sad8x16_ds, &avm_highbd_sad8x16_ds_avx2);
        EXPECT_EQ(avm_highbd_sad16x16_ds, &avm_highbd_sad16x16_ds_avx2);
        EXPECT_EQ(avm_highbd_sad12x12_ds, &avm_highbd_sad12x12_ds_avx2);
        EXPECT_EQ(avm_highbd_sad20x12_ds, &avm_highbd_sad20x12_ds_avx2);
        EXPECT_EQ(avm_highbd_sad12x20_ds, &avm_highbd_sad12x20_ds_avx2);
        EXPECT_EQ(avm_highbd_sad20x20_ds, &avm_highbd_sad20x20_ds_avx2);
    }
#endif  // ARCH_X86_64
}

#ifdef ARCH_X86_64

static const AvmHbdSadParam kAvmHbdSadVector_sse2[] = {
    AvmHbdSadParam(8, 8, avm_highbd_sad8x8_c, avm_highbd_sad8x8_sse2),
    AvmHbdSadParam(8, 16, avm_highbd_sad8x16_c, avm_highbd_sad8x16_sse2),
};

INSTANTIATE_TEST_SUITE_P(SSE2, AvmHbdSadTest,
                         ::testing::ValuesIn(kAvmHbdSadVector_sse2));

static const AvmHbdSadParam kAvmHbdSadVector_avx2[] = {
    AvmHbdSadParam(16, 8, avm_highbd_sad16x8_c, avm_highbd_sad16x8_avx2),
    AvmHbdSadParam(16, 16, avm_highbd_sad16x16_c, avm_highbd_sad16x16_avx2),
    AvmHbdSadParam(12, 12, avm_highbd_sad12x12_c, avm_highbd_sad12x12_avx2),
    AvmHbdSadParam(20, 12, avm_highbd_sad20x12_c, avm_highbd_sad20x12_avx2),
    AvmHbdSadParam(12, 20, avm_highbd_sad12x20_c, avm_highbd_sad12x20_avx2),
    AvmHbdSadParam(20, 20, avm_highbd_sad20x20_c, avm_highbd_sad20x20_avx2),
    AvmHbdSadParam(8, 8, avm_highbd_sad8x8_ds_c, avm_highbd_sad8x8_ds_avx2),
    AvmHbdSadParam(16, 8, avm_highbd_sad16x8_ds_c, avm_highbd_sad16x8_ds_avx2),
    AvmHbdSadParam(8, 16, avm_highbd_sad8x16_ds_c, avm_highbd_sad8x16_ds_avx2),
    AvmHbdSadParam(16, 16, avm_highbd_sad16x16_ds_c,
                   avm_highbd_sad16x16_ds_avx2),
    AvmHbdSadParam(12, 12, avm_highbd_sad12x12_ds_c,
                   avm_highbd_sad12x12_ds_avx2),
    AvmHbdSadParam(20, 12, avm_highbd_sad20x12_ds_c,
                   avm_highbd_sad20x12_ds_avx2),
    AvmHbdSadParam(12, 20, avm_highbd_sad12x20_ds_c,
                   avm_highbd_sad12x20_ds_avx2),
    AvmHbdSadParam(20, 20, avm_highbd_sad20x20_ds_c,
                   avm_highbd_sad20x20_ds_avx2),
};

INSTANTIATE_TEST_SUITE_P(AVX2, AvmHbdSadTest,
                         ::testing::ValuesIn(kAvmHbdSadVector_avx2));

#endif  // ARCH_X86_64

}  // namespace
