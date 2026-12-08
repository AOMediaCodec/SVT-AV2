/*
 * Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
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
 * @file AvmLbdScaledPredTest.cc
 *
 * @brief Unit test for the 8-bit prediction from a reference of another size
 * (reference picture resampling):
 * - svt_av2_convolve_2d_scale_lbd against av2_highbd_convolve_2d_scale_c at
 *   bd = 8
 * - svt_av2_ext_warp_affine_scaled_lbd against
 *   av2_ext_highbd_warp_affine_scaled_c at bd = 8
 *
 * Test strategy:
 * AVM predicts 8-bit content at 16 bits, so the 8-bit kernels must give exactly
 * the samples of the 16-bit C kernels on the same 8-bit samples: for every
 * block size, every interpolation filter, every subpel phase, steps from 1/2x
 * to 2x (the reference sizes AVM allows, valid_ref_frame_size()), single
 * reference and compound (the CONV_BUF_TYPE intermediate, then the equal and
 * CWP weighted averages), on random and extreme (0 / 255) samples.
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "svt_malloc.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;

extern "C" void av2_ext_highbd_warp_affine_scaled_c(
    const int32_t *mat, const uint16_t *ref, int width, int height, int stride,
    uint16_t *pred, int p_col, int p_row, int p_width, int p_height,
    int p_stride, int subsampling_x, int subsampling_y, int bd,
    ConvolveParams *conv_params, const struct scale_factors *sf,
    int use_warp_bd_box, PadBlock *warp_bd_box);

namespace libaom_test {
// warp_filter_test_util.cc: a random model the affine warp filter accepts
void generate_warped_model(svt_av2_test_tool::SVTRandom *rnd, int32_t *mat,
                           int16_t *alpha, int16_t *beta, int16_t *gamma,
                           int16_t *delta, int is_alpha_zero, int is_beta_zero,
                           int is_gamma_zero, int is_delta_zero);
}  // namespace libaom_test

namespace {

// The CWP weights of the second reference of a compound prediction, and the
// equal weights (8)
static const int kWeights[] = {8, 12, 4, 10, 6, 20, -4};
static const int kNumModes = 1 + (int)(sizeof(kWeights) / sizeof(kWeights[0]));

// Steps in 1/1024 pixel (x_step_q4 << SCALE_EXTRA_BITS): from a reference half
// the size of the frame (512) to twice its size (2048)
static const int kSteps[] = {512,
                             584,
                             683,
                             768,
                             853,
                             910,
                             1024,
                             1152,
                             1280,
                             1365,
                             1536,
                             1707,
                             1820,
                             2048};
static const int kNumSteps = (int)(sizeof(kSteps) / sizeof(kSteps[0]));

using ScaledConvolveParam = std::tuple<int, int>; /**< width, height */

class AvmLbdScaledConvolveTest
    : public ::testing::TestWithParam<ScaledConvolveParam> {
  public:
    AvmLbdScaledConvolveTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)) {
    }

    void SetUp() override {
        src8_ = (uint8_t *)svt_aom_memalign(32, kSrcSize);
        src16_ = (uint16_t *)svt_aom_memalign(32, kSrcSize * sizeof(uint16_t));
        dst8_ = (uint8_t *)svt_aom_memalign(32, kDstSize);
        dst16_ = (uint16_t *)svt_aom_memalign(32, kDstSize * sizeof(uint16_t));
        conv8_ = (CONV_BUF_TYPE *)svt_aom_memalign(
            32, kDstSize * sizeof(CONV_BUF_TYPE));
        conv16_ = (CONV_BUF_TYPE *)svt_aom_memalign(
            32, kDstSize * sizeof(CONV_BUF_TYPE));
        ASSERT_NE(src8_, nullptr);
        ASSERT_NE(src16_, nullptr);
        ASSERT_NE(dst8_, nullptr);
        ASSERT_NE(dst16_, nullptr);
        ASSERT_NE(conv8_, nullptr);
        ASSERT_NE(conv16_, nullptr);
    }

    void TearDown() override {
        svt_aom_free(src8_);
        svt_aom_free(src16_);
        svt_aom_free(dst8_);
        svt_aom_free(dst16_);
        svt_aom_free(conv8_);
        svt_aom_free(conv16_);
    }

    void fill(bool extreme) {
        for (int i = 0; i < kSrcSize; ++i) {
            src8_[i] = extreme ? ((rnd_.random() & 1) ? 255 : 0)
                               : (uint8_t)rnd_.random();
            src16_[i] = src8_[i];
        }
    }

    // One prediction of each reference of a single (mode 0) or compound
    // prediction (the CWP weight kWeights[mode - 1] of the second reference)
    void check(InterpFilter filter, int subpel_x, int x_step, int subpel_y,
               int y_step, int mode, bool extreme) {
        const int is_compound = mode > 0;
        const InterpFilterParams *filter_x =
            av2_get_interp_filter_params_with_block_size(filter, width_);
        const InterpFilterParams *filter_y =
            av2_get_interp_filter_params_with_block_size(filter, height_);
        for (int k = 0; k < kDstSize; ++k)
            dst8_[k] = (uint8_t)(dst16_[k] = rnd_.random() & 255);
        for (int ref = 0; ref < 1 + is_compound; ++ref) {
            if (ref == 1) {
                // New samples for the second reference, so that no average,
                // the equal and the weighted averages give different outputs
                fill(extreme);
            }
            ConvolveParams conv16 = get_conv_params_no_round(
                ref, AVM_PLANE_Y, conv16_, kDstStride, is_compound, 8);
            ConvolveParams conv8 = get_conv_params_no_round(
                ref, AVM_PLANE_Y, conv8_, kDstStride, is_compound, 8);
            if (ref == 1) {
                conv16.fwd_offset = conv8.fwd_offset = kWeights[mode - 1];
                conv16.bck_offset = conv8.bck_offset =
                    (1 << CWP_WEIGHT_BITS) - kWeights[mode - 1];
            }
            av2_highbd_convolve_2d_scale_c(src16_ + kOrigin,
                                           kSrcStride,
                                           dst16_,
                                           kDstStride,
                                           width_,
                                           height_,
                                           filter_x,
                                           filter_y,
                                           subpel_x,
                                           x_step,
                                           subpel_y,
                                           y_step,
                                           &conv16,
                                           8);
            svt_av2_convolve_2d_scale_lbd_c(src8_ + kOrigin,
                                            kSrcStride,
                                            dst8_,
                                            kDstStride,
                                            width_,
                                            height_,
                                            filter_x->filter_ptr,
                                            filter_x->taps,
                                            filter_y->filter_ptr,
                                            filter_y->taps,
                                            subpel_x,
                                            x_step,
                                            subpel_y,
                                            y_step,
                                            &conv8);
            for (int r = 0; r < height_; ++r) {
                for (int c = 0; c < width_; ++c) {
                    const int k = r * kDstStride + c;
                    if (is_compound && ref == 0) {
                        ASSERT_EQ(conv16_[k], conv8_[k])
                            << width_ << "x" << height_ << " filter "
                            << (int)filter << " subpel (" << subpel_x << ", "
                            << subpel_y << ") step (" << x_step << ", "
                            << y_step << ") at " << r << "," << c;
                    } else {
                        ASSERT_EQ(dst16_[k], dst8_[k])
                            << width_ << "x" << height_ << " filter "
                            << (int)filter << " subpel (" << subpel_x << ", "
                            << subpel_y << ") step (" << x_step << ", "
                            << y_step << ") mode " << mode << " at " << r << ","
                            << c;
                    }
                }
            }
        }
    }

    // Every filter, every horizontal and vertical subpel phase (with random
    // 1/1024 bits below the phase), every listed step in each direction
    // (paired with a random one in the other direction), and a random mode
    void run(bool extreme) {
        static const InterpFilter kFilters[] = {
            EIGHTTAP_REGULAR, EIGHTTAP_SMOOTH, MULTITAP_SHARP, BILINEAR};
        for (InterpFilter filter : kFilters) {
            for (int phase = 0; phase < SUBPEL_SHIFTS; ++phase) {
                for (int s = 0; s < kNumSteps; ++s) {
                    for (int dir = 0; dir < 2; ++dir) {
                        fill(extreme);
                        const int subpel_x =
                            (phase << SCALE_EXTRA_BITS) |
                            (rnd_.random() & ((1 << SCALE_EXTRA_BITS) - 1));
                        const int subpel_y =
                            ((rnd_.random() % SUBPEL_SHIFTS)
                             << SCALE_EXTRA_BITS) |
                            (rnd_.random() & ((1 << SCALE_EXTRA_BITS) - 1));
                        const int other =
                            512 + rnd_.random() % (2048 - 512 + 1);
                        const int x_step = dir ? other : kSteps[s];
                        const int y_step = dir ? kSteps[s] : other;
                        const int mode = rnd_.random() % kNumModes;
                        check(filter,
                              dir ? subpel_y : subpel_x,
                              x_step,
                              dir ? subpel_x : subpel_y,
                              y_step,
                              mode,
                              extreme);
                        if (HasFatalFailure())
                            return;
                    }
                }
            }
        }
    }

  protected:
    // The block reads up to (size - 1) * 2 + 1 + the filter taps around it
    static const int kMaxSize = 128;
    static const int kBorder = 8;
    static const int kSrcStride = 2 * kMaxSize + 2 * kBorder + 16;
    static const int kSrcSize = kSrcStride * (2 * kMaxSize + 2 * kBorder);
    static const int kOrigin = kBorder * kSrcStride + kBorder;
    static const int kDstStride = kMaxSize + 16;
    static const int kDstSize = kDstStride * kMaxSize;

    SVTRandom rnd_;
    const int width_;
    const int height_;
    uint8_t *src8_ = nullptr;
    uint16_t *src16_ = nullptr;
    uint8_t *dst8_ = nullptr;
    uint16_t *dst16_ = nullptr;
    CONV_BUF_TYPE *conv8_ = nullptr;
    CONV_BUF_TYPE *conv16_ = nullptr;
};

TEST_P(AvmLbdScaledConvolveTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdScaledConvolveTest, ExtremeTest) {
    run(true);
}

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdScaledConvolveTest,
    ::testing::Values(std::make_tuple(4, 4), std::make_tuple(4, 8),
                      std::make_tuple(8, 4), std::make_tuple(8, 8),
                      std::make_tuple(4, 16), std::make_tuple(16, 4),
                      std::make_tuple(2, 4), std::make_tuple(4, 2),
                      std::make_tuple(16, 16), std::make_tuple(8, 32),
                      std::make_tuple(32, 8), std::make_tuple(32, 32),
                      std::make_tuple(16, 64), std::make_tuple(64, 16),
                      std::make_tuple(64, 64), std::make_tuple(128, 128)));

// The scaled warp filter of a reference of another size (4x4 sub-blocks, a
// warp boundary box per 8x8)
using ScaledWarpParam = std::tuple<int, int>; /**< width, height */

class AvmLbdScaledWarpTest : public ::testing::TestWithParam<ScaledWarpParam> {
  public:
    AvmLbdScaledWarpTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)) {
    }

    void run(bool extreme) {
        const int iters = AVMMAX(16, AVMMIN(200, 65536 / (width_ * height_)));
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
            // The scale factors of a reference of 1/2x to 2x the size of the
            // frame (each direction separately), the frame of up to kW x kH
            const int this_w = kW / 2 + rnd_.random() % (kW / 2 + 1);
            const int this_h = kH / 2 + rnd_.random() % (kH / 2 + 1);
            const int other_w = this_w / 2 + rnd_.random() % (3 * this_w / 2);
            const int other_h = this_h / 2 + rnd_.random() % (3 * this_h / 2);
            struct scale_factors sf;
            av2_setup_scale_factors_for_frame(
                &sf, other_w, other_h, this_w, this_h);
            ASSERT_TRUE(av2_is_valid_scale(&sf));
            const int ss_x = (iter >> 4) & 1;
            const int ss_y = (iter >> 5) & 1;
            const int p_col = 4 * (rnd_.random() % (kW / 4));
            const int p_row = 4 * (rnd_.random() % (kH / 4));
            for (int i = 0; i < MAX_WARP_BD_SQ; ++i) {
                PadBlock *const b = &box_[i];
                b->x0 = rnd_.random() % (kW / 2);
                b->x1 = b->x0 + 1 + rnd_.random() % (kW - b->x0);
                b->y0 = rnd_.random() % (kH / 2);
                b->y1 = b->y0 + 1 + rnd_.random() % (kH - b->y0);
            }
            for (int mode = 0; mode < kNumModes; ++mode) {
                const int is_compound = mode > 0;
                for (int k = 0; k < kDstStride * 256; ++k)
                    dst8_[k] = (uint8_t)(dst16_[k] = rnd_.random() & 255);
                for (int ref = 0; ref < 1 + is_compound; ++ref) {
                    ConvolveParams conv16 = get_conv_params_no_round(
                        ref, AVM_PLANE_Y, conv16_, kDstStride, is_compound, 8);
                    ConvolveParams conv8 = get_conv_params_no_round(
                        ref, AVM_PLANE_Y, conv8_, kDstStride, is_compound, 8);
                    if (ref == 1) {
                        fill(extreme);
                        conv16.fwd_offset = conv8.fwd_offset =
                            kWeights[mode - 1];
                        conv16.bck_offset = conv8.bck_offset =
                            (1 << CWP_WEIGHT_BITS) - kWeights[mode - 1];
                    }
                    av2_ext_highbd_warp_affine_scaled_c(mat,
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
                                                        &sf,
                                                        1,
                                                        box_);
                    svt_av2_ext_warp_affine_scaled_lbd_c(mat,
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
                                                         &sf,
                                                         1,
                                                         box_);
                    check(iter, mode, ref, is_compound);
                    if (HasFatalFailure())
                        return;
                }
            }
        }
    }

  protected:
    // A 128x128 reference whose border repeats its edge (the warp filter
    // clamps its reads to the boundary box, inside the reference)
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
    void check(int iter, int mode, int ref, int is_compound) {
        for (int r = 0; r < height_; ++r) {
            for (int c = 0; c < width_; ++c) {
                const int k = r * kDstStride + c;
                if (is_compound && ref == 0) {
                    ASSERT_EQ(conv16_[k], conv8_[k])
                        << width_ << "x" << height_ << " iteration " << iter
                        << " at " << r << "," << c;
                } else {
                    ASSERT_EQ(dst16_[k], dst8_[k])
                        << width_ << "x" << height_ << " iteration " << iter
                        << " mode " << mode << " at " << r << "," << c;
                }
            }
        }
    }

    SVTRandom rnd_;
    const int width_;
    const int height_;
    PadBlock box_[MAX_WARP_BD_SQ];
    uint8_t src8_[kStride * (kH + 2 * kBorder)];
    uint16_t src16_[kStride * (kH + 2 * kBorder)];
    uint8_t dst8_[kDstStride * 256];
    uint16_t dst16_[kDstStride * 256];
    CONV_BUF_TYPE conv8_[kDstStride * 256];
    CONV_BUF_TYPE conv16_[kDstStride * 256];
};

TEST_P(AvmLbdScaledWarpTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdScaledWarpTest, ExtremeTest) {
    run(true);
}

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdScaledWarpTest,
    ::testing::Values(std::make_tuple(4, 4), std::make_tuple(4, 8),
                      std::make_tuple(8, 4), std::make_tuple(8, 8),
                      std::make_tuple(4, 16), std::make_tuple(16, 4),
                      std::make_tuple(16, 16), std::make_tuple(8, 32),
                      std::make_tuple(32, 8), std::make_tuple(32, 32),
                      std::make_tuple(16, 64), std::make_tuple(64, 64),
                      std::make_tuple(128, 128)));

}  // namespace
