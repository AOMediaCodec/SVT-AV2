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
 * @file ResizeResampleTest.cc
 *
 * @brief Unit test for the resamplers of resized frames (reference picture
 * resampling):
 * - svt_av2_derive_scale_factor: the rational factors of the AVM CTC sizes
 * - svt_av2_resample_plane_2d_8b_lanczos against
 *   svt_av2_resample_plane_2d_lanczos at bd = 8 (AVM's encoder downscales
 *   8-bit content with the 16-bit function)
 * - svt_av2_convolve8_scaled_8bit against avm_highbd_convolve8_c at bd = 8
 *   (the resampling of the 8-bit search references)
 *
 * Test strategy:
 * The 8-bit functions must give exactly the samples of the 16-bit ones on the
 * same 8-bit samples: every resize denominator of the CTC (8/9 to 1/2) and
 * the 2x upscale, luma and co-sited chroma, odd sizes, random and extreme
 * (0 / 255) samples. The Lanczos code itself is checked against AVM v1.0.0
 * outside the repository.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "gtest/gtest.h"
#include "lanczos_resample.h"
#include "resize.h"
#include "av2/common/filter.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;

extern "C" void avm_highbd_convolve8_c(const uint16_t *src,
                                       ptrdiff_t src_stride, uint16_t *dst,
                                       ptrdiff_t dst_stride,
                                       const InterpKernel *filter, int x0_q4,
                                       int x_step_q4, int y0_q4, int y_step_q4,
                                       int w, int h, int bd);

namespace {

// The coded size of a resized frame (av2_calculate_scaled_size())
int scaled_size(int dim, int denom) {
    const int min_dim = dim < 16 ? dim : 16;
    const int scaled = (dim * 8 + denom / 2) / denom;
    return scaled > min_dim ? scaled : min_dim;
}

TEST(ResizeResampleTest, DeriveScaleFactor) {
    int p = 0, q = 0;
    svt_av2_derive_scale_factor(320, 640, &p, &q);
    EXPECT_EQ(p * 2, q);
    svt_av2_derive_scale_factor(427, 640, &p, &q);  // 640 at 8/12
    EXPECT_EQ(p, 2);
    EXPECT_EQ(q, 3);
    svt_av2_derive_scale_factor(1280, 640, &p, &q);
    EXPECT_EQ(p, 2 * q);
    // Every CTC denominator from the CTC widths: a factor with terms up to 16
    // close to the size ratio
    const int widths[] = {270, 480, 640, 1280, 1920};
    for (int w : widths) {
        for (int denom = 9; denom <= 16; denom++) {
            const int ws = scaled_size(w, denom);
            svt_av2_derive_scale_factor(ws, w, &p, &q);
            ASSERT_GT(p, 0) << w << " " << denom;
            ASSERT_GT(q, 0) << w << " " << denom;
            ASSERT_LE(p, 16);
            ASSERT_LE(q, 16);
            EXPECT_LE(abs(p * w - q * ws) * 32, q * w) << w << " " << denom;
        }
    }
}

class LanczosResampleTest : public ::testing::Test {
  protected:
    void run(int width, int height, bool chroma, bool extreme, SVTRandom &rnd) {
        for (int denom = 9; denom <= 17; denom++) {
            // denom 17: the 2x upscale of a reference of half the size
            const int w2 = denom == 17 ? width * 2 : scaled_size(width, denom);
            const int h2 =
                denom == 17 ? height * 2 : scaled_size(height, denom);
            int num = -1, den = -1;
            svt_av2_derive_scale_factor(w2, width, &num, &den);
            ASSERT_GT(num, 0);
            const int in_stride = width + 5, out_stride = w2 + 3;
            std::vector<uint8_t> src8((size_t)in_stride * height),
                out8((size_t)out_stride * h2, 0xAA);
            std::vector<uint16_t> src16((size_t)in_stride * height),
                out16((size_t)out_stride * h2, 0xAAAA);
            for (size_t i = 0; i < src8.size(); i++) {
                src8[i] = (uint8_t)(extreme ? (rnd.random() & 1) * 255
                                            : rnd.random() & 255);
                src16[i] = src8[i];
            }
            const int sub = chroma ? 1 : 0;
            ASSERT_TRUE(svt_av2_resample_plane_2d_8b_lanczos(src8.data(),
                                                             height,
                                                             width,
                                                             in_stride,
                                                             out8.data(),
                                                             h2,
                                                             w2,
                                                             out_stride,
                                                             sub,
                                                             sub,
                                                             8,
                                                             den,
                                                             num,
                                                             5,
                                                             5));
            ASSERT_TRUE(svt_av2_resample_plane_2d_lanczos(src16.data(),
                                                          height,
                                                          width,
                                                          in_stride,
                                                          out16.data(),
                                                          h2,
                                                          w2,
                                                          out_stride,
                                                          sub,
                                                          sub,
                                                          8,
                                                          den,
                                                          num,
                                                          5,
                                                          5));
            for (int r = 0; r < h2; r++) {
                for (int c = 0; c < w2; c++) {
                    ASSERT_EQ(out8[(size_t)r * out_stride + c],
                              out16[(size_t)r * out_stride + c])
                        << width << "x" << height << " -> " << w2 << "x" << h2
                        << " at " << c << "," << r;
                }
            }
        }
    }
};

TEST_F(LanczosResampleTest, Match8bitAnd16bit) {
    SVTRandom rnd(0, (1 << 16) - 1);
    const int sizes[][2] = {
        {64, 36}, {240, 135}, {320, 180}, {135, 240}, {33, 35}, {640, 360}};
    for (const auto &s : sizes) {
        run(s[0], s[1], false, false, rnd);
        run(s[0], s[1], true, false, rnd);
        run(s[0], s[1], true, true, rnd);
    }
}

TEST(ResizeResampleTest, Convolve8Scaled8bitMatchHbd) {
    SVTRandom rnd(0, (1 << 16) - 1);
    const int border = 32, w_pic = 96, h_pic = 96, stride = w_pic + 2 * border;
    std::vector<uint8_t> src8((size_t)stride * (h_pic + 2 * border));
    std::vector<uint16_t> src16(src8.size());
    const InterpKernel *kernels[] = {av2_bilinear_filters,
                                     av2_sub_pel_filters_8smooth};
    for (int extreme = 0; extreme < 2; extreme++) {
        for (size_t i = 0; i < src8.size(); i++) {
            src8[i] = (uint8_t)(extreme ? (rnd.random() & 1) * 255
                                        : rnd.random() & 255);
            src16[i] = src8[i];
        }
        const size_t origin = (size_t)border * stride + border;
        for (const InterpKernel *kernel : kernels) {
            // Steps from the 2x upscale (8) to the 1/2 downscale (32), the
            // block sizes of luma and 4:2:0 chroma
            for (int step = 8; step <= 32; step++) {
                for (int bs = 8; bs <= 16; bs += 8) {
                    for (int phase = 0; phase < 16; phase++) {
                        uint8_t dst8[16 * 16];
                        uint16_t dst16[16 * 16];
                        const int x0 = phase, y0 = (phase * 7) & 15;
                        svt_av2_convolve8_scaled_8bit(src8.data() + origin,
                                                      stride,
                                                      dst8,
                                                      16,
                                                      kernel,
                                                      x0,
                                                      step,
                                                      y0,
                                                      step,
                                                      bs,
                                                      bs);
                        avm_highbd_convolve8_c(src16.data() + origin,
                                               stride,
                                               dst16,
                                               16,
                                               kernel,
                                               x0,
                                               step,
                                               y0,
                                               step,
                                               bs,
                                               bs,
                                               8);
                        for (int r = 0; r < bs; r++) {
                            for (int c = 0; c < bs; c++) {
                                ASSERT_EQ(dst8[r * 16 + c], dst16[r * 16 + c])
                                    << "step " << step << " size " << bs
                                    << " phase " << phase;
                            }
                        }
                    }
                }
            }
        }
    }
}

}  // namespace
