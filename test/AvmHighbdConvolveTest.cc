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
 * @file AvmHighbdConvolveTest.cc
 *
 * @brief Unit test for the high bit-depth single-reference convolutions
 * against the C reference:
 * - av2_highbd_convolve_x_sr_neon
 * - av2_highbd_convolve_y_sr_neon
 * - av2_highbd_convolve_2d_sr_neon
 * - avm_highbd_convolve8_horiz_neon
 * - avm_highbd_convolve8_vert_neon
 *
 ******************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <chrono>
#include <vector>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using XSrFunc = void (*)(const uint16_t *src, int src_stride, uint16_t *dst,
                         int dst_stride, int w, int h,
                         const InterpFilterParams *filter_params_x,
                         const int subpel_x_qn, ConvolveParams *conv_params,
                         int bd);
using YSrFunc = void (*)(const uint16_t *src, int src_stride, uint16_t *dst,
                         int dst_stride, int w, int h,
                         const InterpFilterParams *filter_params_y,
                         const int subpel_y_qn, int bd);
using Sr2dFunc = void (*)(const uint16_t *src, int src_stride, uint16_t *dst,
                          int dst_stride, int w, int h,
                          const InterpFilterParams *filter_params_x,
                          const InterpFilterParams *filter_params_y,
                          const int subpel_x_qn, const int subpel_y_qn,
                          ConvolveParams *conv_params, int bd);
using Convolve8Func = void (*)(const uint16_t *src, ptrdiff_t src_stride,
                               uint16_t *dst, ptrdiff_t dst_stride,
                               const int16_t *filter_x, int x_step_q4,
                               const int16_t *filter_y, int y_step_q4, int w,
                               int h, int bd);

template <typename F>
struct ConvolveParam {
    F tst_func;
    SvtCpuFlags required;
};

// Luma block sizes, 4:2:0 chroma sizes and a few other sizes (widths with a
// 4-wide tail, and widths that are not a multiple of 4, which go to C), as
// {w, h}.
static const int kBlockSizes[][2] = {
    {4, 4},     {4, 8},    {8, 4},    {8, 8},     {8, 16},    {16, 8},
    {16, 16},   {16, 32},  {32, 16},  {32, 32},   {32, 64},   {64, 32},
    {64, 64},   {64, 128}, {128, 64}, {128, 128}, {128, 256}, {256, 128},
    {256, 256}, {4, 16},   {16, 4},   {8, 32},    {32, 8},    {16, 64},
    {64, 16},   {4, 32},   {32, 4},   {8, 64},    {64, 8},    {2, 2},
    {2, 4},     {4, 2},    {2, 8},    {8, 2},     {2, 16},    {16, 2},
    {12, 12},   {20, 12},  {12, 20},  {20, 20},   {6, 6},     {24, 24},
    {40, 40},   {72, 72},  {136, 136}};

static const int kBitDepths[] = {8, 10, 12};

// 8-tap tables (including the 4-tap kernels used for narrow blocks), then
// 12-tap and 2-tap tables, which the SIMD versions hand to C.
static const InterpFilterParams *const kSrFilters[] = {
    &av2_interp_filter_params_list[EIGHTTAP_REGULAR],
    &av2_interp_filter_params_list[EIGHTTAP_SMOOTH],
    &av2_interp_filter_params_list[MULTITAP_SHARP],
    &av2_interp_filter_params_list[BILINEAR],
    &av2_interp_4tap[EIGHTTAP_REGULAR],
    &av2_interp_4tap[EIGHTTAP_SMOOTH],
    &av2_interp_filter_params_list[MULTITAP_SHARP2],
    &av2_intrabc_filter_params};
static const int kNumSrFilters =
    (int)(sizeof(kSrFilters) / sizeof(kSrFilters[0]));

// 256-byte aligned kernel tables, as passed to avm_highbd_convolve8_*().
static const InterpKernel *const kConvolve8Tables[] = {
    av2_sub_pel_filters_8,
    av2_sub_pel_filters_8smooth,
    av2_sub_pel_filters_8sharp,
    av2_bilinear_filters,
    av2_sub_pel_filters_4,
    av2_sub_pel_filters_4smooth};
static const int kNumConvolve8Tables =
    (int)(sizeof(kConvolve8Tables) / sizeof(kConvolve8Tables[0]));

enum InputMode { kRandomInput, kExtremeInput, kMaxInput, kNumInputModes };

// Room for the largest block, the filter tails, the 2D intermediate rows of
// avm_highbd_convolve8_horiz() and a random block offset.
static const int kMaxSize = MAX_SB_SIZE;
static const int kBorder = 16;
static const int kSrcStride = kMaxSize + 2 * kBorder + 8;
static const int kSrcRows = kMaxSize + 2 * kBorder + 16;
static const int kDstStride = kMaxSize + 8;
static const int kDstRows = kMaxSize + 8;
static const uint16_t kDstFill = 0xa5a5;

class AvmHighbdConvolveTestBase {
  protected:
    AvmHighbdConvolveTestBase()
        : rnd_(0, 0x7fffffff, 1234),
          src_(kSrcStride * kSrcRows),
          dst_ref_(kDstStride * kDstRows),
          dst_tst_(kDstStride * kDstRows) {
    }

    bool cpu_supports(SvtCpuFlags required) {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        return (caps & required) == required;
    }

    void fill_src(int bd, InputMode mode) {
        const int max = (1 << bd) - 1;
        for (size_t i = 0; i < src_.size(); ++i) {
            switch (mode) {
            case kRandomInput: src_[i] = rnd_.random() & max; break;
            case kExtremeInput: src_[i] = (rnd_.random() & 1) ? max : 0; break;
            default: src_[i] = max; break;
            }
        }
    }

    // Block origin at a random offset inside the border.
    const uint16_t *src_block() {
        const int x = kBorder + (rnd_.random() & 7);
        const int y = kBorder + (rnd_.random() & 7);
        return src_.data() + y * kSrcStride + x;
    }

    void reset_dst() {
        std::fill(dst_ref_.begin(), dst_ref_.end(), kDstFill);
        std::fill(dst_tst_.begin(), dst_tst_.end(), kDstFill);
    }

    // Compares the whole destination buffers, so writes outside the block
    // are caught too.
    ::testing::AssertionResult dst_match() {
        for (int i = 0; i < kDstStride * kDstRows; ++i) {
            if (dst_ref_[i] != dst_tst_[i]) {
                return ::testing::AssertionFailure()
                       << "mismatch at (" << i % kDstStride << ", "
                       << i / kDstStride << "): ref " << dst_ref_[i] << " tst "
                       << dst_tst_[i];
            }
        }
        return ::testing::AssertionSuccess();
    }

    SVTRandom rnd_;
    std::vector<uint16_t> src_;
    std::vector<uint16_t> dst_ref_;
    std::vector<uint16_t> dst_tst_;
};

static double elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - start)
        .count();
}

static const int kSpeedSizes[][2] = {
    {4, 4}, {8, 8}, {16, 16}, {32, 32}, {64, 64}, {128, 128}};

static int speed_iterations(int w, int h) {
    return (1 << 24) / (w * h);
}

static void print_speed(const char *name, int w, int h, const char *filter,
                        double ref_ms, double tst_ms) {
    printf("%-22s %3dx%-3d %-7s C %8.2f ms  SIMD %8.2f ms  x%.2f\n",
           name,
           w,
           h,
           filter,
           ref_ms,
           tst_ms,
           ref_ms / tst_ms);
}

// Kernels timed by the speed tests: regular (6 taps used) and sharp (8 taps)
// at the half-pel phase.
static const InterpFilterParams *const kSpeedFilters[] = {
    &av2_interp_filter_params_list[EIGHTTAP_REGULAR],
    &av2_interp_filter_params_list[MULTITAP_SHARP]};
static const char *const kSpeedFilterNames[] = {"regular", "sharp"};

class AvmHighbdConvolveXSrTest
    : public AvmHighbdConvolveTestBase,
      public ::testing::TestWithParam<ConvolveParam<XSrFunc>> {
  protected:
    void SetUp() override {
        if (!cpu_supports(GetParam().required)) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

    void run_check(int bd, int is_compound, InputMode mode) {
        ConvolveParams conv =
            get_conv_params_no_round(0, 0, NULL, 0, is_compound, bd);
        const XSrFunc tst = GetParam().tst_func;
        fill_src(bd, mode);
        for (const auto &bs : kBlockSizes) {
            const int w = bs[0];
            const int h = bs[1];
            for (int f = 0; f < kNumSrFilters; ++f) {
                for (int sub = 0; sub < SUBPEL_SHIFTS; ++sub) {
                    const uint16_t *src = src_block();
                    reset_dst();
                    av2_highbd_convolve_x_sr_c(src,
                                               kSrcStride,
                                               dst_ref_.data(),
                                               kDstStride,
                                               w,
                                               h,
                                               kSrFilters[f],
                                               sub,
                                               &conv,
                                               bd);
                    tst(src,
                        kSrcStride,
                        dst_tst_.data(),
                        kDstStride,
                        w,
                        h,
                        kSrFilters[f],
                        sub,
                        &conv,
                        bd);
                    ASSERT_TRUE(dst_match())
                        << "bd " << bd << " compound " << is_compound
                        << " mode " << mode << " " << w << "x" << h
                        << " filter " << f << " subpel " << sub;
                }
            }
        }
    }
};

TEST_P(AvmHighbdConvolveXSrTest, MatchesC) {
    for (int bd : kBitDepths) {
        for (int mode = 0; mode < kNumInputModes; ++mode) {
            run_check(bd, 0, (InputMode)mode);
        }
        run_check(bd, 1, kRandomInput);
    }
}

TEST_P(AvmHighbdConvolveXSrTest, DISABLED_Speed) {
    const int bd = 10;
    ConvolveParams conv = get_conv_params_no_round(0, 0, NULL, 0, 0, bd);
    fill_src(bd, kRandomInput);
    const uint16_t *src = src_.data() + kBorder * kSrcStride + kBorder;
    for (int f = 0; f < 2; ++f) {
        for (const auto &bs : kSpeedSizes) {
            const int w = bs[0], h = bs[1], n = speed_iterations(w, h);
            auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                av2_highbd_convolve_x_sr_c(src,
                                           kSrcStride,
                                           dst_ref_.data(),
                                           kDstStride,
                                           w,
                                           h,
                                           kSpeedFilters[f],
                                           8,
                                           &conv,
                                           bd);
            const double ref_ms = elapsed_ms(t0);
            t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                GetParam().tst_func(src,
                                    kSrcStride,
                                    dst_tst_.data(),
                                    kDstStride,
                                    w,
                                    h,
                                    kSpeedFilters[f],
                                    8,
                                    &conv,
                                    bd);
            print_speed("convolve_x_sr",
                        w,
                        h,
                        kSpeedFilterNames[f],
                        ref_ms,
                        elapsed_ms(t0));
            ASSERT_TRUE(dst_match());
        }
    }
}

class AvmHighbdConvolveYSrTest
    : public AvmHighbdConvolveTestBase,
      public ::testing::TestWithParam<ConvolveParam<YSrFunc>> {
  protected:
    void SetUp() override {
        if (!cpu_supports(GetParam().required)) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

    void run_check(int bd, InputMode mode) {
        const YSrFunc tst = GetParam().tst_func;
        fill_src(bd, mode);
        for (const auto &bs : kBlockSizes) {
            const int w = bs[0];
            const int h = bs[1];
            for (int f = 0; f < kNumSrFilters; ++f) {
                for (int sub = 0; sub < SUBPEL_SHIFTS; ++sub) {
                    const uint16_t *src = src_block();
                    reset_dst();
                    av2_highbd_convolve_y_sr_c(src,
                                               kSrcStride,
                                               dst_ref_.data(),
                                               kDstStride,
                                               w,
                                               h,
                                               kSrFilters[f],
                                               sub,
                                               bd);
                    tst(src,
                        kSrcStride,
                        dst_tst_.data(),
                        kDstStride,
                        w,
                        h,
                        kSrFilters[f],
                        sub,
                        bd);
                    ASSERT_TRUE(dst_match())
                        << "bd " << bd << " mode " << mode << " " << w << "x"
                        << h << " filter " << f << " subpel " << sub;
                }
            }
        }
    }
};

TEST_P(AvmHighbdConvolveYSrTest, MatchesC) {
    for (int bd : kBitDepths) {
        for (int mode = 0; mode < kNumInputModes; ++mode) {
            run_check(bd, (InputMode)mode);
        }
    }
}

TEST_P(AvmHighbdConvolveYSrTest, DISABLED_Speed) {
    const int bd = 10;
    fill_src(bd, kRandomInput);
    const uint16_t *src = src_.data() + kBorder * kSrcStride + kBorder;
    for (int f = 0; f < 2; ++f) {
        for (const auto &bs : kSpeedSizes) {
            const int w = bs[0], h = bs[1], n = speed_iterations(w, h);
            auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                av2_highbd_convolve_y_sr_c(src,
                                           kSrcStride,
                                           dst_ref_.data(),
                                           kDstStride,
                                           w,
                                           h,
                                           kSpeedFilters[f],
                                           8,
                                           bd);
            const double ref_ms = elapsed_ms(t0);
            t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                GetParam().tst_func(src,
                                    kSrcStride,
                                    dst_tst_.data(),
                                    kDstStride,
                                    w,
                                    h,
                                    kSpeedFilters[f],
                                    8,
                                    bd);
            print_speed("convolve_y_sr",
                        w,
                        h,
                        kSpeedFilterNames[f],
                        ref_ms,
                        elapsed_ms(t0));
            ASSERT_TRUE(dst_match());
        }
    }
}

class AvmHighbdConvolve2dSrTest
    : public AvmHighbdConvolveTestBase,
      public ::testing::TestWithParam<ConvolveParam<Sr2dFunc>> {
  protected:
    void SetUp() override {
        if (!cpu_supports(GetParam().required)) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

    void run_check(int bd, int is_compound, InputMode mode) {
        ConvolveParams conv =
            get_conv_params_no_round(0, 0, NULL, 0, is_compound, bd);
        const Sr2dFunc tst = GetParam().tst_func;
        fill_src(bd, mode);
        for (const auto &bs : kBlockSizes) {
            const int w = bs[0];
            const int h = bs[1];
            for (int fx = 0; fx < kNumSrFilters; ++fx) {
                for (int sub_x = 0; sub_x < SUBPEL_SHIFTS; ++sub_x) {
                    // Every vertical table and phase is paired with every
                    // horizontal one over the block sizes.
                    const int fy = (fx + sub_x + w + h) % kNumSrFilters;
                    const int sub_y = rnd_.random() % SUBPEL_SHIFTS;
                    // The C version's intermediate buffer only fits
                    // h + 7 rows.
                    if ((kSrFilters[fy]->taps > SUBPEL_TAPS) &&
                        (h + kSrFilters[fy]->taps - 1 >
                         MAX_SB_SIZE + SUBPEL_TAPS - 1))
                        continue;
                    const uint16_t *src = src_block();
                    reset_dst();
                    av2_highbd_convolve_2d_sr_c(src,
                                                kSrcStride,
                                                dst_ref_.data(),
                                                kDstStride,
                                                w,
                                                h,
                                                kSrFilters[fx],
                                                kSrFilters[fy],
                                                sub_x,
                                                sub_y,
                                                &conv,
                                                bd);
                    tst(src,
                        kSrcStride,
                        dst_tst_.data(),
                        kDstStride,
                        w,
                        h,
                        kSrFilters[fx],
                        kSrFilters[fy],
                        sub_x,
                        sub_y,
                        &conv,
                        bd);
                    ASSERT_TRUE(dst_match())
                        << "bd " << bd << " compound " << is_compound
                        << " mode " << mode << " " << w << "x" << h
                        << " filter " << fx << "/" << fy << " subpel " << sub_x
                        << "/" << sub_y;
                }
            }
        }
    }
};

TEST_P(AvmHighbdConvolve2dSrTest, MatchesC) {
    for (int bd : kBitDepths) {
        for (int mode = 0; mode < kNumInputModes; ++mode) {
            run_check(bd, 0, (InputMode)mode);
        }
        run_check(bd, 1, kRandomInput);
    }
}

TEST_P(AvmHighbdConvolve2dSrTest, DISABLED_Speed) {
    const int bd = 10;
    ConvolveParams conv = get_conv_params_no_round(0, 0, NULL, 0, 0, bd);
    fill_src(bd, kRandomInput);
    const uint16_t *src = src_.data() + kBorder * kSrcStride + kBorder;
    for (int f = 0; f < 2; ++f) {
        for (const auto &bs : kSpeedSizes) {
            const int w = bs[0], h = bs[1], n = speed_iterations(w, h);
            auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                av2_highbd_convolve_2d_sr_c(src,
                                            kSrcStride,
                                            dst_ref_.data(),
                                            kDstStride,
                                            w,
                                            h,
                                            kSpeedFilters[f],
                                            kSpeedFilters[f],
                                            8,
                                            8,
                                            &conv,
                                            bd);
            const double ref_ms = elapsed_ms(t0);
            t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                GetParam().tst_func(src,
                                    kSrcStride,
                                    dst_tst_.data(),
                                    kDstStride,
                                    w,
                                    h,
                                    kSpeedFilters[f],
                                    kSpeedFilters[f],
                                    8,
                                    8,
                                    &conv,
                                    bd);
            print_speed("convolve_2d_sr",
                        w,
                        h,
                        kSpeedFilterNames[f],
                        ref_ms,
                        elapsed_ms(t0));
            ASSERT_TRUE(dst_match());
        }
    }
}

// Shared by the horizontal and vertical tests: is_vert selects which of the
// filter arguments carries the kernel.
class AvmHighbdConvolve8Test
    : public AvmHighbdConvolveTestBase,
      public ::testing::TestWithParam<
          std::tuple<int, ConvolveParam<Convolve8Func>>> {
  protected:
    void SetUp() override {
        if (!cpu_supports(std::get<1>(GetParam()).required)) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        is_vert_ = std::get<0>(GetParam());
        ref_func_ = is_vert_ ? avm_highbd_convolve8_vert_c
                             : avm_highbd_convolve8_horiz_c;
        tst_func_ = std::get<1>(GetParam()).tst_func;
    }

    void run_one(const uint16_t *src, const int16_t *kernel, int step, int w,
                 int h, int bd) {
        const int16_t *fx = is_vert_ ? NULL : kernel;
        const int16_t *fy = is_vert_ ? kernel : NULL;
        const int sx = is_vert_ ? -1 : step;
        const int sy = is_vert_ ? step : -1;
        reset_dst();
        ref_func_(src,
                  kSrcStride,
                  dst_ref_.data(),
                  kDstStride,
                  fx,
                  sx,
                  fy,
                  sy,
                  w,
                  h,
                  bd);
        tst_func_(src,
                  kSrcStride,
                  dst_tst_.data(),
                  kDstStride,
                  fx,
                  sx,
                  fy,
                  sy,
                  w,
                  h,
                  bd);
    }

    void run_check(int bd, InputMode mode) {
        fill_src(bd, mode);
        for (const auto &bs : kBlockSizes) {
            const int w = bs[0];
            // Block height, and the height of the first pass of a 2D
            // upsampled prediction.
            for (int h : {bs[1], bs[1] + SUBPEL_TAPS - 1}) {
                if (h > kDstRows)
                    continue;
                for (int t = 0; t < kNumConvolve8Tables; ++t) {
                    for (int sub = 0; sub < SUBPEL_SHIFTS; ++sub) {
                        run_one(src_block(),
                                kConvolve8Tables[t][sub],
                                16,
                                w,
                                h,
                                bd);
                        ASSERT_TRUE(dst_match())
                            << "bd " << bd << " mode " << mode << " " << w
                            << "x" << h << " table " << t << " subpel " << sub;
                    }
                }
            }
        }
        // Scaled steps go to C.
        for (int step : {24, 32}) {
            for (int w : {4, 8, 16, 32}) {
                run_one(src_block(), kConvolve8Tables[0][5], step, w, 16, bd);
                ASSERT_TRUE(dst_match()) << "step " << step << " w " << w;
            }
        }
    }

    int is_vert_;
    Convolve8Func ref_func_;
    Convolve8Func tst_func_;
};

TEST_P(AvmHighbdConvolve8Test, MatchesC) {
    for (int bd : kBitDepths) {
        for (int mode = 0; mode < kNumInputModes; ++mode) {
            run_check(bd, (InputMode)mode);
        }
    }
}

TEST_P(AvmHighbdConvolve8Test, DISABLED_Speed) {
    const int bd = 10;
    fill_src(bd, kRandomInput);
    const uint16_t *src = src_.data() + kBorder * kSrcStride + kBorder;
    // Regular (6 taps used) and 4-tap kernels at the half-pel phase, as used
    // by the subpel search.
    const InterpKernel *const tables[] = {av2_sub_pel_filters_8,
                                          av2_sub_pel_filters_4};
    const char *const names[] = {"regular", "4tap"};
    for (int f = 0; f < 2; ++f) {
        const int16_t *kernel = tables[f][8];
        const int16_t *fx = is_vert_ ? NULL : kernel;
        const int16_t *fy = is_vert_ ? kernel : NULL;
        const int sx = is_vert_ ? -1 : 16;
        const int sy = is_vert_ ? 16 : -1;
        for (const auto &bs : kSpeedSizes) {
            const int w = bs[0], h = bs[1], n = speed_iterations(w, h);
            auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                ref_func_(src,
                          kSrcStride,
                          dst_ref_.data(),
                          kDstStride,
                          fx,
                          sx,
                          fy,
                          sy,
                          w,
                          h,
                          bd);
            const double ref_ms = elapsed_ms(t0);
            t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i)
                tst_func_(src,
                          kSrcStride,
                          dst_tst_.data(),
                          kDstStride,
                          fx,
                          sx,
                          fy,
                          sy,
                          w,
                          h,
                          bd);
            print_speed(is_vert_ ? "convolve8_vert" : "convolve8_horiz",
                        w,
                        h,
                        names[f],
                        ref_ms,
                        elapsed_ms(t0));
            ASSERT_TRUE(dst_match());
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdConvolveXSrTest);
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdConvolveYSrTest);
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdConvolve2dSrTest);
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdConvolve8Test);

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmHighbdConvolveXSrTest,
                         ::testing::Values(ConvolveParam<XSrFunc>{
                             av2_highbd_convolve_x_sr_neon,
                             SVT_CPU_FLAGS_NEON}));
INSTANTIATE_TEST_SUITE_P(NEON, AvmHighbdConvolveYSrTest,
                         ::testing::Values(ConvolveParam<YSrFunc>{
                             av2_highbd_convolve_y_sr_neon,
                             SVT_CPU_FLAGS_NEON}));
INSTANTIATE_TEST_SUITE_P(NEON, AvmHighbdConvolve2dSrTest,
                         ::testing::Values(ConvolveParam<Sr2dFunc>{
                             av2_highbd_convolve_2d_sr_neon,
                             SVT_CPU_FLAGS_NEON}));
INSTANTIATE_TEST_SUITE_P(
    NEON, AvmHighbdConvolve8Test,
    ::testing::Values(std::make_tuple(0,
                                      ConvolveParam<Convolve8Func>{
                                          avm_highbd_convolve8_horiz_neon,
                                          SVT_CPU_FLAGS_NEON}),
                      std::make_tuple(1, ConvolveParam<Convolve8Func>{
                                             avm_highbd_convolve8_vert_neon,
                                             SVT_CPU_FLAGS_NEON})));
#endif  // ARCH_AARCH64

}  // namespace
