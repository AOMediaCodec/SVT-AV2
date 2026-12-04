/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

/******************************************************************************
 * @file AvmHbdConvolve8Test.cc
 *
 * @brief Unit test for the avm high bit-depth 8-tap convolve kernels:
 * - avm_highbd_convolve8_horiz_neon
 * - avm_highbd_convolve8_horiz_sve
 * - avm_highbd_convolve8_vert_neon
 * - avm_highbd_convolve8_vert_sve
 * - avm_highbd_convolve8_horiz_avx512
 * - avm_highbd_convolve8_vert_avx512
 *
 * Test strategy:
 * Each kernel must write exactly the samples of its C version, and nothing
 * outside the block, for every 8-tap layout filter (2, 4, 6 and 8 non-zero
 * taps), every sub-pel position, 8 / 10 bits, on random and extreme
 * samples, including the sizes that fall back to the AVX2 kernels.
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/filter.h"
#include "utility.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using HbdConvolve8Func = void (*)(const uint16_t *src, ptrdiff_t src_stride,
                                  uint16_t *dst, ptrdiff_t dst_stride,
                                  const int16_t *filter_x, int x_step_q4,
                                  const int16_t *filter_y, int y_step_q4, int w,
                                  int h, int bd);

using AvmHbdConvolve8Param =
    std::tuple<uint64_t,         /**< required CPU flags */
               HbdConvolve8Func, /**< reference (C) function */
               HbdConvolve8Func, /**< test function */
               int>;             /**< 0: horizontal, 1: vertical */

static const int kMaxSize = 256;
static const int kBorder = 16;
static const int kStride = kMaxSize + 2 * kBorder;
static const int kBufSize = kStride * (kMaxSize + 2 * kBorder);
static const uint16_t kGuard = 0x5a5a;
static const int kBitDepths[] = {8, 10};
static const int kNumPatterns = 3;

struct BlockSize {
    int width;
    int height;
};

static const BlockSize kSizes[] = {
    // 512-bit path
    {8, 4},
    {8, 5},
    {8, 8},
    {8, 11},
    {8, 16},
    {8, 32},
    {16, 4},
    {16, 7},
    {16, 8},
    {16, 16},
    {16, 19},
    {16, 32},
    {16, 64},
    {24, 4},
    {24, 8},
    {24, 35},
    {32, 4},
    {32, 8},
    {32, 16},
    {32, 32},
    {32, 35},
    {32, 64},
    {40, 8},
    {40, 19},
    {48, 16},
    {48, 67},
    {64, 4},
    {64, 16},
    {64, 32},
    {64, 64},
    {64, 67},
    {64, 128},
    {128, 64},
    {128, 128},
    {128, 131},
    {256, 64},
    {256, 256},
    // AVX2 fall back (width not a multiple of 8 or less than 4 rows)
    {4, 4},
    {4, 8},
    {4, 16},
    {12, 8},
    {20, 16},
    {8, 2},
    {16, 2},
};

class AvmHbdConvolve8Test
    : public ::testing::TestWithParam<AvmHbdConvolve8Param> {
  public:
    AvmHbdConvolve8Test()
        : required_(TEST_GET_PARAM(0)),
          ref_func_(TEST_GET_PARAM(1)),
          tst_func_(TEST_GET_PARAM(2)),
          vert_(TEST_GET_PARAM(3)),
          rnd_(16, false) {
        src_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(64, kBufSize * sizeof(*src_)));
        dst_ref_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(64, kBufSize * sizeof(*dst_ref_)));
        dst_tst_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(64, kBufSize * sizeof(*dst_tst_)));
    }

    ~AvmHbdConvolve8Test() override {
        svt_aom_free(src_);
        svt_aom_free(dst_ref_);
        svt_aom_free(dst_tst_);
    }

  protected:
    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
        ASSERT_NE(src_, nullptr);
        ASSERT_NE(dst_ref_, nullptr);
        ASSERT_NE(dst_tst_, nullptr);
    }

    void fill_src(int pattern, int bd) {
        const uint16_t max = (uint16_t)((1 << bd) - 1);
        for (int i = 0; i < kBufSize; ++i) {
            if (pattern == 0)
                src_[i] = (uint16_t)(rnd_.random() & max);
            else if (pattern == 1)
                src_[i] = max;
            else
                src_[i] = (rnd_.random() & 1) ? max : 0;
        }
    }

    void run_filter(const int16_t *kernel, int width, int height, int bd,
                    ptrdiff_t dst_stride) {
        const uint16_t *src = src_ + kBorder * kStride + kBorder;
        for (int i = 0; i < kBufSize; ++i)
            dst_ref_[i] = dst_tst_[i] = kGuard;
        uint16_t *dst_ref = dst_ref_ + kBorder * kStride + kBorder;
        uint16_t *dst_tst = dst_tst_ + kBorder * kStride + kBorder;

        if (vert_) {
            ref_func_(src,
                      kStride,
                      dst_ref,
                      dst_stride,
                      nullptr,
                      -1,
                      kernel,
                      16,
                      width,
                      height,
                      bd);
            tst_func_(src,
                      kStride,
                      dst_tst,
                      dst_stride,
                      nullptr,
                      -1,
                      kernel,
                      16,
                      width,
                      height,
                      bd);
        } else {
            ref_func_(src,
                      kStride,
                      dst_ref,
                      dst_stride,
                      kernel,
                      16,
                      nullptr,
                      -1,
                      width,
                      height,
                      bd);
            tst_func_(src,
                      kStride,
                      dst_tst,
                      dst_stride,
                      kernel,
                      16,
                      nullptr,
                      -1,
                      width,
                      height,
                      bd);
        }
    }

    void run_match_test() {
        for (const int bd : kBitDepths) {
            for (int pattern = 0; pattern < kNumPatterns; ++pattern) {
                fill_src(pattern, bd);
                for (int filter = 0; filter < INTERP_FILTERS_ALL; ++filter) {
                    const InterpFilterParams *params =
                        &av2_interp_filter_params_list[filter];
                    if (params->taps != SUBPEL_TAPS)
                        continue;
                    for (int pos = 0; pos < SUBPEL_SHIFTS; ++pos) {
                        const int16_t *kernel =
                            params->filter_ptr + SUBPEL_TAPS * pos;
                        for (const BlockSize &size : kSizes) {
                            // block-wide and frame-wide destination strides
                            const ptrdiff_t dst_stride =
                                ((pos + size.height) & 1) ? size.width
                                                          : kStride;
                            run_filter(kernel,
                                       size.width,
                                       size.height,
                                       bd,
                                       dst_stride);
                            ASSERT_EQ(0,
                                      memcmp(dst_ref_,
                                             dst_tst_,
                                             kBufSize * sizeof(*dst_ref_)))
                                << "bd=" << bd << " pattern=" << pattern
                                << " filter=" << filter << " pos=" << pos
                                << " size=" << size.width << "x" << size.height
                                << " dst_stride=" << dst_stride;
                        }
                    }
                }
            }
        }
    }

    const uint64_t required_;
    const HbdConvolve8Func ref_func_;
    const HbdConvolve8Func tst_func_;
    const int vert_;
    SVTRandom rnd_;
    uint16_t *src_;
    uint16_t *dst_ref_;
    uint16_t *dst_tst_;
};

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHbdConvolve8Test);

TEST_P(AvmHbdConvolve8Test, MatchTest) {
    run_match_test();
}

#ifdef ARCH_X86_64
#if EN_AVX512_SUPPORT
static const AvmHbdConvolve8Param kAvmHbdConvolve8Vector_avx512[] = {
    AvmHbdConvolve8Param((uint64_t)SVT_CPU_FLAGS_AVX512F,
                         avm_highbd_convolve8_horiz_c,
                         avm_highbd_convolve8_horiz_avx512, 0),
    AvmHbdConvolve8Param((uint64_t)SVT_CPU_FLAGS_AVX512F,
                         avm_highbd_convolve8_vert_c,
                         avm_highbd_convolve8_vert_avx512, 1),
};

INSTANTIATE_TEST_SUITE_P(AVX512, AvmHbdConvolve8Test,
                         ::testing::ValuesIn(kAvmHbdConvolve8Vector_avx512));
#endif  // EN_AVX512_SUPPORT
#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
static const AvmHbdConvolve8Param kAvmHbdConvolve8Vector_neon[] = {
    AvmHbdConvolve8Param((uint64_t)SVT_CPU_FLAGS_NEON,
                         avm_highbd_convolve8_horiz_c,
                         avm_highbd_convolve8_horiz_neon, 0),
    AvmHbdConvolve8Param((uint64_t)SVT_CPU_FLAGS_NEON,
                         avm_highbd_convolve8_vert_c,
                         avm_highbd_convolve8_vert_neon, 1),
};

INSTANTIATE_TEST_SUITE_P(NEON, AvmHbdConvolve8Test,
                         ::testing::ValuesIn(kAvmHbdConvolve8Vector_neon));

#if HAVE_SVE
static const AvmHbdConvolve8Param kAvmHbdConvolve8Vector_sve[] = {
    AvmHbdConvolve8Param((uint64_t)SVT_CPU_FLAGS_SVE,
                         avm_highbd_convolve8_horiz_c,
                         avm_highbd_convolve8_horiz_sve, 0),
    AvmHbdConvolve8Param((uint64_t)SVT_CPU_FLAGS_SVE,
                         avm_highbd_convolve8_vert_c,
                         avm_highbd_convolve8_vert_sve, 1),
};

INSTANTIATE_TEST_SUITE_P(SVE, AvmHbdConvolve8Test,
                         ::testing::ValuesIn(kAvmHbdConvolve8Vector_sve));
#endif  // HAVE_SVE
#endif  // ARCH_AARCH64

}  // namespace
