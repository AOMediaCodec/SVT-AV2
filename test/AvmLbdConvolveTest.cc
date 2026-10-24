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
 * @file AvmLbdConvolveTest.cc
 *
 * @brief Unit test for the 8-bit single-reference convolve facade:
 * - av2_convolve_2d_facade_single_lbd, on the svt_av2_convolve_{2d_copy, x,
 *   y, 2d}_sr kernels of each instruction set
 *
 * Test strategy:
 * The facade must produce exactly the samples of the AVM path the encoder
 * runs today for 8-bit content (highbd_convolve_2d_facade_single():
 * avm_highbd_convolve_copy / av2_highbd_convolve_{x, y, 2d}_sr at bd = 8,
 * with the AVM filter selection), for every AV2 block size, every switchable
 * filter and every subpel position, on random and extreme (0 / 255) samples.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "convolve.h"
#include "inter_prediction.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using LbdConvolveFunc = void (*)(
    const uint8_t *src, int32_t src_stride, uint8_t *dst, int32_t dst_stride,
    int32_t w, int32_t h, const SV1_InterpFilterParams *filter_params_x,
    const SV1_InterpFilterParams *filter_params_y, const int32_t subpel_x_q4,
    const int32_t subpel_y_q4, ConvolveParams *conv_params);

// An instruction set: the CPU flags the RTCD is set up with, the flag it
// needs, and the 2D kernel it must then bind
struct LbdConvolveIsa {
    uint64_t rtcd_flags;
    uint64_t required;
    LbdConvolveFunc kernel_2d;
};

using AvmLbdConvolveParam = std::tuple<int,             /**< width */
                                       int,             /**< height */
                                       LbdConvolveIsa>; /**< kernels */

// Rows / columns read around the block by an 8-tap filter
static const int kBorder = 8;
static const int kMaxSize = 256;
static const int kSrcStride = kMaxSize + 2 * kBorder + 16;
static const int kSrcSize = kSrcStride * (kMaxSize + 2 * kBorder);
static const int kDstStride = kMaxSize + 16;

class AvmLbdConvolveTest
    : public ::testing::TestWithParam<AvmLbdConvolveParam> {
  public:
    AvmLbdConvolveTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          isa_(TEST_GET_PARAM(2)) {
    }

    void SetUp() override {
        const uint64_t cpu_flags = svt_aom_get_cpu_flags_to_use();
        if ((cpu_flags & isa_.required) != isa_.required)
            GTEST_SKIP() << "instruction set not supported by the CPU";
        svt_aom_setup_common_rtcd_internal(cpu_flags & isa_.rtcd_flags);
        ASSERT_EQ(svt_av2_convolve_2d_sr, isa_.kernel_2d);
        src8_ = (uint8_t *)svt_aom_memalign(32, kSrcSize);
        src16_ = (uint16_t *)svt_aom_memalign(32, kSrcSize * sizeof(uint16_t));
        dst8_ = (uint8_t *)svt_aom_memalign(32, kDstStride * kMaxSize);
        dst16_ = (uint16_t *)svt_aom_memalign(
            32, kDstStride * kMaxSize * sizeof(uint16_t));
        ASSERT_NE(src8_, nullptr);
        ASSERT_NE(src16_, nullptr);
        ASSERT_NE(dst8_, nullptr);
        ASSERT_NE(dst16_, nullptr);
    }

    void TearDown() override {
        svt_aom_free(src8_);
        svt_aom_free(src16_);
        svt_aom_free(dst8_);
        svt_aom_free(dst16_);
    }

    void fill_random() {
        for (int i = 0; i < kSrcSize; ++i)
            src8_[i] = (uint8_t)rnd_.random();
    }

    // Only 0 and 255: drives the filter sums to their extremes and the
    // output into the clip
    void fill_extreme() {
        for (int i = 0; i < kSrcSize; ++i)
            src8_[i] = (rnd_.random() & 1) ? 255 : 0;
    }

    void check(InterpFilter filter, int subpel_x, int subpel_y) {
        for (int i = 0; i < kSrcSize; ++i)
            src16_[i] = src8_[i];
        const int src_offset = kBorder * kSrcStride + kBorder;
        const uint8_t *src8 = src8_ + src_offset;
        const uint16_t *src16 = src16_ + src_offset;
        memset(dst8_, 0, kDstStride * kMaxSize);
        memset(dst16_, 0, kDstStride * kMaxSize * sizeof(uint16_t));

        // 16-bit reference: highbd_convolve_2d_facade_single() at bd = 8
        ConvolveParams conv_params =
            SV1_get_conv_params_no_round(0, 0, 0, NULL, 0, 0, 8);
        const InterpFilterParams *filter_x =
            av2_get_interp_filter_params_with_block_size(filter, width_);
        const InterpFilterParams *filter_y =
            av2_get_interp_filter_params_with_block_size(filter, height_);
        if (!subpel_x && !subpel_y)
            avm_highbd_convolve_copy_c(
                src16, kSrcStride, dst16_, kDstStride, width_, height_);
        else if (!subpel_y)
            av2_highbd_convolve_x_sr_c(src16,
                                       kSrcStride,
                                       dst16_,
                                       kDstStride,
                                       width_,
                                       height_,
                                       filter_x,
                                       subpel_x,
                                       &conv_params,
                                       8);
        else if (!subpel_x)
            av2_highbd_convolve_y_sr_c(src16,
                                       kSrcStride,
                                       dst16_,
                                       kDstStride,
                                       width_,
                                       height_,
                                       filter_y,
                                       subpel_y,
                                       8);
        else
            av2_highbd_convolve_2d_sr_c(src16,
                                        kSrcStride,
                                        dst16_,
                                        kDstStride,
                                        width_,
                                        height_,
                                        filter_x,
                                        filter_y,
                                        subpel_x,
                                        subpel_y,
                                        &conv_params,
                                        8);

        av2_convolve_2d_facade_single_lbd(src8,
                                          kSrcStride,
                                          dst8_,
                                          kDstStride,
                                          width_,
                                          height_,
                                          filter,
                                          subpel_x,
                                          subpel_y);

        for (int r = 0; r < height_; ++r) {
            for (int c = 0; c < width_; ++c) {
                ASSERT_EQ(dst16_[r * kDstStride + c], dst8_[r * kDstStride + c])
                    << width_ << "x" << height_ << " filter " << (int)filter
                    << " subpel (" << subpel_x << ", " << subpel_y
                    << ") mismatch at (" << r << ", " << c << ")";
            }
        }
    }

    // Every switchable filter; every subpel pair on small blocks, a subset
    // (both ends, the middle and its neighbours) on the large ones
    void run(bool extreme) {
        static const int kSubsetPos[] = {0, 1, 7, 8, 9, 15};
        static const InterpFilter kFilters[] = {
            EIGHTTAP_REGULAR, EIGHTTAP_SMOOTH, MULTITAP_SHARP, BILINEAR};
        const bool all_pos = width_ * height_ <= 32 * 32;
        const int n_pos =
            all_pos ? 16 : (int)(sizeof(kSubsetPos) / sizeof(kSubsetPos[0]));
        for (InterpFilter filter : kFilters) {
            for (int i = 0; i < n_pos; ++i) {
                for (int j = 0; j < n_pos; ++j) {
                    if (extreme)
                        fill_extreme();
                    else
                        fill_random();
                    check(filter,
                          all_pos ? i : kSubsetPos[i],
                          all_pos ? j : kSubsetPos[j]);
                    if (HasFatalFailure())
                        return;
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const LbdConvolveIsa isa_;
    uint8_t *src8_ = nullptr;
    uint16_t *src16_ = nullptr;
    uint8_t *dst8_ = nullptr;
    uint16_t *dst16_ = nullptr;
};

TEST_P(AvmLbdConvolveTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdConvolveTest, ExtremeTest) {
    run(true);
}

// The 29 AV2 block sizes (BLOCK_4X4 to BLOCK_64X8)
#define CONV_SIZES(P, isa)                                                    \
    P(4, 4, isa), P(4, 8, isa), P(8, 4, isa), P(8, 8, isa), P(8, 16, isa),    \
        P(16, 8, isa), P(16, 16, isa), P(16, 32, isa), P(32, 16, isa),        \
        P(32, 32, isa), P(32, 64, isa), P(64, 32, isa), P(64, 64, isa),       \
        P(64, 128, isa), P(128, 64, isa), P(128, 128, isa), P(128, 256, isa), \
        P(256, 128, isa), P(256, 256, isa), P(4, 16, isa), P(16, 4, isa),     \
        P(8, 32, isa), P(32, 8, isa), P(16, 64, isa), P(64, 16, isa),         \
        P(4, 32, isa), P(32, 4, isa), P(8, 64, isa), P(64, 8, isa)

#define CONV_PARAM(w, h, isa) std::make_tuple(w, h, isa)

static const LbdConvolveIsa kIsaC = {0, 0, svt_av2_convolve_2d_sr_c};

INSTANTIATE_TEST_SUITE_P(C, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaC)));

#ifdef ARCH_X86_64
// The flags up to the instruction set's own
static const LbdConvolveIsa kIsaSse2 = {(SVT_CPU_FLAGS_SSE2 << 1) - 1,
                                        SVT_CPU_FLAGS_SSE2,
                                        svt_av2_convolve_2d_sr_sse2};
static const LbdConvolveIsa kIsaAvx2 = {(SVT_CPU_FLAGS_AVX2 << 1) - 1,
                                        SVT_CPU_FLAGS_AVX2,
                                        svt_av2_convolve_2d_sr_avx2};

INSTANTIATE_TEST_SUITE_P(SSE2, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaSse2)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaAvx2)));

#if EN_AVX512_SUPPORT
static const LbdConvolveIsa kIsaAvx512 = {
    ~(uint64_t)0, SVT_CPU_FLAGS_AVX512F, svt_av2_convolve_2d_sr_avx512};

INSTANTIATE_TEST_SUITE_P(AVX512, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaAvx512)));
#endif
#endif  // ARCH_X86_64

}  // namespace
