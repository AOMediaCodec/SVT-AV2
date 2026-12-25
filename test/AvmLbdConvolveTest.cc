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
 * @brief Unit test for the 8-bit inter prediction facades:
 * - av2_convolve_2d_facade_lbd (single reference and compound, and the
 *   IntraBC 2-tap filter), on the
 *   svt_av2_convolve_{2d_copy, x, y, 2d}_sr and svt_av2_jnt_convolve_* kernels
 *   of each instruction set
 * - avm_blend_a64_d16_mask_lbd, on svt_aom_lowbd_blend_a64_d16_mask
 * - the affine and extended warp filters of the 8-bit path against their
 *   16-bit C counterparts at bd = 8
 * - avm_blend_a64_mask_lbd (inter-intra) against avm_highbd_blend_a64_mask_c at
 *   bd = 8
 * - the chroma directional predictors of the 8-bit intra path
 *   (svt_av2_dr_prediction_z1/z2/z3 without upsampling) against
 *   av2_highbd_dr_prediction_z1/z2/z3_c with mrl_index 0 at bd = 8, and
 *   dc_predictor_subsampled_lbd against highbd_dc_predictor_subsampled
 * - av2_make_bawp_block_lbd (BAWP weighting) against av2_make_bawp_block_c at
 *   bd = 8
 * - av2_intra_dip_predictor_lbd (intra DIP) against
 *   av2_highbd_intra_dip_predictor at bd = 8, with the C and AVX2 resampling
 * - the 8-bit CfL luma subsampling filters, CfL and MHCCP predictions and
 *   MHCCP neighbour fetches (C, and AVX2 for the 4:2:0 ones) against their
 *   16-bit C counterparts at bd = 8
 * - the 8-bit destination inverse transforms (inv_txfm_lbd, the lossless WHT,
 *   IDTX and DPCM paths) against their 16-bit C counterparts at bd = 8
 * - the 8-bit block copy avm_convolve_copy (SSE2, AVX2) against its C version
 *   for every width up to 256
 *
 * Test strategy:
 * Each facade must produce exactly the samples of its 16-bit counterpart the
 * encoder runs today for 8-bit content (av2_highbd_convolve_2d_facade() /
 * avm_highbd_blend_a64_d16_mask() at bd = 8), for every AV2 block size, every
 * switchable filter, every subpel position and every CWP weight, on random and
 * extreme (0 / 255) samples.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "svt_malloc.h"
#include "random.h"
#include "util.h"
#include "recon_intra.h"
#include "av2/common/intra_dip.h"
#include "av2/common/cfl.h"
#include "av2/common/idct.h"

using svt_av2_test_tool::SVTRandom;

namespace libaom_test {
// warp_filter_test_util.cc: a random model the affine warp filter accepts
void generate_warped_model(svt_av2_test_tool::SVTRandom *rnd, int32_t *mat,
                           int16_t *alpha, int16_t *beta, int16_t *gamma,
                           int16_t *delta, int is_alpha_zero, int is_beta_zero,
                           int is_gamma_zero, int is_delta_zero);
}  // namespace libaom_test

namespace {

using LbdConvolveFunc = void (*)(
    const uint8_t *src, int32_t src_stride, uint8_t *dst, int32_t dst_stride,
    int32_t w, int32_t h, const SV1_InterpFilterParams *filter_params_x,
    const SV1_InterpFilterParams *filter_params_y, const int32_t subpel_x_q4,
    const int32_t subpel_y_q4, ConvolveParams *conv_params);

// An instruction set: the CPU flags the RTCD is set up with, the flag it
// needs, and the single-reference and compound 2D kernels it must then bind
struct LbdConvolveIsa {
    uint64_t rtcd_flags;
    uint64_t required;
    LbdConvolveFunc kernel_2d;
    LbdConvolveFunc jnt_kernel_2d;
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

    // intrabc: the 2-tap IntraBC bilinear filter (av2_intrabc_filter_params),
    // which the 16-bit path runs in C (highbd_convolve_2d_facade_single())
    void check(InterpFilter filter, int subpel_x, int subpel_y,
               bool intrabc = false) {
        for (int i = 0; i < kSrcSize; ++i)
            src16_[i] = src8_[i];
        const int src_offset = kBorder * kSrcStride + kBorder;
        const uint8_t *src8 = src8_ + src_offset;
        const uint16_t *src16 = src16_ + src_offset;
        memset(dst8_, 0, kDstStride * height_);
        memset(dst16_, 0, kDstStride * height_ * sizeof(uint16_t));

        // 16-bit reference: highbd_convolve_2d_facade_single() at bd = 8
        ConvolveParams conv_params =
            get_conv_params_no_round(0, AVM_PLANE_Y, NULL, 0, 0, 8);
        const InterpFilterParams *filter_x =
            intrabc
                ? &av2_intrabc_filter_params
                : av2_get_interp_filter_params_with_block_size(filter, width_);
        const InterpFilterParams *filter_y =
            intrabc
                ? &av2_intrabc_filter_params
                : av2_get_interp_filter_params_with_block_size(filter, height_);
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

        const InterpFilterParams *filters[2] = {filter_x, filter_y};
        ConvolveParams conv_params8 =
            get_conv_params_no_round(0, AVM_PLANE_Y, NULL, 0, 0, 8);
        av2_convolve_2d_facade_lbd(src8,
                                   kSrcStride,
                                   dst8_,
                                   kDstStride,
                                   width_,
                                   height_,
                                   filters,
                                   subpel_x,
                                   subpel_y,
                                   &conv_params8);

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

// IntraBC: every subpel pair, random and extreme samples
TEST_P(AvmLbdConvolveTest, IntraBcTest) {
    for (int extreme = 0; extreme < 2; ++extreme) {
        for (int i = 0; i < 16; ++i) {
            for (int j = 0; j < 16; ++j) {
                if (extreme)
                    fill_extreme();
                else
                    fill_random();
                check(BILINEAR, i, j, true);
                if (HasFatalFailure())
                    return;
            }
        }
    }
}

// The compound facade: the first reference builds the CONV_BUF_TYPE
// intermediate, the second one averages with it (equal weights or a CWP
// weight) into the output
class AvmLbdConvolveCompoundTest
    : public ::testing::TestWithParam<AvmLbdConvolveParam> {
  public:
    AvmLbdConvolveCompoundTest()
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
        ASSERT_EQ(svt_av2_jnt_convolve_2d, isa_.jnt_kernel_2d);
        for (int i = 0; i < 2; ++i) {
            src8_[i] = (uint8_t *)svt_aom_memalign(32, kSrcSize);
            src16_[i] =
                (uint16_t *)svt_aom_memalign(32, kSrcSize * sizeof(uint16_t));
            ASSERT_NE(src8_[i], nullptr);
            ASSERT_NE(src16_[i], nullptr);
        }
        conv8_ = (CONV_BUF_TYPE *)svt_aom_memalign(
            32, kDstStride * kMaxSize * sizeof(CONV_BUF_TYPE));
        conv16_ = (CONV_BUF_TYPE *)svt_aom_memalign(
            32, kDstStride * kMaxSize * sizeof(CONV_BUF_TYPE));
        dst8_ = (uint8_t *)svt_aom_memalign(32, kDstStride * kMaxSize);
        dst16_ = (uint16_t *)svt_aom_memalign(
            32, kDstStride * kMaxSize * sizeof(uint16_t));
        ASSERT_NE(conv8_, nullptr);
        ASSERT_NE(conv16_, nullptr);
        ASSERT_NE(dst8_, nullptr);
        ASSERT_NE(dst16_, nullptr);
    }

    void TearDown() override {
        for (int i = 0; i < 2; ++i) {
            svt_aom_free(src8_[i]);
            svt_aom_free(src16_[i]);
        }
        svt_aom_free(conv8_);
        svt_aom_free(conv16_);
        svt_aom_free(dst8_);
        svt_aom_free(dst16_);
    }

    // The samples the block and its filter taps read
    void fill(bool extreme) {
        for (int i = 0; i < 2; ++i) {
            for (int r = 0; r < height_ + 2 * kBorder; ++r) {
                for (int c = 0; c < width_ + 2 * kBorder; ++c) {
                    const int j = r * kSrcStride + c;
                    src8_[i][j] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                          : (uint8_t)rnd_.random();
                    src16_[i][j] = src8_[i][j];
                }
            }
        }
    }

    // One reference of highbd_convolve_2d_facade_compound() at bd = 8
    void ref_compound(const uint16_t *src, uint16_t *dst, InterpFilter filter,
                      int subpel_x, int subpel_y, ConvolveParams *conv_params) {
        const InterpFilterParams *filter_x =
            av2_get_interp_filter_params_with_block_size(filter, width_);
        const InterpFilterParams *filter_y =
            av2_get_interp_filter_params_with_block_size(filter, height_);
        if (!subpel_x && !subpel_y)
            av2_highbd_cwp_convolve_2d_copy_c(src,
                                              kSrcStride,
                                              dst,
                                              kDstStride,
                                              width_,
                                              height_,
                                              conv_params,
                                              8);
        else if (!subpel_y)
            av2_highbd_cwp_convolve_x_c(src,
                                        kSrcStride,
                                        dst,
                                        kDstStride,
                                        width_,
                                        height_,
                                        filter_x,
                                        subpel_x,
                                        conv_params,
                                        8);
        else if (!subpel_x)
            av2_highbd_cwp_convolve_y_c(src,
                                        kSrcStride,
                                        dst,
                                        kDstStride,
                                        width_,
                                        height_,
                                        filter_y,
                                        subpel_y,
                                        conv_params,
                                        8);
        else
            av2_highbd_cwp_convolve_2d_c(src,
                                         kSrcStride,
                                         dst,
                                         kDstStride,
                                         width_,
                                         height_,
                                         filter_x,
                                         filter_y,
                                         subpel_x,
                                         subpel_y,
                                         conv_params,
                                         8);
    }

    // The two references of a compound block with the given CWP weight
    // (CWP_EQUAL: plain average), as build_inter_predictors_8x8_and_bigger()
    // sets them up
    void check(InterpFilter filter, int subpel_x, int subpel_y, int weight) {
        const int src_offset = kBorder * kSrcStride + kBorder;
        // The second reference takes the transposed phases
        const int phase[2][2] = {{subpel_x, subpel_y}, {subpel_y, subpel_x}};
        memset(conv8_, 0, kDstStride * height_ * sizeof(CONV_BUF_TYPE));
        memset(conv16_, 0, kDstStride * height_ * sizeof(CONV_BUF_TYPE));
        memset(dst8_, 0, kDstStride * height_);
        memset(dst16_, 0, kDstStride * height_ * sizeof(uint16_t));
        for (int ref = 0; ref < 2; ++ref) {
            ConvolveParams conv_params16 = get_conv_params_no_round(
                ref, AVM_PLANE_Y, conv16_, kDstStride, 1, 8);
            ConvolveParams conv_params8 = get_conv_params_no_round(
                ref, AVM_PLANE_Y, conv8_, kDstStride, 1, 8);
            if (ref == 1 && weight != CWP_EQUAL) {
                conv_params16.fwd_offset = conv_params8.fwd_offset = weight;
                conv_params16.bck_offset = conv_params8.bck_offset =
                    (1 << CWP_WEIGHT_BITS) - weight;
            }
            ref_compound(src16_[ref] + src_offset,
                         dst16_,
                         filter,
                         phase[ref][0],
                         phase[ref][1],
                         &conv_params16);
            const InterpFilterParams *filters[2] = {
                av2_get_interp_filter_params_with_block_size(filter, width_),
                av2_get_interp_filter_params_with_block_size(filter, height_)};
            av2_convolve_2d_facade_lbd(src8_[ref] + src_offset,
                                       kSrcStride,
                                       dst8_,
                                       kDstStride,
                                       width_,
                                       height_,
                                       filters,
                                       phase[ref][0],
                                       phase[ref][1],
                                       &conv_params8);
            for (int r = 0; r < height_; ++r) {
                for (int c = 0; c < width_; ++c) {
                    const int i = r * kDstStride + c;
                    if (ref == 0)
                        ASSERT_EQ(conv16_[i], conv8_[i])
                            << width_ << "x" << height_ << " filter "
                            << (int)filter << " subpel (" << subpel_x << ", "
                            << subpel_y << ") intermediate mismatch at (" << r
                            << ", " << c << ")";
                    else
                        ASSERT_EQ(dst16_[i], dst8_[i])
                            << width_ << "x" << height_ << " filter "
                            << (int)filter << " subpel (" << subpel_x << ", "
                            << subpel_y << ") weight " << weight
                            << " mismatch at (" << r << ", " << c << ")";
                }
            }
        }
    }

    // Every switchable filter and CWP weight; every subpel pair on small
    // blocks, a subset on the large ones
    void run(bool extreme) {
        static const int kSubsetPos[] = {0, 1, 7, 8, 15};
        static const InterpFilter kFilters[] = {
            EIGHTTAP_REGULAR, EIGHTTAP_SMOOTH, MULTITAP_SHARP, BILINEAR};
        // cwp_weighting_factor[] (CWP_EQUAL first)
        static const int kWeights[] = {8, 12, 4, 10, 6, 20, -4};
        const bool all_pos = width_ * height_ <= 32 * 32;
        const int n_pos =
            all_pos ? 16 : (int)(sizeof(kSubsetPos) / sizeof(kSubsetPos[0]));
        for (InterpFilter filter : kFilters) {
            for (int i = 0; i < n_pos; ++i) {
                for (int j = 0; j < n_pos; ++j) {
                    fill(extreme);
                    for (int weight : kWeights) {
                        check(filter,
                              all_pos ? i : kSubsetPos[i],
                              all_pos ? j : kSubsetPos[j],
                              weight);
                        if (HasFatalFailure())
                            return;
                    }
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const LbdConvolveIsa isa_;
    uint8_t *src8_[2] = {nullptr, nullptr};
    uint16_t *src16_[2] = {nullptr, nullptr};
    CONV_BUF_TYPE *conv8_ = nullptr;
    CONV_BUF_TYPE *conv16_ = nullptr;
    uint8_t *dst8_ = nullptr;
    uint16_t *dst16_ = nullptr;
};

TEST_P(AvmLbdConvolveCompoundTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdConvolveCompoundTest, ExtremeTest) {
    run(true);
}

// The masked compound blend: avm_blend_a64_d16_mask_lbd against
// avm_highbd_blend_a64_d16_mask at bd = 8, on the CONV_BUF_TYPE intermediates
// of two compound references and a random 0..64 mask
using LbdBlendFunc = void (*)(uint8_t *dst, uint32_t dst_stride,
                              const CONV_BUF_TYPE *src0, uint32_t src0_stride,
                              const CONV_BUF_TYPE *src1, uint32_t src1_stride,
                              const uint8_t *mask, uint32_t mask_stride, int w,
                              int h, int subw, int subh,
                              ConvolveParams *conv_params);

struct LbdBlendIsa {
    uint64_t rtcd_flags;
    uint64_t required;
    LbdBlendFunc kernel;
};

using AvmLbdBlendParam = std::tuple<int,          /**< width */
                                    int,          /**< height */
                                    LbdBlendIsa>; /**< kernel */

class AvmLbdBlendD16Test : public ::testing::TestWithParam<AvmLbdBlendParam> {
  public:
    AvmLbdBlendD16Test()
        : rnd_(16, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          isa_(TEST_GET_PARAM(2)) {
    }

    void SetUp() override {
        const uint64_t cpu_flags = svt_aom_get_cpu_flags_to_use();
        if ((cpu_flags & isa_.required) != isa_.required)
            GTEST_SKIP() << "instruction set not supported by the CPU";
        svt_aom_setup_common_rtcd_internal(cpu_flags & isa_.rtcd_flags);
        ASSERT_EQ(svt_aom_lowbd_blend_a64_d16_mask, isa_.kernel);
        src16_ = (uint16_t *)svt_aom_memalign(32, kSrcSize * sizeof(uint16_t));
        for (int i = 0; i < 2; ++i) {
            conv_[i] = (CONV_BUF_TYPE *)svt_aom_memalign(
                32, kDstStride * kMaxSize * sizeof(CONV_BUF_TYPE));
            ASSERT_NE(conv_[i], nullptr);
        }
        mask_ = (uint8_t *)svt_aom_memalign(32, kMaxSize * kMaxSize);
        dst8_ = (uint8_t *)svt_aom_memalign(32, kDstStride * kMaxSize);
        dst16_ = (uint16_t *)svt_aom_memalign(
            32, kDstStride * kMaxSize * sizeof(uint16_t));
        ASSERT_NE(src16_, nullptr);
        ASSERT_NE(mask_, nullptr);
        ASSERT_NE(dst8_, nullptr);
        ASSERT_NE(dst16_, nullptr);
    }

    void TearDown() override {
        svt_aom_free(src16_);
        for (int i = 0; i < 2; ++i)
            svt_aom_free(conv_[i]);
        svt_aom_free(mask_);
        svt_aom_free(dst8_);
        svt_aom_free(dst16_);
    }

    // The intermediate of one compound reference (do_average == 0) on random
    // or extreme 8-bit samples
    void build_intermediate(CONV_BUF_TYPE *conv, bool extreme, int subpel_x,
                            int subpel_y) {
        for (int r = 0; r < height_ + 2 * kBorder; ++r)
            for (int c = 0; c < width_ + 2 * kBorder; ++c)
                src16_[r * kSrcStride + c] =
                    extreme ? ((rnd_.random() & 1) ? 255 : 0)
                            : (rnd_.random() & 255);
        ConvolveParams conv_params =
            get_conv_params_no_round(0, AVM_PLANE_Y, conv, kDstStride, 1, 8);
        const InterpFilterParams *filter = &av2_interp_filter_params_list[0];
        uint16_t unused[16];
        av2_highbd_cwp_convolve_2d_c(src16_ + kBorder * kSrcStride + kBorder,
                                     kSrcStride,
                                     unused,
                                     0,
                                     width_,
                                     height_,
                                     filter,
                                     filter,
                                     subpel_x,
                                     subpel_y,
                                     &conv_params,
                                     8);
    }

    void run(bool extreme) {
        for (int iter = 0; iter < 16; ++iter) {
            build_intermediate(
                conv_[0], extreme, 1 + iter % 15, 15 - iter % 15);
            build_intermediate(
                conv_[1], extreme, 15 - iter % 15, 1 + iter % 15);
            // Every mask subsampling (chroma masks are subsampled, as large
            // as the luma block)
            const int subw = (iter & 1) && 2 * width_ <= kMaxSize;
            const int subh = ((iter >> 1) & 1) && 2 * height_ <= kMaxSize;
            const int mask_stride = width_ << subw;
            // Hard 0 / 64 edges and soft weights, as the wedge and
            // difference-weighted masks have
            for (int i = 0; i < mask_stride * (height_ << subh); ++i) {
                const int r = rnd_.random() % 4;
                mask_[i] = r == 0 ? 0 : r == 1 ? 64 : rnd_.random() % 65;
            }
            ConvolveParams conv_params =
                get_conv_params_no_round(0, AVM_PLANE_Y, NULL, 0, 1, 8);
            memset(dst8_, 0, kDstStride * height_);
            memset(dst16_, 0, kDstStride * height_ * sizeof(uint16_t));
            avm_highbd_blend_a64_d16_mask_c(dst16_,
                                            kDstStride,
                                            conv_[0],
                                            kDstStride,
                                            conv_[1],
                                            kDstStride,
                                            mask_,
                                            mask_stride,
                                            width_,
                                            height_,
                                            subw,
                                            subh,
                                            &conv_params,
                                            8);
            avm_blend_a64_d16_mask_lbd(dst8_,
                                       kDstStride,
                                       conv_[0],
                                       kDstStride,
                                       conv_[1],
                                       kDstStride,
                                       mask_,
                                       mask_stride,
                                       width_,
                                       height_,
                                       subw,
                                       subh,
                                       &conv_params);
            for (int r = 0; r < height_; ++r) {
                for (int c = 0; c < width_; ++c) {
                    ASSERT_EQ(dst16_[r * kDstStride + c],
                              dst8_[r * kDstStride + c])
                        << width_ << "x" << height_ << " subw " << subw
                        << " subh " << subh << " iteration " << iter
                        << " mismatch at (" << r << ", " << c << ")";
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const LbdBlendIsa isa_;
    uint16_t *src16_ = nullptr;
    CONV_BUF_TYPE *conv_[2] = {nullptr, nullptr};
    uint8_t *mask_ = nullptr;
    uint8_t *dst8_ = nullptr;
    uint16_t *dst16_ = nullptr;
};

TEST_P(AvmLbdBlendD16Test, MatchTest) {
    run(false);
}

TEST_P(AvmLbdBlendD16Test, ExtremeTest) {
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

// The refinemv search predicts (sub-block + 2 * 2 + 4) samples: 16 or 24 wide
// and high, sizes AV1 never has
#define REFINEMV_SIZES(P, isa) P(24, 24, isa), P(24, 16, isa), P(16, 24, isa)

// The sub-8x8 chroma predictions are made per covered luma block
// (build_inter_predictors_sub8x8_lbd()): 4:2:0 pieces of the 4x4, 4x8, 8x4,
// 4x16 and 16x4 blocks
#define SUB8X8_CHROMA_SIZES(P, isa) \
    P(2, 2, isa), P(2, 4, isa), P(4, 2, isa), P(2, 8, isa), P(8, 2, isa)

static const LbdConvolveIsa kIsaC = {
    0, 0, svt_av2_convolve_2d_sr_c, svt_av2_jnt_convolve_2d_c};

INSTANTIATE_TEST_SUITE_P(C, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaC)));
INSTANTIATE_TEST_SUITE_P(C_Sub8x8Chroma, AvmLbdConvolveTest,
                         ::testing::Values(SUB8X8_CHROMA_SIZES(CONV_PARAM,
                                                               kIsaC)));
INSTANTIATE_TEST_SUITE_P(C_Refinemv, AvmLbdConvolveTest,
                         ::testing::Values(REFINEMV_SIZES(CONV_PARAM, kIsaC)));
INSTANTIATE_TEST_SUITE_P(C, AvmLbdConvolveCompoundTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaC)));

static const LbdBlendIsa kBlendC = {0, 0, svt_aom_lowbd_blend_a64_d16_mask_c};

INSTANTIATE_TEST_SUITE_P(C, AvmLbdBlendD16Test,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kBlendC)));

#ifdef ARCH_X86_64
// The flags up to the instruction set's own
static const LbdConvolveIsa kIsaSse2 = {(SVT_CPU_FLAGS_SSE2 << 1) - 1,
                                        SVT_CPU_FLAGS_SSE2,
                                        svt_av2_convolve_2d_sr_sse2,
                                        svt_av2_jnt_convolve_2d_sse2};
static const LbdConvolveIsa kIsaSsse3 = {(SVT_CPU_FLAGS_SSSE3 << 1) - 1,
                                         SVT_CPU_FLAGS_SSSE3,
                                         svt_av2_convolve_2d_sr_sse2,
                                         svt_av2_jnt_convolve_2d_ssse3};
static const LbdConvolveIsa kIsaAvx2 = {(SVT_CPU_FLAGS_AVX2 << 1) - 1,
                                        SVT_CPU_FLAGS_AVX2,
                                        svt_av2_convolve_2d_sr_avx2,
                                        svt_av2_jnt_convolve_2d_avx2};

INSTANTIATE_TEST_SUITE_P(SSE2, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaSse2)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaAvx2)));
INSTANTIATE_TEST_SUITE_P(SSE2_Sub8x8Chroma, AvmLbdConvolveTest,
                         ::testing::Values(SUB8X8_CHROMA_SIZES(CONV_PARAM,
                                                               kIsaSse2)));
INSTANTIATE_TEST_SUITE_P(SSE2_Refinemv, AvmLbdConvolveTest,
                         ::testing::Values(REFINEMV_SIZES(CONV_PARAM,
                                                          kIsaSse2)));
INSTANTIATE_TEST_SUITE_P(AVX2_Sub8x8Chroma, AvmLbdConvolveTest,
                         ::testing::Values(SUB8X8_CHROMA_SIZES(CONV_PARAM,
                                                               kIsaAvx2)));
INSTANTIATE_TEST_SUITE_P(AVX2_Refinemv, AvmLbdConvolveTest,
                         ::testing::Values(REFINEMV_SIZES(CONV_PARAM,
                                                          kIsaAvx2)));
INSTANTIATE_TEST_SUITE_P(SSE2, AvmLbdConvolveCompoundTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaSse2)));
INSTANTIATE_TEST_SUITE_P(SSSE3, AvmLbdConvolveCompoundTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaSsse3)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdConvolveCompoundTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaAvx2)));

static const LbdBlendIsa kBlendSse4_1 = {
    (SVT_CPU_FLAGS_SSE4_1 << 1) - 1,
    SVT_CPU_FLAGS_SSE4_1,
    svt_aom_lowbd_blend_a64_d16_mask_sse4_1};
static const LbdBlendIsa kBlendAvx2 = {(SVT_CPU_FLAGS_AVX2 << 1) - 1,
                                       SVT_CPU_FLAGS_AVX2,
                                       svt_aom_lowbd_blend_a64_d16_mask_avx2};

INSTANTIATE_TEST_SUITE_P(SSE4_1, AvmLbdBlendD16Test,
                         ::testing::Values(CONV_SIZES(CONV_PARAM,
                                                      kBlendSse4_1)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdBlendD16Test,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kBlendAvx2)));

#if EN_AVX512_SUPPORT
static const LbdConvolveIsa kIsaAvx512 = {~(uint64_t)0,
                                          SVT_CPU_FLAGS_AVX512F,
                                          svt_av2_convolve_2d_sr_avx512,
                                          svt_av2_jnt_convolve_2d_avx512};

INSTANTIATE_TEST_SUITE_P(AVX512, AvmLbdConvolveTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaAvx512)));
INSTANTIATE_TEST_SUITE_P(AVX512_Sub8x8Chroma, AvmLbdConvolveTest,
                         ::testing::Values(SUB8X8_CHROMA_SIZES(CONV_PARAM,
                                                               kIsaAvx512)));
INSTANTIATE_TEST_SUITE_P(AVX512_Refinemv, AvmLbdConvolveTest,
                         ::testing::Values(REFINEMV_SIZES(CONV_PARAM,
                                                          kIsaAvx512)));
INSTANTIATE_TEST_SUITE_P(AVX512, AvmLbdConvolveCompoundTest,
                         ::testing::Values(CONV_SIZES(CONV_PARAM, kIsaAvx512)));
#endif
#endif  // ARCH_X86_64

// The optical flow prediction arrays: av2_copy_pred_array_lbd against
// av2_copy_pred_array_highbd_c at bd = 8
using LbdCopyPredArrayFunc = void (*)(const uint8_t *src1, const uint8_t *src2,
                                      int src_stride, int16_t *dst1,
                                      int16_t *dst2, int bw, int bh, int d0,
                                      int d1, int centered);

using AvmLbdCopyPredArrayParam =
    std::tuple<int, int, uint64_t, LbdCopyPredArrayFunc>;

class AvmLbdCopyPredArrayTest
    : public ::testing::TestWithParam<AvmLbdCopyPredArrayParam> {
  public:
    AvmLbdCopyPredArrayTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          required_(TEST_GET_PARAM(2)),
          func_(TEST_GET_PARAM(3)) {
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void run(bool extreme) {
        static const int kStride = kMaxSize + 16;
        static uint8_t src8[2][kStride * kMaxSize];
        static uint16_t src16[2][kStride * kMaxSize];
        static int16_t ref[2][kMaxSize * kMaxSize];
        static int16_t tst[2][kMaxSize * kMaxSize];
        // The distances after reduce_temporal_dist(), and wider ones
        static const int kD[] = {-2, -1, 1, 2, -16, 16};
        for (int iter = 0; iter < 4; ++iter) {
            for (int k = 0; k < 2; ++k) {
                for (int i = 0; i < kStride * height_; ++i) {
                    src8[k][i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                         : (uint8_t)rnd_.random();
                    src16[k][i] = src8[k][i];
                }
            }
            for (int d0 : kD) {
                for (int d1 : kD) {
                    for (int centered = 0; centered < 2; ++centered) {
                        for (int with_dst2 = 0; with_dst2 < 2; ++with_dst2) {
                            av2_copy_pred_array_highbd_c(
                                src16[0],
                                src16[1],
                                kStride,
                                ref[0],
                                with_dst2 ? ref[1] : NULL,
                                width_,
                                height_,
                                d0,
                                d1,
                                8,
                                centered);
                            func_(src8[0],
                                  src8[1],
                                  kStride,
                                  tst[0],
                                  with_dst2 ? tst[1] : NULL,
                                  width_,
                                  height_,
                                  d0,
                                  d1,
                                  centered);
                            for (int k = 0; k < 1 + with_dst2; ++k) {
                                for (int i = 0; i < width_ * height_; ++i) {
                                    ASSERT_EQ(ref[k][i], tst[k][i])
                                        << width_ << "x" << height_ << " d0 "
                                        << d0 << " d1 " << d1 << " centered "
                                        << centered << " dst" << k + 1
                                        << " mismatch at " << i;
                                }
                            }
                        }
                    }
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const uint64_t required_;
    const LbdCopyPredArrayFunc func_;
};

TEST_P(AvmLbdCopyPredArrayTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdCopyPredArrayTest, ExtremeTest) {
    run(true);
}

// The optical flow block sizes (8x8 and up)
#define OPFL_SIZES(P, req, func)                                             \
    P(8, 8, req, func), P(8, 16, req, func), P(16, 8, req, func),            \
        P(16, 16, req, func), P(16, 32, req, func), P(32, 16, req, func),    \
        P(32, 32, req, func), P(32, 64, req, func), P(64, 32, req, func),    \
        P(64, 64, req, func), P(64, 128, req, func), P(128, 64, req, func),  \
        P(128, 128, req, func), P(128, 256, req, func),                      \
        P(256, 128, req, func), P(256, 256, req, func), P(8, 32, req, func), \
        P(32, 8, req, func), P(16, 64, req, func), P(64, 16, req, func),     \
        P(8, 64, req, func), P(64, 8, req, func)

#define OPFL_PARAM(w, h, req, func) std::make_tuple(w, h, (uint64_t)(req), func)

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdCopyPredArrayTest,
    ::testing::Values(OPFL_SIZES(OPFL_PARAM, 0, av2_copy_pred_array_lbd_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdCopyPredArrayTest,
    ::testing::Values(OPFL_SIZES(OPFL_PARAM, SVT_CPU_FLAGS_AVX2,
                                 av2_copy_pred_array_lbd_avx2)));
#endif  // ARCH_X86_64

// The refinemv search SAD: avm_sad_ds_lbd against the 16-bit
// avm_highbd_sad<W>x<H>_ds_c kernels at bd = 8
using HbdSadDsFunc = unsigned int (*)(const uint16_t *src, int src_stride,
                                      const uint16_t *ref, int ref_stride);
using LbdSadDsFunc = unsigned int (*)(const uint8_t *a, int a_stride,
                                      const uint8_t *b, int b_stride, int width,
                                      int height);

using AvmLbdSadDsParam =
    std::tuple<int, int, HbdSadDsFunc, uint64_t, LbdSadDsFunc>;

class AvmLbdSadDsTest : public ::testing::TestWithParam<AvmLbdSadDsParam> {
  public:
    AvmLbdSadDsTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          ref_func_(TEST_GET_PARAM(2)),
          required_(TEST_GET_PARAM(3)),
          tst_func_(TEST_GET_PARAM(4)) {
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void run(bool extreme) {
        // The refinemv search buffers: (16 + 2 * (2 + 2)) wide
        static const int kStride = 24;
        static uint8_t a8[kStride * 24], b8[kStride * 24];
        static uint16_t a16[kStride * 24], b16[kStride * 24];
        for (int iter = 0; iter < 200; ++iter) {
            for (int i = 0; i < kStride * 24; ++i) {
                a8[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                : (uint8_t)rnd_.random();
                b8[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                : (uint8_t)rnd_.random();
                a16[i] = a8[i];
                b16[i] = b8[i];
            }
            // Every offset of the search window
            const int off = (iter % 5) * kStride + (iter / 5) % 5;
            ASSERT_EQ(
                ref_func_(a16 + off, kStride, b16, kStride),
                tst_func_(a8 + off, kStride, b8, kStride, width_, height_))
                << width_ << "x" << height_ << " iteration " << iter;
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const HbdSadDsFunc ref_func_;
    const uint64_t required_;
    const LbdSadDsFunc tst_func_;
};

TEST_P(AvmLbdSadDsTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdSadDsTest, ExtremeTest) {
    run(true);
}

#define SAD_DS_SIZES(P, req, func)                      \
    P(8, 8, avm_highbd_sad8x8_ds_c, req, func),         \
        P(8, 16, avm_highbd_sad8x16_ds_c, req, func),   \
        P(16, 8, avm_highbd_sad16x8_ds_c, req, func),   \
        P(16, 16, avm_highbd_sad16x16_ds_c, req, func), \
        P(12, 12, avm_highbd_sad12x12_ds_c, req, func), \
        P(12, 20, avm_highbd_sad12x20_ds_c, req, func), \
        P(20, 12, avm_highbd_sad20x12_ds_c, req, func), \
        P(20, 20, avm_highbd_sad20x20_ds_c, req, func)

#define SAD_DS_PARAM(w, h, ref, req, func) \
    std::make_tuple(w, h, ref, (uint64_t)(req), func)

INSTANTIATE_TEST_SUITE_P(C, AvmLbdSadDsTest,
                         ::testing::Values(SAD_DS_SIZES(SAD_DS_PARAM, 0,
                                                        avm_sad_ds_lbd_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdSadDsTest,
                         ::testing::Values(SAD_DS_SIZES(SAD_DS_PARAM,
                                                        SVT_CPU_FLAGS_AVX2,
                                                        avm_sad_ds_lbd_avx2)));
#endif  // ARCH_X86_64

// The warp filters: av2_warp_affine_lbd and av2_ext_warp_affine_lbd against
// the 16-bit av2_highbd_warp_affine_c and av2_ext_highbd_warp_affine_c at
// bd = 8
using LbdWarpAffineFunc = void (*)(const int32_t *mat, const uint8_t *ref,
                                   int width, int height, int stride,
                                   uint8_t *pred, int p_col, int p_row,
                                   int p_width, int p_height, int p_stride,
                                   int subsampling_x, int subsampling_y,
                                   ConvolveParams *conv_params, int16_t alpha,
                                   int16_t beta, int16_t gamma, int16_t delta);
using LbdExtWarpFunc = void (*)(const int32_t *mat, const uint8_t *ref,
                                int width, int height, int stride,
                                uint8_t *pred, int p_col, int p_row,
                                int p_width, int p_height, int p_stride,
                                int subsampling_x, int subsampling_y,
                                ConvolveParams *conv_params,
                                int use_warp_bd_box, PadBlock *warp_bd_box);

// Block size, required CPU flags, and the affine and extended kernels (NULL:
// not tested). The affine filter only takes blocks of 8x8 and up.
using AvmLbdWarpParam =
    std::tuple<int, int, uint64_t, LbdWarpAffineFunc, LbdExtWarpFunc>;

class AvmLbdWarpTest : public ::testing::TestWithParam<AvmLbdWarpParam> {
  public:
    AvmLbdWarpTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          required_(TEST_GET_PARAM(2)),
          affine_(TEST_GET_PARAM(3)),
          ext_(TEST_GET_PARAM(4)) {
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void run(bool extreme) {
        static const int kWeights[] = {8, 12, 4, 10, 6, 20, -4};
        const int iters = AVMMAX(8, AVMMIN(200, 65536 / (width_ * height_)));
        for (int iter = 0; iter < iters; ++iter) {
            fill(extreme);
            int32_t mat[8];
            int16_t alpha, beta, gamma, delta;
            libaom_test::generate_warped_model(&rnd_,
                                               mat,
                                               &alpha,
                                               &beta,
                                               &gamma,
                                               &delta,
                                               iter & 1,
                                               (iter >> 1) & 1,
                                               (iter >> 2) & 1,
                                               (iter >> 3) & 1);
            const int ss_x = (iter >> 4) & 1;
            const int ss_y = (iter >> 5) & 1;
            const int p_col = 4 * (rnd_.random() % (kW / 4));
            const int p_row = 4 * (rnd_.random() % (kH / 4));
            const int use_box = rnd_.random() & 1;
            for (int i = 0; i < MAX_WARP_BD_SQ; ++i) {
                PadBlock *const b = &box_[i];
                b->x0 = rnd_.random() % (kW / 2);
                b->x1 = b->x0 + 1 + rnd_.random() % (kW - b->x0);
                b->y0 = rnd_.random() % (kH / 2);
                b->y1 = b->y0 + 1 + rnd_.random() % (kH - b->y0);
            }
            // Single reference (mode -1), then compound with each CWP weight
            for (int mode = -1; mode < 7; ++mode) {
                const int is_compound = mode >= 0;
                for (int k = 0; k < kDstStride * 256; ++k)
                    dst8_[k] = (uint8_t)(dst16_[k] = rnd_.random() & 255);
                for (int ref = 0; ref < 1 + is_compound; ++ref) {
                    ConvolveParams conv16 = get_conv_params_no_round(
                        ref, AVM_PLANE_Y, conv16_, kDstStride, is_compound, 8);
                    ConvolveParams conv8 = get_conv_params_no_round(
                        ref, AVM_PLANE_Y, conv8_, kDstStride, is_compound, 8);
                    if (ref == 1) {
                        // Fill the reference with new random values in the
                        // second pass, so the final output would be different
                        // between no average, simple average and weighted
                        // average, to verify the correctness of averaging.
                        fill(extreme);
                        conv16.fwd_offset = conv8.fwd_offset = kWeights[mode];
                        conv16.bck_offset = conv8.bck_offset =
                            (1 << CWP_WEIGHT_BITS) - kWeights[mode];
                    }
                    if (affine_ && width_ >= 8 && height_ >= 8) {
                        av2_highbd_warp_affine_c(mat,
                                                 src16_ + kOrigin,
                                                 kW,
                                                 kH,
                                                 kStride,
                                                 dst16_,
                                                 p_col,
                                                 p_row,
                                                 width_,
                                                 height_,
                                                 kDstStride,
                                                 ss_x,
                                                 ss_y,
                                                 8,
                                                 &conv16,
                                                 alpha,
                                                 beta,
                                                 gamma,
                                                 delta);
                        affine_(mat,
                                src8_ + kOrigin,
                                kW,
                                kH,
                                kStride,
                                dst8_,
                                p_col,
                                p_row,
                                width_,
                                height_,
                                kDstStride,
                                ss_x,
                                ss_y,
                                &conv8,
                                alpha,
                                beta,
                                gamma,
                                delta);
                        check("affine", iter, mode, ref, is_compound);
                    }
                    if (ext_) {
                        av2_ext_highbd_warp_affine_c(mat,
                                                     src16_ + kOrigin,
                                                     kW,
                                                     kH,
                                                     kStride,
                                                     dst16_,
                                                     p_col,
                                                     p_row,
                                                     width_,
                                                     height_,
                                                     kDstStride,
                                                     ss_x,
                                                     ss_y,
                                                     8,
                                                     &conv16,
                                                     use_box,
                                                     box_);
                        ext_(mat,
                             src8_ + kOrigin,
                             kW,
                             kH,
                             kStride,
                             dst8_,
                             p_col,
                             p_row,
                             width_,
                             height_,
                             kDstStride,
                             ss_x,
                             ss_y,
                             &conv8,
                             use_box,
                             box_);
                        check("ext", iter, mode, ref, is_compound);
                    }
                    if (HasFatalFailure())
                        return;
                }
            }
        }
    }

  protected:
    // A 128x128 frame whose border columns repeat its edge, as the encoder
    // extends its references
    static const int kW = 128, kH = 128, kBorder = 32;
    static const int kStride = kW + 2 * kBorder;
    static const int kOrigin = kBorder * kStride + kBorder;
    static const int kDstStride = 256;

    void fill(bool extreme) {
        for (int r = 0; r < kH + 2 * kBorder; ++r) {
            uint8_t *const row = src8_ + r * kStride;
            for (int c = 0; c < kW; ++c)
                row[kBorder + c] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                           : (uint8_t)rnd_.random();
            memset(row, row[kBorder], kBorder);
            memset(row + kBorder + kW, row[kBorder + kW - 1], kBorder);
        }
        for (int i = 0; i < kStride * (kH + 2 * kBorder); ++i)
            src16_[i] = src8_[i];
    }

    // A single-reference or second-reference prediction writes dst, a first
    // compound reference the CONV_BUF_TYPE buffer
    void check(const char *kernel, int iter, int mode, int ref,
               int is_compound) {
        for (int r = 0; r < height_; ++r) {
            for (int c = 0; c < width_; ++c) {
                const int k = r * kDstStride + c;
                if (is_compound && ref == 0) {
                    ASSERT_EQ(conv16_[k], conv8_[k])
                        << kernel << " " << width_ << "x" << height_
                        << " iteration " << iter << " at " << r << "," << c;
                } else {
                    ASSERT_EQ(dst16_[k], dst8_[k])
                        << kernel << " " << width_ << "x" << height_
                        << " iteration " << iter << " mode " << mode << " at "
                        << r << "," << c;
                }
            }
        }
    }

    SVTRandom rnd_;
    const int width_;
    const int height_;
    const uint64_t required_;
    const LbdWarpAffineFunc affine_;
    const LbdExtWarpFunc ext_;
    PadBlock box_[MAX_WARP_BD_SQ];
    uint8_t src8_[kStride * (kH + 2 * kBorder)];
    uint16_t src16_[kStride * (kH + 2 * kBorder)];
    uint8_t dst8_[kDstStride * 256];
    uint16_t dst16_[kDstStride * 256];
    CONV_BUF_TYPE conv8_[kDstStride * 256];
    CONV_BUF_TYPE conv16_[kDstStride * 256];
};

TEST_P(AvmLbdWarpTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdWarpTest, ExtremeTest) {
    run(true);
}

#define WARP_SIZES(P, req, affine, ext)                           \
    P(4, 4, req, affine, ext), P(4, 8, req, affine, ext),         \
        P(8, 4, req, affine, ext), P(8, 8, req, affine, ext),     \
        P(4, 16, req, affine, ext), P(16, 4, req, affine, ext),   \
        P(16, 16, req, affine, ext), P(8, 32, req, affine, ext),  \
        P(32, 8, req, affine, ext), P(32, 32, req, affine, ext),  \
        P(16, 64, req, affine, ext), P(64, 64, req, affine, ext), \
        P(128, 128, req, affine, ext), P(256, 256, req, affine, ext)

#define WARP_PARAM(w, h, req, affine, ext)       \
    std::make_tuple(w,                           \
                    h,                           \
                    (uint64_t)(req),             \
                    (LbdWarpAffineFunc)(affine), \
                    (LbdExtWarpFunc)(ext))

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdWarpTest,
    ::testing::Values(WARP_SIZES(WARP_PARAM, 0, av2_warp_affine_lbd_c,
                                 av2_ext_warp_affine_lbd_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    SSE4_1, AvmLbdWarpTest,
    ::testing::Values(WARP_SIZES(WARP_PARAM, SVT_CPU_FLAGS_SSE4_1, NULL,
                                 av2_ext_warp_affine_lbd_sse4_1)));
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdWarpTest,
    ::testing::Values(WARP_SIZES(WARP_PARAM, SVT_CPU_FLAGS_AVX2,
                                 av2_warp_affine_lbd_avx2, NULL)));
#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, AvmLbdWarpTest,
    ::testing::Values(WARP_SIZES(WARP_PARAM, SVT_CPU_FLAGS_NEON,
                                 av2_warp_affine_lbd_neon, NULL)));

#if HAVE_NEON_I8MM
INSTANTIATE_TEST_SUITE_P(
    NEON_I8MM, AvmLbdWarpTest,
    ::testing::Values(WARP_SIZES(WARP_PARAM, SVT_CPU_FLAGS_NEON_I8MM,
                                 av2_warp_affine_lbd_neon_i8mm, NULL)));
#endif  // HAVE_NEON_I8MM

#if HAVE_SVE
INSTANTIATE_TEST_SUITE_P(
    SVE, AvmLbdWarpTest,
    ::testing::Values(WARP_SIZES(WARP_PARAM, SVT_CPU_FLAGS_SVE,
                                 av2_warp_affine_lbd_sve, NULL)));
#endif  // HAVE_SVE
#endif  // ARCH_AARCH64

// The inter-intra blend: avm_blend_a64_mask_lbd against the 16-bit
// avm_highbd_blend_a64_mask_c at bd = 8, with every mask subsampling
using LbdBlendA64MaskFunc = void (*)(uint8_t *dst, uint32_t dst_stride,
                                     const uint8_t *src0, uint32_t src0_stride,
                                     const uint8_t *src1, uint32_t src1_stride,
                                     const uint8_t *mask, uint32_t mask_stride,
                                     int w, int h, int subw, int subh);

using AvmLbdBlendA64MaskParam =
    std::tuple<int, int, uint64_t, LbdBlendA64MaskFunc>;

class AvmLbdBlendA64MaskTest
    : public ::testing::TestWithParam<AvmLbdBlendA64MaskParam> {
  public:
    AvmLbdBlendA64MaskTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          required_(TEST_GET_PARAM(2)),
          tst_func_(TEST_GET_PARAM(3)) {
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void run(bool extreme) {
        for (int iter = 0; iter < 64; ++iter) {
            const int subw = iter & 1;
            const int subh = (iter >> 1) & 1;
            for (int i = 0; i < kStride * kStride; ++i) {
                src0_8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                     : (uint8_t)rnd_.random();
                src1_8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                     : (uint8_t)rnd_.random();
                src0_16_[i] = src0_8_[i];
                src1_16_[i] = src1_8_[i];
                dst8_[i] = (uint8_t)(dst16_[i] = rnd_.random() & 255);
            }
            for (int i = 0; i < kMaskStride * kMaskStride; ++i)
                mask_[i] = extreme ? ((rnd_.random() & 1) ? 64 : 0)
                                   : rnd_.random() % 65;
            avm_highbd_blend_a64_mask_c(dst16_,
                                        kStride,
                                        src0_16_,
                                        kStride,
                                        src1_16_,
                                        kStride,
                                        mask_,
                                        kMaskStride,
                                        width_,
                                        height_,
                                        subw,
                                        subh,
                                        8);
            tst_func_(dst8_,
                      kStride,
                      src0_8_,
                      kStride,
                      src1_8_,
                      kStride,
                      mask_,
                      kMaskStride,
                      width_,
                      height_,
                      subw,
                      subh);
            for (int r = 0; r < height_; ++r) {
                for (int c = 0; c < width_; ++c) {
                    ASSERT_EQ(dst16_[r * kStride + c], dst8_[r * kStride + c])
                        << width_ << "x" << height_ << " subw " << subw
                        << " subh " << subh << " at " << r << "," << c;
                }
            }
        }
    }

  protected:
    static const int kStride = 128, kMaskStride = 256;

    SVTRandom rnd_;
    const int width_;
    const int height_;
    const uint64_t required_;
    const LbdBlendA64MaskFunc tst_func_;
    uint8_t src0_8_[kStride * kStride], src1_8_[kStride * kStride];
    uint16_t src0_16_[kStride * kStride], src1_16_[kStride * kStride];
    uint8_t dst8_[kStride * kStride];
    uint16_t dst16_[kStride * kStride];
    uint8_t mask_[kMaskStride * kMaskStride];
};

TEST_P(AvmLbdBlendA64MaskTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdBlendA64MaskTest, ExtremeTest) {
    run(true);
}

// The power-of-two sizes from 2 (the C fallback) to 128
#define BLEND_A64_SIZES(P, req, func)                                     \
    P(2, 2, req, func), P(4, 4, req, func), P(4, 8, req, func),           \
        P(8, 4, req, func), P(8, 8, req, func), P(8, 32, req, func),      \
        P(32, 8, req, func), P(16, 16, req, func), P(16, 64, req, func),  \
        P(64, 16, req, func), P(32, 32, req, func), P(64, 64, req, func), \
        P(128, 128, req, func), P(4, 16, req, func), P(16, 4, req, func)

#define BLEND_A64_PARAM(w, h, req, func) \
    std::make_tuple(w, h, (uint64_t)(req), func)

INSTANTIATE_TEST_SUITE_P(C, AvmLbdBlendA64MaskTest,
                         ::testing::Values(BLEND_A64_SIZES(
                             BLEND_A64_PARAM, 0, avm_blend_a64_mask_lbd_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    SSE4_1, AvmLbdBlendA64MaskTest,
    ::testing::Values(BLEND_A64_SIZES(BLEND_A64_PARAM, SVT_CPU_FLAGS_SSE4_1,
                                      avm_blend_a64_mask_lbd_sse4_1)));
#endif  // ARCH_X86_64

// The chroma directional predictors: SVT's 8-bit zone predictors (no
// upsampling) against AVM's 16-bit ones with mrl_index 0, for every transform
// size and every angle of each zone (dr_predictor_lbd())
using LbdDrZ1Func = void (*)(uint8_t *dst, ptrdiff_t stride, int32_t bw,
                             int32_t bh, const uint8_t *above,
                             const uint8_t *left, int32_t upsample_above,
                             int32_t dx, int32_t dy);
using LbdDrZ2Func = void (*)(uint8_t *dst, ptrdiff_t stride, int32_t bw,
                             int32_t bh, const uint8_t *above,
                             const uint8_t *left, int32_t upsample_above,
                             int32_t upsample_left, int32_t dx, int32_t dy);

// Required CPU flags, the three zone kernels
using AvmLbdChromaDrParam =
    std::tuple<uint64_t, LbdDrZ1Func, LbdDrZ2Func, LbdDrZ1Func>;

class AvmLbdChromaDrPredTest
    : public ::testing::TestWithParam<AvmLbdChromaDrParam> {
  public:
    AvmLbdChromaDrPredTest()
        : rnd_(8, false),
          required_(TEST_GET_PARAM(0)),
          z1_(TEST_GET_PARAM(1)),
          z2_(TEST_GET_PARAM(2)),
          z3_(TEST_GET_PARAM(3)) {
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void run(bool extreme) {
        // above[-1] / left[-1] are the top-left sample; the predictors read up
        // to bw + bh samples past the start
        static const int kNbr = 2 * 64 + 2 * 64 + 32;
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            const int bw = tx_size_wide[tx], bh = tx_size_high[tx];
            for (int angle = 3; angle < 270; angle += 3) {
                if (angle == 90 || angle == 180)
                    continue;
                for (int i = 0; i < kNbr; ++i) {
                    above8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                         : (uint8_t)rnd_.random();
                    left8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                        : (uint8_t)rnd_.random();
                    above16_[i] = above8_[i];
                    left16_[i] = left8_[i];
                }
                const uint8_t *a8 = above8_ + 16, *l8 = left8_ + 16;
                const uint16_t *a16 = above16_ + 16, *l16 = left16_ + 16;
                const int dx = av2_get_dx(angle), dy = av2_get_dy(angle);
                // a sentinel outside the block catches stores past bw / bh
                memset(dst8_, 0xa5, sizeof(dst8_));
                memset(dst16_, 0, sizeof(dst16_));
                if (angle < 90) {
                    av2_highbd_dr_prediction_z1_c(
                        dst16_, kStride, bw, bh, a16, l16, dx, dy, 8, 0);
                    z1_(dst8_, kStride, bw, bh, a8, l8, 0, dx, dy);
                } else if (angle < 180) {
                    av2_highbd_dr_prediction_z2_c(
                        dst16_, kStride, bw, bh, a16, l16, dx, dy, 8, 0);
                    z2_(dst8_, kStride, bw, bh, a8, l8, 0, 0, dx, dy);
                } else {
                    av2_highbd_dr_prediction_z3_c(
                        dst16_, kStride, bw, bh, a16, l16, dx, dy, 8, 0);
                    z3_(dst8_, kStride, bw, bh, a8, l8, 0, dx, dy);
                }
                for (int r = 0; r < bh; ++r)
                    for (int c = 0; c < bw; ++c)
                        ASSERT_EQ(dst16_[r * kStride + c],
                                  dst8_[r * kStride + c])
                            << bw << "x" << bh << " angle " << angle << " at "
                            << r << "," << c;
                for (int r = 0; r < 64; ++r)
                    for (int c = (r < bh ? bw : 0); c < kStride; ++c)
                        ASSERT_EQ(dst8_[r * kStride + c], 0xa5)
                            << bw << "x" << bh << " angle " << angle
                            << " wrote outside the block at " << r << "," << c;
            }
        }
    }

  protected:
    static const int kStride = 64;
    SVTRandom rnd_;
    const uint64_t required_;
    const LbdDrZ1Func z1_;
    const LbdDrZ2Func z2_;
    const LbdDrZ1Func z3_;
    uint8_t above8_[512], left8_[512];
    uint16_t above16_[512], left16_[512];
    uint8_t dst8_[kStride * 64];
    uint16_t dst16_[kStride * 64];
};

TEST_P(AvmLbdChromaDrPredTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdChromaDrPredTest, ExtremeTest) {
    run(true);
}

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdChromaDrPredTest,
    ::testing::Values(std::make_tuple((uint64_t)0, svt_av2_dr_prediction_z1_c,
                                      svt_av2_dr_prediction_z2_c,
                                      svt_av2_dr_prediction_z3_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdChromaDrPredTest,
    ::testing::Values(std::make_tuple((uint64_t)SVT_CPU_FLAGS_AVX2,
                                      svt_av2_dr_prediction_z1_avx2,
                                      svt_av2_dr_prediction_z2_avx2,
                                      svt_av2_dr_prediction_z3_avx2)));
#endif  // ARCH_X86_64

// The DC predictor of large CfL blocks (above or left > 32), from subsampled
// neighbours
TEST(AvmLbdDcSubsampledTest, MatchTest) {
    SVTRandom rnd(8, false);
    static uint8_t above8[64], left8[64], dst8[64 * 64];
    static uint16_t above16[64], left16[64], dst16[64 * 64];
    for (int bw = 4; bw <= 64; bw *= 2) {
        for (int bh = 4; bh <= 64; bh *= 2) {
            for (int have = 0; have < 4; ++have) {
                for (int i = 0; i < 64; ++i) {
                    above16[i] = above8[i] = (uint8_t)rnd.random();
                    left16[i] = left8[i] = (uint8_t)rnd.random();
                }
                highbd_dc_predictor_subsampled(
                    dst16, 64, have & 1, have >> 1, bw, bh, above16, left16, 8);
                dc_predictor_subsampled_lbd(
                    dst8, 64, have & 1, have >> 1, bw, bh, above8, left8);
                for (int r = 0; r < bh; ++r)
                    for (int c = 0; c < bw; ++c)
                        ASSERT_EQ(dst16[r * 64 + c], dst8[r * 64 + c])
                            << bw << "x" << bh << " have " << have;
            }
        }
    }
}

// The BAWP weighting of the 8-bit inter path against the 16-bit C kernel, for
// the block sizes of every plane and the odd sizes of the C fallback
using LbdBawpFunc = void (*)(uint8_t *dst, int dst_stride, int16_t alpha,
                             int32_t beta, int shift, int bw, int bh);

// Required CPU flags, the kernel
using AvmLbdBawpParam = std::tuple<uint64_t, LbdBawpFunc>;

class AvmLbdBawpTest : public ::testing::TestWithParam<AvmLbdBawpParam> {
  public:
    AvmLbdBawpTest()
        : rnd_(16, false),
          required_(TEST_GET_PARAM(0)),
          func_(TEST_GET_PARAM(1)) {
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void run(bool extreme) {
        static const int kSizes[] = {2, 4, 6, 8, 12, 16, 32, 64, 128};
        for (int bw : kSizes) {
            for (int bh : kSizes) {
                for (int iter = 0; iter < 8; ++iter) {
                    // alpha: the derived (any 16-bit) or explicit
                    // (256 +- k * 16) scale; beta: the offset at shift 8
                    const int16_t alpha =
                        extreme ? (int16_t)((iter & 1) ? 32767 : -32768)
                                : (int16_t)((int)(rnd_.random() % 1024) - 256);
                    const int32_t beta =
                        extreme
                            ? ((iter & 2) ? (1 << 22) : -(1 << 22))
                            : (int32_t)(rnd_.random() % (1 << 17)) - (1 << 16);
                    for (int i = 0; i < kStride * 128; ++i) {
                        dst8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                           : (uint8_t)rnd_.random();
                        dst16_[i] = dst8_[i];
                    }
                    av2_make_bawp_block_c(
                        dst16_, kStride, alpha, beta, 8, bw, bh, 8);
                    func_(dst8_, kStride, alpha, beta, 8, bw, bh);
                    for (int i = 0; i < kStride * 128; ++i)
                        ASSERT_EQ(dst16_[i], dst8_[i])
                            << bw << "x" << bh << " alpha " << alpha << " beta "
                            << beta << " at " << i / kStride << ","
                            << i % kStride;
                }
            }
        }
    }

  protected:
    static const int kStride = 136;
    SVTRandom rnd_;
    const uint64_t required_;
    const LbdBawpFunc func_;
    uint8_t dst8_[kStride * 128];
    uint16_t dst16_[kStride * 128];
};

TEST_P(AvmLbdBawpTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdBawpTest, ExtremeTest) {
    run(true);
}

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdBawpTest,
    ::testing::Values(std::make_tuple((uint64_t)0, av2_make_bawp_block_lbd_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdBawpTest,
    ::testing::Values(std::make_tuple((uint64_t)SVT_CPU_FLAGS_AVX2,
                                      av2_make_bawp_block_lbd_avx2)));
#endif  // ARCH_X86_64

// The intra DIP predictor of the 8-bit path against the 16-bit one at bd = 8,
// for every transform size, every mode (transposed or not), with the rtcd
// resampling of each instruction set
class AvmLbdDipTest : public ::testing::TestWithParam<uint64_t> {
  public:
    AvmLbdDipTest() : rnd_(8, false), flags_(GetParam()) {
    }

    void SetUp() override {
        const uint64_t cpu_flags = svt_aom_get_cpu_flags_to_use();
        if ((cpu_flags & flags_) != flags_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
        svt_aom_setup_common_rtcd_internal(flags_);
    }

    void run(bool extreme) {
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            const int bw = tx_size_wide[tx], bh = tx_size_high[tx];
            for (int mode = 0; mode < INTRA_DIP_MODE_CNT * 2; ++mode) {
                const int dip_mode = (mode % INTRA_DIP_MODE_CNT) |
                                     ((mode / INTRA_DIP_MODE_CNT) << 4);
                // above[-1] / left[-1] are the top-left sample; the predictor
                // reads the edges plus a quarter of the block past them
                for (int i = 0; i < kNbr; ++i) {
                    above8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                         : (uint8_t)rnd_.random();
                    left8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                                        : (uint8_t)rnd_.random();
                    above16_[i] = above8_[i];
                    left16_[i] = left8_[i];
                }
                left8_[16] = above8_[16];
                left16_[16] = above16_[16];
                memset(dst8_, 0, sizeof(dst8_));
                memset(dst16_, 0, sizeof(dst16_));
                av2_highbd_intra_dip_predictor(dip_mode,
                                               dst16_,
                                               kStride,
                                               above16_ + 17,
                                               left16_ + 17,
                                               (TX_SIZE)tx,
                                               8);
                av2_intra_dip_predictor_lbd(dip_mode,
                                            dst8_,
                                            kStride,
                                            above8_ + 17,
                                            left8_ + 17,
                                            (TX_SIZE)tx);
                for (int r = 0; r < bh; ++r)
                    for (int c = 0; c < bw; ++c)
                        ASSERT_EQ(dst16_[r * kStride + c],
                                  dst8_[r * kStride + c])
                            << bw << "x" << bh << " mode " << dip_mode << " at "
                            << r << "," << c;
            }
        }
    }

  protected:
    static const int kStride = 64;
    static const int kNbr = 17 + 64 + 16 + 16;
    SVTRandom rnd_;
    const uint64_t flags_;
    uint8_t above8_[kNbr], left8_[kNbr];
    uint16_t above16_[kNbr], left16_[kNbr];
    uint8_t dst8_[kStride * 64];
    uint16_t dst16_[kStride * 64];
};

TEST_P(AvmLbdDipTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdDipTest, ExtremeTest) {
    run(true);
}

INSTANTIATE_TEST_SUITE_P(C, AvmLbdDipTest, ::testing::Values((uint64_t)0));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdDipTest,
                         ::testing::Values((uint64_t)SVT_CPU_FLAGS_AVX2));
#endif  // ARCH_X86_64

// CfL / MHCCP: the 8-bit kernels against the 16-bit C at bd = 8
class AvmLbdCflTest : public ::testing::Test {
  protected:
    static const int kStride = 2 * CFL_BUF_LINE + 16;
    static const int kOrg = 8 * kStride + 8;
    static const int kOut = CFL_BUF_LINE * 2 * CFL_BUF_LINE;

    void fill(bool extreme) {
        for (int i = 0; i < kStride * (2 * CFL_BUF_LINE + 16); ++i) {
            in8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                              : (uint8_t)rnd_.random();
            in16_[i] = in8_[i];
        }
        for (int i = 0; i < kOut; ++i)
            out8_[i] = out16_[i] = 0x5a5a;
    }

#ifdef ARCH_X86_64
    // The AVX2 version of the 8-bit kernel just checked, on the same input
    bool avx2() {
        if (!(svt_aom_get_cpu_flags_to_use() & SVT_CPU_FLAGS_AVX2))
            return false;
        for (int i = 0; i < kOut; ++i)
            out8_[i] = 0x5a5a;
        return true;
    }

    // avx2(), against the 16-bit AVX2 kernel (the MHCCP fetches store whole
    // vectors past the C region)
    bool avx2_vs_avx2() {
        if (!avx2())
            return false;
        for (int i = 0; i < kOut; ++i)
            out16_[i] = 0x5a5a;
        return true;
    }
#endif  // ARCH_X86_64

    void expect_out(const char *what, int tx) {
        for (int i = 0; i < kOut; ++i)
            ASSERT_EQ(out16_[i], out8_[i])
                << what << " tx " << tx << " at " << i / CFL_BUF_LINE << ","
                << i % CFL_BUF_LINE;
    }

    SVTRandom rnd_{8, false};
    uint8_t in8_[kStride * (2 * CFL_BUF_LINE + 16)];
    uint16_t in16_[kStride * (2 * CFL_BUF_LINE + 16)];
    uint16_t out8_[kOut], out16_[kOut];
};

TEST_F(AvmLbdCflTest, LumaSubsampling) {
    for (int extreme = 0; extreme < 2; ++extreme) {
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            const int w = tx_size_wide[tx], h = tx_size_high[tx];
            const uint8_t *i8 = in8_ + kOrg;
            const uint16_t *i16 = in16_ + kOrg;
            fill(extreme);
            av2_cfl_get_luma_subsampling_420_hbd_c((TX_SIZE)tx)(
                i16, kStride, out16_);
            cfl_luma_subsampling_420_lbd_c(i8, kStride, out8_, w, h);
            expect_out("420", tx);
#ifdef ARCH_X86_64
            if (avx2()) {
                cfl_luma_subsampling_420_lbd_avx2(i8, kStride, out8_, w, h);
                expect_out("420 avx2", tx);
            }
#endif  // ARCH_X86_64
            fill(extreme);
            cfl_luma_subsampling_420_hbd_121_c(i16, kStride, out16_, w, h);
            cfl_luma_subsampling_420_lbd_121_c(i8, kStride, out8_, w, h);
            expect_out("420 121", tx);
#ifdef ARCH_X86_64
            if (avx2()) {
                cfl_luma_subsampling_420_lbd_121_avx2(i8, kStride, out8_, w, h);
                expect_out("420 121 avx2", tx);
            }
#endif  // ARCH_X86_64
            fill(extreme);
            cfl_luma_subsampling_420_hbd_colocated_c(
                i16, kStride, out16_, w, h);
            cfl_luma_subsampling_420_lbd_colocated_c(i8, kStride, out8_, w, h);
            expect_out("420 colocated", tx);
#ifdef ARCH_X86_64
            if (avx2()) {
                cfl_luma_subsampling_420_lbd_colocated_avx2(
                    i8, kStride, out8_, w, h);
                expect_out("420 colocated avx2", tx);
            }
#endif  // ARCH_X86_64
            fill(extreme);
            av2_cfl_get_luma_subsampling_422_hbd_c((TX_SIZE)tx)(
                i16, kStride, out16_);
            cfl_luma_subsampling_422_lbd_c(i8, kStride, out8_, w, h);
            expect_out("422", tx);
            for (int filter = 0; filter < 3; ++filter) {
                fill(extreme);
                cfl_adaptive_luma_subsampling_422_hbd_c(
                    i16, kStride, out16_, w, h, filter);
                cfl_adaptive_luma_subsampling_422_lbd_c(
                    i8, kStride, out8_, w, h, filter);
                expect_out("422 adaptive", tx);
            }
            fill(extreme);
            cfl_luma_subsampling_444_hbd_c(i16, kStride, out16_, w, h);
            cfl_luma_subsampling_444_lbd_c(i8, kStride, out8_, w, h);
            expect_out("444", tx);
            if (HasFatalFailure())
                return;
        }
    }
}

#ifdef ARCH_X86_64
// The 4:2:0 filters on 128-wide luma (blocks larger than 64): the left
// neighbour of the samples at a multiple of 64
TEST_F(AvmLbdCflTest, LumaSubsampling128) {
    if (!(svt_aom_get_cpu_flags_to_use() & SVT_CPU_FLAGS_AVX2))
        GTEST_SKIP() << "AVX2 not supported by the CPU";
    static const int kHeights[] = {32, 64, 128};
    for (int extreme = 0; extreme < 2; ++extreme) {
        for (int hi = 0; hi < 3; ++hi) {
            const int w = 128, h = kHeights[hi];
            const uint8_t *i8 = in8_ + kOrg;
            const uint16_t *i16 = in16_ + kOrg;
            fill(extreme);
            // (the box filter: against the 8-bit C, checked above against the
            // 16-bit one)
            cfl_luma_subsampling_420_lbd_c(i8, kStride, out16_, w, h);
            cfl_luma_subsampling_420_lbd_avx2(i8, kStride, out8_, w, h);
            expect_out("420 avx2 128", h);
            fill(extreme);
            cfl_luma_subsampling_420_hbd_121_c(i16, kStride, out16_, w, h);
            cfl_luma_subsampling_420_lbd_121_avx2(i8, kStride, out8_, w, h);
            expect_out("420 121 avx2 128", h);
            fill(extreme);
            cfl_luma_subsampling_420_hbd_colocated_c(
                i16, kStride, out16_, w, h);
            cfl_luma_subsampling_420_lbd_colocated_avx2(
                i8, kStride, out8_, w, h);
            expect_out("420 colocated avx2 128", h);
            if (HasFatalFailure())
                return;
        }
    }
}
#endif  // ARCH_X86_64

TEST_F(AvmLbdCflTest, Predict) {
    static int16_t ac[CFL_BUF_SQUARE];
    static uint8_t dst8[64 * 64], dst8_avx2[64 * 64];
    static uint16_t dst16[64 * 64];
#ifdef ARCH_X86_64
    const bool has_avx2 =
        (svt_aom_get_cpu_flags_to_use() & SVT_CPU_FLAGS_AVX2) != 0;
#endif  // ARCH_X86_64
    for (int iter = 0; iter < 4; ++iter) {
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            const int w = tx_size_wide[tx], h = tx_size_high[tx];
            for (int i = 0; i < CFL_BUF_SQUARE; ++i)
                ac[i] = (int16_t)((int)(rnd_.random() % 4096) - 2048);
            for (int i = 0; i < 64 * 64; ++i)
                dst16[i] = dst8[i] = dst8_avx2[i] = (uint8_t)rnd_.random();
            // |alpha_q3| < 2048: the range of the SIMD kernels (CfL alphas are
            // at most 16 << 5)
            const int alpha_q3 = (int)(rnd_.random() % 4095) - 2047;
            av2_cfl_predict_hbd_c(ac, dst16, 64, alpha_q3, 8, w, h);
            av2_cfl_predict_lbd_c(ac, dst8, 64, alpha_q3, w, h);
            for (int i = 0; i < 64 * 64; ++i)
                ASSERT_EQ(dst16[i], dst8[i]) << "tx " << tx << " at " << i;
#ifdef ARCH_X86_64
            if (has_avx2) {
                av2_cfl_predict_lbd_avx2(ac, dst8_avx2, 64, alpha_q3, w, h);
                for (int i = 0; i < 64 * 64; ++i)
                    ASSERT_EQ(dst16[i], dst8_avx2[i])
                        << "avx2 tx " << tx << " at " << i;
            }
#endif  // ARCH_X86_64
        }
    }
}

TEST_F(AvmLbdCflTest, MhccpPredict) {
    static uint8_t dst8[64 * 64], dst8_avx2[64 * 64];
    static uint16_t dst16[64 * 64];
#ifdef ARCH_X86_64
    const bool has_avx2 =
        (svt_aom_get_cpu_flags_to_use() & SVT_CPU_FLAGS_AVX2) != 0;
#endif  // ARCH_X86_64
    for (int iter = 0; iter < 4; ++iter) {
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            const int w = tx_size_wide[tx], h = tx_size_high[tx];
            for (int cfg = 0; cfg < 12; ++cfg) {
                const int dir = cfg % 3;
                const bool have_top = (cfg / 3) & 1, have_left = (cfg / 6) & 1;
                // q3 luma (8 x 8-bit) with a row and a column above / left
                static uint16_t q3[(CFL_BUF_LINE * 2) * (CFL_BUF_LINE + 1)];
                for (size_t i = 0; i < sizeof(q3) / sizeof(q3[0]); ++i)
                    q3[i] = (uint16_t)((rnd_.random() & 255) << 3);
                int32_t alpha[MHCCP_NUM_PARAMS];
                for (int k = 0; k < MHCCP_NUM_PARAMS; ++k)
                    alpha[k] = (int32_t)(rnd_.random() % (1 << 17)) - (1 << 16);
                for (int i = 0; i < 64 * 64; ++i)
                    dst16[i] = dst8[i] = dst8_avx2[i] = 0;
                const uint16_t *in = q3 + CFL_BUF_LINE * 2 + 1;
                mhccp_predict_hv_hbd_c(
                    in, dst16, have_top, have_left, 64, alpha, 8, w, h, dir);
                mhccp_predict_hv_lbd_c(
                    in, dst8, have_top, have_left, 64, alpha, w, h, dir);
                for (int i = 0; i < 64 * 64; ++i)
                    ASSERT_EQ(dst16[i], dst8[i])
                        << "tx " << tx << " dir " << dir << " at " << i;
#ifdef ARCH_X86_64
                if (has_avx2) {
                    mhccp_predict_hv_lbd_avx2(in,
                                              dst8_avx2,
                                              have_top,
                                              have_left,
                                              64,
                                              alpha,
                                              w,
                                              h,
                                              dir);
                    for (int i = 0; i < 64 * 64; ++i)
                        ASSERT_EQ(dst16[i], dst8_avx2[i])
                            << "avx2 tx " << tx << " dir " << dir << " at "
                            << i;
                }
#endif  // ARCH_X86_64
            }
        }
    }
}

TEST_F(AvmLbdCflTest, MhccpFetch) {
    for (int extreme = 0; extreme < 2; ++extreme) {
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            const int w = tx_size_wide[tx], h = tx_size_high[tx];
            if (w > 32 || h > 32)
                continue;
            for (int cfg = 0; cfg < 8; ++cfg) {
                const int above = (cfg & 1) ? LINE_NUM + 1 : 0;
                const int left = (cfg & 2) ? LINE_NUM + 1 : 0;
                const int top_sb = (cfg >> 2) & 1;
                const int ref_w = AVMMIN(left + 2 * w, 2 * CFL_BUF_LINE - 8);
                const int ref_h = AVMMIN(above + 2 * h, CFL_BUF_LINE - 8);
                // Chroma: the block's chroma neighbours
                fill(extreme);
                av2_mhccp_implicit_fetch_neighbor_chroma_c(in16_ + kOrg,
                                                           kStride,
                                                           (TX_SIZE)tx,
                                                           above,
                                                           left,
                                                           top_sb,
                                                           ref_w,
                                                           ref_h,
                                                           out16_);
                av2_mhccp_implicit_fetch_neighbor_chroma_lbd_c(in8_ + kOrg,
                                                               kStride,
                                                               (TX_SIZE)tx,
                                                               above,
                                                               left,
                                                               top_sb,
                                                               ref_w,
                                                               ref_h,
                                                               out8_);
                expect_out("mhccp chroma", tx);
#ifdef ARCH_X86_64
                if (avx2_vs_avx2()) {
                    av2_mhccp_implicit_fetch_neighbor_chroma_avx2(in16_ + kOrg,
                                                                  kStride,
                                                                  (TX_SIZE)tx,
                                                                  above,
                                                                  left,
                                                                  top_sb,
                                                                  ref_w,
                                                                  ref_h,
                                                                  out16_);
                    av2_mhccp_implicit_fetch_neighbor_chroma_lbd_avx2(
                        in8_ + kOrg,
                        kStride,
                        (TX_SIZE)tx,
                        above,
                        left,
                        top_sb,
                        ref_w,
                        ref_h,
                        out8_);
                    expect_out("mhccp chroma avx2", tx);
                }
#endif  // ARCH_X86_64

                // Luma 4:2:0, every downsampling filter
                for (int filter = 0; filter < 3; ++filter) {
                    const int above_l = above << 1, left_l = left << 1;
                    const int ref_wl =
                        AVMMIN(left_l + 4 * w, 2 * CFL_BUF_LINE - 8);
                    const int ref_hl =
                        AVMMIN(above_l + 4 * h, 2 * CFL_BUF_LINE - 8);
                    fill(extreme);
                    av2_mhccp_implicit_fetch_neighbor_luma_420_c(
                        in16_ + kOrg,
                        kStride,
                        above_l,
                        left_l,
                        top_sb,
                        ref_wl,
                        ref_hl,
                        1,
                        (uint8_t)filter,
                        2 * w,
                        2 * h,
                        out16_,
                        CFL_BUF_LINE * 2);
                    av2_mhccp_implicit_fetch_neighbor_luma_420_lbd_c(
                        in8_ + kOrg,
                        kStride,
                        above_l,
                        left_l,
                        top_sb,
                        ref_wl,
                        ref_hl,
                        1,
                        (uint8_t)filter,
                        2 * w,
                        2 * h,
                        out8_,
                        CFL_BUF_LINE * 2);
                    expect_out("mhccp luma 420", tx);
#ifdef ARCH_X86_64
                    if (avx2_vs_avx2()) {
                        av2_mhccp_implicit_fetch_neighbor_luma_420_avx2(
                            in16_ + kOrg,
                            kStride,
                            above_l,
                            left_l,
                            top_sb,
                            ref_wl,
                            ref_hl,
                            1,
                            (uint8_t)filter,
                            2 * w,
                            2 * h,
                            out16_,
                            CFL_BUF_LINE * 2);
                        av2_mhccp_implicit_fetch_neighbor_luma_420_lbd_avx2(
                            in8_ + kOrg,
                            kStride,
                            above_l,
                            left_l,
                            top_sb,
                            ref_wl,
                            ref_hl,
                            1,
                            (uint8_t)filter,
                            2 * w,
                            2 * h,
                            out8_,
                            CFL_BUF_LINE * 2);
                        expect_out("mhccp luma 420 avx2", tx);
                    }
#endif  // ARCH_X86_64
                }
                if (HasFatalFailure())
                    return;
            }
        }
    }
}

// The 8-bit destination inverse transforms against the 16-bit C at bd = 8:
// every AV2 transform size and primary type of its sets, with and without DDT,
// random and saturating coefficients and destinations
using InvTxfmLbdFunc = void (*)(const tran_low_t *input, uint8_t *dest,
                                int stride, const TxfmParam *txfm_param);
using InvTxfmHbdFunc = void (*)(const tran_low_t *input, uint16_t *dest,
                                int stride, const TxfmParam *txfm_param);
// Required CPU flags, inv_txfm_lbd, av2_lossless_inv_idtx_add_lbd, and the
// 16-bit inv_txfm of the same instruction set (the reference)
using AvmLbdInvTxfmParam =
    std::tuple<uint64_t, InvTxfmLbdFunc, InvTxfmLbdFunc, InvTxfmHbdFunc>;

// Whether the 1-D kernels of a primary type exist for the size: ADST /
// FLIPADST only up to 16 samples, a 32-sample side DCT or identity, a 64-sample
// side DCT (the orientation rule of the long-side transform sets)
static bool inv_txfm_kernels_exist(int tx, int type) {
    // 0: DCT, 1: ADST / FLIPADST, 2: identity
    static const int ver[TX_TYPES] = {
        0, 1, 0, 1, 1, 0, 1, 1, 1, 2, 0, 2, 1, 2, 1, 2};
    static const int hor[TX_TYPES] = {
        0, 0, 1, 1, 0, 1, 1, 1, 1, 2, 2, 0, 2, 1, 2, 1};
    const int w = tx_size_wide[tx], h = tx_size_high[tx];
    const int kinds[2] = {hor[type], ver[type]}, len[2] = {w, h};
    for (int d = 0; d < 2; ++d) {
        if (kinds[d] == 1 && len[d] > 16)
            return false;
        if (kinds[d] == 2 && len[d] > 32)
            return false;
    }
    return true;
}

class AvmLbdInvTxfmTest : public ::testing::TestWithParam<AvmLbdInvTxfmParam> {
  public:
    AvmLbdInvTxfmTest()
        : rnd_(16, false),
          required_(TEST_GET_PARAM(0)),
          inv_(TEST_GET_PARAM(1)),
          idtx_(TEST_GET_PARAM(2)),
          ref_(TEST_GET_PARAM(3)) {
    }

    void *operator new(size_t size) {
        if (void *ptr = svt_aom_memalign(alignof(AvmLbdInvTxfmTest), size))
            return ptr;
        throw std::bad_alloc();
    }

    void operator delete(void *ptr) {
        svt_aom_free(ptr);
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void fill(bool extreme, int coeff_bits) {
        const int lim = 1 << coeff_bits;
        for (int i = 0; i < MAX_TX_SQUARE; ++i) {
            if (extreme)
                coeff_[i] = (rnd_.random() & 1) ? lim - 1 : -lim;
            else
                coeff_[i] = (int32_t)(rnd_.random() % (2 * lim)) - lim;
        }
        for (int i = 0; i < kStride * 64; ++i) {
            dst8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                               : (uint8_t)rnd_.random();
            dst16_[i] = dst8_[i];
        }
    }

    void expect_dst(const char *what, int tx, int type) {
        for (int i = 0; i < kStride * 64; ++i)
            ASSERT_EQ(dst16_[i], dst8_[i])
                << what << " tx " << tx << " type " << type << " at "
                << i / kStride << "," << i % kStride;
    }

    void run(bool extreme) {
        TxfmParam p;
        memset(&p, 0, sizeof(p));
        p.bd = 8;
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            p.tx_size = (TX_SIZE)tx;
            // the primary types of every set the size can use
            int set_of[TX_TYPES];
            for (int t = 0; t < TX_TYPES; ++t)
                set_of[t] = -1;
            for (int inter = 0; inter < 2; ++inter)
                for (int reduced = 0; reduced < 4; ++reduced) {
                    const TxSetType set =
                        av2_get_ext_tx_set_type((TX_SIZE)tx, inter, reduced);
                    for (int t = 0; t < TX_TYPES; ++t)
                        if (av2_ext_tx_used[set][t])
                            set_of[t] = set;
                }
            for (int type = 0; type < TX_TYPES; ++type) {
                if (set_of[type] < 0 || !inv_txfm_kernels_exist(tx, type))
                    continue;
                p.primary_tx_type = (PRIMARY_TX_TYPE)type;
                p.tx_set_type = (TxSetType)set_of[type];
                for (int ddt = 0; ddt < 2; ++ddt) {
                    p.use_ddt = ddt;
                    for (int iter = 0; iter < 3; ++iter) {
                        fill(extreme, extreme ? 15 : 4 + 4 * iter);
                        p.eob =
                            1 + rnd_.random() % av2_get_max_eob((TX_SIZE)tx);
                        ref_(coeff_, dst16_, kStride, &p);
                        inv_(coeff_, dst8_, kStride, &p);
                        expect_dst("inv_txfm", tx, type);
                        if (HasFatalFailure())
                            return;
                    }
                }
            }
            // lossless: IDTX at every size, the 4x4 WHT and the DPCM paths
            p.lossless = 1;
            p.use_ddt = 0;
            for (int iter = 0; iter < 3; ++iter) {
                fill(extreme, extreme ? 15 : 6 + 2 * iter);
                p.primary_tx_type = IDTX;
                av2_lossless_inv_idtx_add_c(coeff_, dst16_, kStride, &p);
                idtx_(coeff_, dst8_, kStride, &p);
                expect_dst("lossless idtx", tx, IDTX);
                av2_lossless_inv_idtx_add_vert_c(coeff_, dst16_, kStride, &p);
                av2_lossless_inv_idtx_add_vert_lbd(coeff_, dst8_, kStride, &p);
                expect_dst("lossless idtx vert", tx, IDTX);
                av2_lossless_inv_idtx_add_horz_c(coeff_, dst16_, kStride, &p);
                av2_lossless_inv_idtx_add_horz_lbd(coeff_, dst8_, kStride, &p);
                expect_dst("lossless idtx horz", tx, IDTX);
                if (tx == TX_4X4) {
                    p.primary_tx_type = DCT_DCT;
                    for (int eob = 1; eob <= 16; eob += 15) {
                        p.eob = eob;
                        inv_txfm_c(coeff_, dst16_, kStride, &p);
                        inv_(coeff_, dst8_, kStride, &p);
                        expect_dst("wht", tx, DCT_DCT);
                        av2_highbd_iwht4x4_vert_add(
                            coeff_, dst16_, kStride, eob, 8);
                        av2_iwht4x4_vert_add_lbd(
                            coeff_, dst8_, kStride, eob, 8);
                        expect_dst("wht vert", tx, DCT_DCT);
                        av2_highbd_iwht4x4_horz_add(
                            coeff_, dst16_, kStride, eob, 8);
                        av2_iwht4x4_horz_add_lbd(
                            coeff_, dst8_, kStride, eob, 8);
                        expect_dst("wht horz", tx, DCT_DCT);
                    }
                }
                if (HasFatalFailure())
                    return;
            }
            p.lossless = 0;
        }
    }

  protected:
    static const int kStride = 64;
    SVTRandom rnd_;
    const uint64_t required_;
    const InvTxfmLbdFunc inv_;
    const InvTxfmLbdFunc idtx_;
    const InvTxfmHbdFunc ref_;
    alignas(32) int32_t coeff_[MAX_TX_SQUARE];
    uint8_t dst8_[kStride * 64];
    uint16_t dst16_[kStride * 64];
};

TEST_P(AvmLbdInvTxfmTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdInvTxfmTest, ExtremeTest) {
    run(true);
}

INSTANTIATE_TEST_SUITE_P(C, AvmLbdInvTxfmTest,
                         ::testing::Values(std::make_tuple(
                             (uint64_t)0, inv_txfm_lbd_c,
                             av2_lossless_inv_idtx_add_lbd_c, inv_txfm_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdInvTxfmTest,
                         ::testing::Values(std::make_tuple(
                             (uint64_t)SVT_CPU_FLAGS_AVX2, inv_txfm_lbd_avx2,
                             av2_lossless_inv_idtx_add_lbd_avx2,
                             inv_txfm_avx2)));
#endif  // ARCH_X86_64

// The 8-bit block copy: SSE2 / AVX2 against C, every width up to 256 (the
// SIMD kernels store aligned rows from 16 wide on: aligned destination with a
// stride multiple of 16)
#ifdef ARCH_X86_64
using LbdCopyFunc = void (*)(const uint8_t *src, ptrdiff_t src_stride,
                             uint8_t *dst, ptrdiff_t dst_stride, int w, int h);

using AvmLbdCopyParam = std::tuple<int, int, uint64_t, LbdCopyFunc>;

class AvmLbdCopyTest : public ::testing::TestWithParam<AvmLbdCopyParam> {
  public:
    AvmLbdCopyTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          required_(TEST_GET_PARAM(2)),
          tst_func_(TEST_GET_PARAM(3)) {
    }

    void SetUp() override {
        if ((svt_aom_get_cpu_flags_to_use() & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
    }

    void run() {
        static const int kStride = 256 + 32;
        alignas(32) static uint8_t src[kStride * 256];
        alignas(32) static uint8_t ref[kStride * 256];
        alignas(32) static uint8_t dst[kStride * 256];
        for (int iter = 0; iter < 4; ++iter) {
            for (int i = 0; i < kStride * 256; ++i) {
                src[i] = (uint8_t)rnd_.random();
                ref[i] = dst[i] = (uint8_t)rnd_.random();
            }
            const int off = iter * 5;
            avm_convolve_copy_c(
                src + off, kStride, ref, kStride, width_, height_);
            tst_func_(src + off, kStride, dst, kStride, width_, height_);
            // The samples right of the block too: nothing written there
            ASSERT_EQ(0, memcmp(ref, dst, sizeof(dst)))
                << width_ << "x" << height_ << " iteration " << iter;
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const uint64_t required_;
    const LbdCopyFunc tst_func_;
};

TEST_P(AvmLbdCopyTest, MatchTest) {
    run();
}

#define COPY_SIZES(req, func)                             \
    std::make_tuple(2, 2, (uint64_t)(req), func),         \
        std::make_tuple(4, 4, (uint64_t)(req), func),     \
        std::make_tuple(8, 8, (uint64_t)(req), func),     \
        std::make_tuple(16, 16, (uint64_t)(req), func),   \
        std::make_tuple(32, 32, (uint64_t)(req), func),   \
        std::make_tuple(64, 64, (uint64_t)(req), func),   \
        std::make_tuple(128, 128, (uint64_t)(req), func), \
        std::make_tuple(128, 256, (uint64_t)(req), func), \
        std::make_tuple(256, 128, (uint64_t)(req), func), \
        std::make_tuple(256, 256, (uint64_t)(req), func)

INSTANTIATE_TEST_SUITE_P(SSE2, AvmLbdCopyTest,
                         ::testing::Values(COPY_SIZES(SVT_CPU_FLAGS_SSE2,
                                                      avm_convolve_copy_sse2)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdCopyTest,
                         ::testing::Values(COPY_SIZES(SVT_CPU_FLAGS_AVX2,
                                                      avm_convolve_copy_avx2)));
#endif  // ARCH_X86_64

}  // namespace
