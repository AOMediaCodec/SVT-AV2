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
 * @file AvmRefinemvPadMcBorderTest.cc
 *
 * @brief Unit test for refinemv_highbd_pad_mc_border_avx2, the avm kernel that
 * pads the RefineMV reference area, against refinemv_highbd_pad_mc_border_c.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "utility.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using PadMcBorderFunc = void (*)(const uint16_t *src, int src_stride,
                                 uint16_t *dst, int dst_stride, int x0, int y0,
                                 int b_w, int b_h,
                                 const ReferenceArea *ref_area);

// A kFrameW x kFrameH picture surrounded by a margin, so that a block lying
// partly outside the picture still addresses valid memory.
static const int kMargin = 64;
static const int kFrameW = 128;
static const int kFrameH = 96;
static const int kFrameStride = kFrameW + 2 * kMargin;
static const int kFrameRows = kFrameH + 2 * kMargin;
static const int kDstStride = 64;
static const int kMaxBh = 32;
static const int kBitDepths[] = {8, 10, 12};
// Widths with an AVX2 fast path (11, 15, 23, 31) and widths that fall back to C
static const int kBlockDims[] = {8, 11, 12, 15, 16, 20, 23, 24, 31, 32};
static const int kNumBlockDims =
    (int)(sizeof(kBlockDims) / sizeof(kBlockDims[0]));

class AvmRefinemvPadMcBorderTest
    : public ::testing::TestWithParam<PadMcBorderFunc> {
  public:
    AvmRefinemvPadMcBorderTest() : rnd_(16, false), tst_func_(GetParam()) {
        frame_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(32, sizeof(uint16_t) * kFrameStride * kFrameRows));
        dst_ref_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(32, sizeof(uint16_t) * kDstStride * kMaxBh));
        dst_tst_ = reinterpret_cast<uint16_t *>(
            svt_aom_memalign(32, sizeof(uint16_t) * kDstStride * kMaxBh));
        ref_area_ = reinterpret_cast<ReferenceArea *>(
            svt_aom_memalign(32, sizeof(ReferenceArea)));
    }

    ~AvmRefinemvPadMcBorderTest() {
        svt_aom_free(frame_);
        svt_aom_free(dst_ref_);
        svt_aom_free(dst_tst_);
        svt_aom_free(ref_area_);
    }

    int random_in(int lo, int hi) {
        return lo + (int)(rnd_.random() % (uint32_t)(hi - lo + 1));
    }

    void run_match_test(int times) {
        for (int bd : kBitDepths) {
            const int mask = (1 << bd) - 1;
            for (int i = 0; i < times; ++i) {
                for (int k = 0; k < kFrameStride * kFrameRows; ++k)
                    frame_[k] = rnd_.random() & mask;
                const int b_w = kBlockDims[rnd_.random() % kNumBlockDims];
                const int b_h = kBlockDims[rnd_.random() % kNumBlockDims];
                // Valid picture area, in picture coordinates
                PadBlock *pb = &ref_area_->pad_block;
                pb->x0 = random_in(0, 8);
                pb->x1 = kFrameW - random_in(0, 8);
                pb->y0 = random_in(0, 8);
                pb->y1 = kFrameH - random_in(0, 8);
                // Block position: from fully left/above of the area to fully
                // right/below it
                const int x0 = random_in(pb->x0 - b_w - 4, pb->x1 + 4);
                const int y0 = random_in(pb->y0 - b_h - 4, pb->y1 + 4);
                const uint16_t *origin =
                    frame_ + kMargin * kFrameStride + kMargin;
                const uint16_t *src = origin + y0 * kFrameStride + x0;
                refinemv_highbd_pad_mc_border_c(src,
                                                kFrameStride,
                                                dst_ref_,
                                                kDstStride,
                                                x0,
                                                y0,
                                                b_w,
                                                b_h,
                                                ref_area_);
                tst_func_(src,
                          kFrameStride,
                          dst_tst_,
                          kDstStride,
                          x0,
                          y0,
                          b_w,
                          b_h,
                          ref_area_);
                for (int r = 0; r < b_h; ++r) {
                    for (int c = 0; c < b_w; ++c) {
                        ASSERT_EQ(dst_ref_[r * kDstStride + c],
                                  dst_tst_[r * kDstStride + c])
                            << "mismatch at (" << c << "," << r
                            << ") b_w=" << b_w << " b_h=" << b_h << " x0=" << x0
                            << " y0=" << y0 << " area=[" << pb->x0 << ","
                            << pb->x1 << ")x[" << pb->y0 << "," << pb->y1
                            << ")";
                    }
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    PadMcBorderFunc tst_func_;
    uint16_t *frame_;
    uint16_t *dst_ref_;
    uint16_t *dst_tst_;
    ReferenceArea *ref_area_;
};

TEST_P(AvmRefinemvPadMcBorderTest, MatchTest) {
    run_match_test(2000);
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmRefinemvPadMcBorderTest);

TEST(AvmRefinemvPadMcBorderDispatch, FollowsCpuFlags) {
    svt_aom_setup_common_rtcd_internal(0);
    EXPECT_EQ(refinemv_highbd_pad_mc_border, &refinemv_highbd_pad_mc_border_c);

    const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
    svt_aom_setup_common_rtcd_internal(caps);
#ifdef ARCH_X86_64
    if (caps & SVT_CPU_FLAGS_AVX2) {
        EXPECT_EQ(refinemv_highbd_pad_mc_border,
                  &refinemv_highbd_pad_mc_border_avx2);
    }
#endif  // ARCH_X86_64
}

#ifdef ARCH_X86_64

INSTANTIATE_TEST_SUITE_P(AVX2, AvmRefinemvPadMcBorderTest,
                         ::testing::Values(refinemv_highbd_pad_mc_border_avx2));

#endif  // ARCH_X86_64

}  // namespace
