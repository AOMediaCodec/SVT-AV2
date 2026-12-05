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
 * @file AvmHbdVarianceTest.cc
 *
 * @brief Unit test for the AV2 high bit-depth variance kernels:
 * - avm_highbd_{8, 10}_variance{W}x{H}_{sse2, avx2, neon, sve}
 *
 * Test strategy:
 * Each SIMD kernel must return the variance and the SSE of its C version.
 * Both get the same blocks: random samples of the bit depth, random samples
 * close to each other (small residuals), and constant blocks at the limits
 * of the sample range. The blocks are read at several strides and offsets.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <tuple>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "utility.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using AvmHbdVarianceFunc = uint32_t (*)(const uint16_t *src, int src_stride,
                                        const uint16_t *ref, int ref_stride,
                                        uint32_t *sse);

using AvmHbdVarianceParam =
    std::tuple<int,                 /**< width */
               int,                 /**< height */
               int,                 /**< bit depth */
               AvmHbdVarianceFunc,  /**< reference (C) */
               AvmHbdVarianceFunc>; /**< test function */

static const int kMaxSize = 256;
static const int kMaxStride = kMaxSize + 32;
static const int kBufSize = kMaxStride * (kMaxSize + 1);

class AvmHbdVarianceTest
    : public ::testing::TestWithParam<AvmHbdVarianceParam> {
  public:
    AvmHbdVarianceTest()
        : rnd_(16, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          bd_(TEST_GET_PARAM(2)),
          ref_func_(TEST_GET_PARAM(3)),
          tst_func_(TEST_GET_PARAM(4)) {
        src_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(32, kBufSize * sizeof(uint16_t)));
        ref_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(32, kBufSize * sizeof(uint16_t)));
    }

    ~AvmHbdVarianceTest() {
        svt_aom_free(src_);
        svt_aom_free(ref_);
    }

    void fill_random(bool close) {
        const int max = (1 << bd_) - 1;
        for (int i = 0; i < kBufSize; ++i) {
            src_[i] = rnd_.random() & max;
            if (close) {
                const int v = src_[i] + (int)(rnd_.random() % 9) - 4;
                ref_[i] = (uint16_t)(v < 0 ? 0 : v > max ? max : v);
            } else {
                ref_[i] = rnd_.random() & max;
            }
        }
    }

    void fill_const(uint16_t src_val, uint16_t ref_val) {
        for (int i = 0; i < kBufSize; ++i) {
            src_[i] = src_val;
            ref_[i] = ref_val;
        }
    }

    void check(int src_stride, int ref_stride, int offset) {
        uint32_t sse_ref = 0, sse_tst = 0;
        const uint32_t var_ref = ref_func_(
            src_ + offset, src_stride, ref_ + offset, ref_stride, &sse_ref);
        const uint32_t var_tst = tst_func_(
            src_ + offset, src_stride, ref_ + offset, ref_stride, &sse_tst);
        ASSERT_EQ(var_ref, var_tst)
            << "variance " << width_ << "x" << height_ << " bd " << bd_
            << " strides " << src_stride << ", " << ref_stride;
        ASSERT_EQ(sse_ref, sse_tst)
            << "sse " << width_ << "x" << height_ << " bd " << bd_
            << " strides " << src_stride << ", " << ref_stride;
    }

    void check_strides() {
        check(width_, width_, 0);
        check(kMaxStride, kMaxStride, 0);
        check(width_ + 8, kMaxStride, 1);
        check(kMaxStride, width_ + 16, 3);
    }

    void run_match_test(int times) {
        for (int i = 0; i < times; ++i) {
            fill_random(i & 1);
            check_strides();
        }
    }

    void run_extreme_test() {
        const uint16_t max = (uint16_t)((1 << bd_) - 1);
        const uint16_t vals[] = {0, 1, (uint16_t)(max >> 1), max};
        for (uint16_t s : vals) {
            for (uint16_t r : vals) {
                fill_const(s, r);
                check_strides();
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const int bd_;
    const AvmHbdVarianceFunc ref_func_;
    const AvmHbdVarianceFunc tst_func_;
    uint16_t *src_;
    uint16_t *ref_;
};
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHbdVarianceTest);

TEST_P(AvmHbdVarianceTest, MatchTest) {
    run_match_test(20);
}

TEST_P(AvmHbdVarianceTest, ExtremeTest) {
    run_extreme_test();
}

#define VAR(bd, w, h, ext)                                       \
    AvmHbdVarianceParam(w,                                       \
                        h,                                       \
                        bd,                                      \
                        avm_highbd_##bd##_variance##w##x##h##_c, \
                        avm_highbd_##bd##_variance##w##x##h##_##ext)

// The 28 block sizes that every SIMD level has, and 4x4
#define VAR_SIZES(bd, ext)                                                  \
    VAR(bd, 4, 8, ext), VAR(bd, 4, 16, ext), VAR(bd, 4, 32, ext),           \
        VAR(bd, 8, 4, ext), VAR(bd, 8, 8, ext), VAR(bd, 8, 16, ext),        \
        VAR(bd, 8, 32, ext), VAR(bd, 8, 64, ext), VAR(bd, 16, 4, ext),      \
        VAR(bd, 16, 8, ext), VAR(bd, 16, 16, ext), VAR(bd, 16, 32, ext),    \
        VAR(bd, 16, 64, ext), VAR(bd, 32, 4, ext), VAR(bd, 32, 8, ext),     \
        VAR(bd, 32, 16, ext), VAR(bd, 32, 32, ext), VAR(bd, 32, 64, ext),   \
        VAR(bd, 64, 8, ext), VAR(bd, 64, 16, ext), VAR(bd, 64, 32, ext),    \
        VAR(bd, 64, 64, ext), VAR(bd, 64, 128, ext), VAR(bd, 128, 64, ext), \
        VAR(bd, 128, 128, ext), VAR(bd, 128, 256, ext),                     \
        VAR(bd, 256, 128, ext), VAR(bd, 256, 256, ext)

#ifdef ARCH_X86_64

static const AvmHbdVarianceParam kVarianceSse2[] = {VAR_SIZES(8, sse2),
                                                    VAR(8, 4, 4, sse2),
                                                    VAR_SIZES(10, sse2),
                                                    VAR(10, 4, 4, sse2)};
INSTANTIATE_TEST_SUITE_P(SSE2, AvmHbdVarianceTest,
                         ::testing::ValuesIn(kVarianceSse2));

static const AvmHbdVarianceParam kVarianceAvx2[] = {VAR_SIZES(8, avx2),
                                                    VAR_SIZES(10, avx2)};
INSTANTIATE_TEST_SUITE_P(AVX2, AvmHbdVarianceTest,
                         ::testing::ValuesIn(kVarianceAvx2));

#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64

static const AvmHbdVarianceParam kVarianceNeon[] = {VAR_SIZES(8, neon),
                                                    VAR(8, 4, 4, neon),
                                                    VAR_SIZES(10, neon),
                                                    VAR(10, 4, 4, neon)};
INSTANTIATE_TEST_SUITE_P(NEON, AvmHbdVarianceTest,
                         ::testing::ValuesIn(kVarianceNeon));

#if HAVE_SVE
// svt_av2_test.cc drops the SVE tests on a CPU without SVE
static const AvmHbdVarianceParam kVarianceSve[] = {VAR_SIZES(8, sve),
                                                   VAR(8, 4, 4, sve),
                                                   VAR_SIZES(10, sve),
                                                   VAR(10, 4, 4, sve)};
INSTANTIATE_TEST_SUITE_P(SVE, AvmHbdVarianceTest,
                         ::testing::ValuesIn(kVarianceSve));
#endif  // HAVE_SVE

#endif  // ARCH_AARCH64

}  // namespace
