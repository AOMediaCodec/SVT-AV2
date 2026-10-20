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
 * @file AvmWienerNonsepTest.cc
 *
 * @brief Unit test for the non-separable Wiener loop restoration kernels
 * against the C reference:
 * - av2_convolve_symmetric_highbd_neon
 * - av2_convolve_symmetric_blk8x8_highbd_neon
 * - av2_convolve_symmetric_dual_highbd_neon
 * - av2_accumulate_wienerns_correlation_neon
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/restoration.h"
#include "random.h"
#include "svt_time.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using ConvSymFunc = void (*)(const uint16_t *dgd, int stride,
                             const NonsepFilterConfig *filter_config,
                             const int16_t *filter, uint16_t *dst,
                             int dst_stride, int bit_depth, int block_row_begin,
                             int block_row_end, int block_col_begin,
                             int block_col_end);
using ConvSymDualFunc = void (*)(const uint16_t *dgd, int dgd_stride,
                                 const uint16_t *dgd_dual, int dgd_dual_stride,
                                 const NonsepFilterConfig *filter_config,
                                 const int16_t *filter, uint16_t *dst,
                                 int dst_stride, int bit_depth,
                                 int block_row_begin, int block_row_end,
                                 int block_col_begin, int block_col_end);
using AccumCorrFunc = void (*)(double *A_base, double *b_base,
                               const int16_t *buf, int16_t y, int num_feat);

static const int kBitDepths[] = {8, 10, 12};

// Largest tap offset of any shape below is 4; the border covers it.
constexpr int kBorder = 8;
constexpr int kMaxW = 72;
constexpr int kMaxH = 24;
constexpr int kMaxStride = kMaxW + 2 * kBorder + 48;
constexpr int kBufSize = (kMaxH + 2 * kBorder) * kMaxStride;
constexpr int kFilterLen = 32;

// Every offset (r, c) of a 7x7 window that precedes (0, 0) in raster order,
// paired with its mirror: the largest symmetric shape (24 pairs) the kernels
// accept, followed by the center tap. Buffer positions are 0..24.
struct SynthConfigs {
    int sym7x7[49][3];
    // 24 one-sided taps (top half of the 7x7 window) and the center tap.
    int asym24[25][3];
    SynthConfigs() {
        int n = 0;
        for (int r = -3; r <= 3; ++r) {
            for (int c = -3; c <= 3; ++c) {
                if (r > 0 || (r == 0 && c >= 0))
                    continue;
                sym7x7[2 * n][0] = r;
                sym7x7[2 * n][1] = c;
                sym7x7[2 * n][2] = n;
                sym7x7[2 * n + 1][0] = -r;
                sym7x7[2 * n + 1][1] = -c;
                sym7x7[2 * n + 1][2] = n;
                asym24[n][0] = r;
                asym24[n][1] = c;
                asym24[n][2] = 6 + n;
                ++n;
            }
        }
        sym7x7[48][0] = sym7x7[48][1] = 0;
        sym7x7[48][2] = 24;
        asym24[24][0] = asym24[24][1] = 0;
        asym24[24][2] = 31;
    }
};
static const SynthConfigs kSynth;

struct FilterShape {
    const char *name;
    const int (*config)[3];
    int num_pixels;
    const int (*config2)[3];
    int num_pixels2;
};

// Shapes for the single-input kernel. The encoder filters luma with
// luma_large (Wiener) and luma_pc (PC Wiener), both with the center tap.
static const FilterShape kSymShapes[] = {
    {"luma_large", wienerns_simd_large_config_y, 33, nullptr, 0},
    {"luma_large_no_center", wienerns_simd_large_config_y, 32, nullptr, 0},
    {"luma_pc", wienerns_simd_config_y, 25, nullptr, 0},
    {"luma_pc_no_center", wienerns_simd_config_y, 24, nullptr, 0},
    {"uv_only", wienerns_simd_config_uv_from_uvonly, 13, nullptr, 0},
    {"uv_only_no_center", wienerns_simd_config_uv_from_uvonly, 12, nullptr, 0},
    {"uv_from_uv", wienerns_simd_config_uv_from_uv, 13, nullptr, 0},
    {"luma_large_9", wienerns_simd_large_config_y, 9, nullptr, 0},
    {"single_tap", wienerns_simd_config_y, 1, nullptr, 0},
    {"sym7x7_max", kSynth.sym7x7, 49, nullptr, 0},
};

// Shapes for the dual-input kernel. The encoder filters chroma with
// uv_from_uv + uv_from_y, both with the center tap.
static const FilterShape kDualShapes[] = {
    {"uv",
     wienerns_simd_config_uv_from_uv,
     13,
     wienerns_simd_config_uv_from_y,
     13},
    {"uv_no_center2",
     wienerns_simd_config_uv_from_uv,
     13,
     wienerns_simd_config_uv_from_y,
     12},
    {"uv_no_center",
     wienerns_simd_config_uv_from_uv,
     12,
     wienerns_simd_config_uv_from_y,
     13},
    {"uv_no_centers",
     wienerns_simd_config_uv_from_uv,
     12,
     wienerns_simd_config_uv_from_y,
     12},
    {"uv_no_dual", wienerns_simd_config_uv_from_uv, 13, nullptr, 0},
    {"uvonly_uv",
     wienerns_simd_config_uv_from_uvonly,
     13,
     wienerns_simd_config_uv_from_y,
     13},
    {"luma_pc_uv",
     wienerns_simd_config_y,
     25,
     wienerns_simd_config_uv_from_y,
     13},
    {"luma_large_uv",
     wienerns_simd_large_config_y,
     33,
     wienerns_simd_config_uv_from_y,
     13},
    {"sym7x7_asym24", kSynth.sym7x7, 49, kSynth.asym24, 25},
};

struct BlockSize {
    int rows, cols;
};

static const BlockSize kSizes[] = {
    {4, 4},  {8, 8},  {4, 8},  {8, 4},  {1, 1},   {1, 2},   {2, 3},  {3, 5},
    {4, 7},  {7, 4},  {5, 6},  {6, 9},  {4, 11},  {2, 12},  {3, 13}, {4, 15},
    {8, 16}, {1, 17}, {5, 19}, {7, 20}, {4, 24},  {3, 31},  {9, 32}, {2, 33},
    {4, 64}, {3, 65}, {16, 4}, {17, 7}, {24, 72}, {12, 10}, {8, 1},  {6, 3}};

enum PixelMode {
    kPixRandom,
    kPixMax,
    kPixZero,
    kPixMinMax,
    kPixSmooth,
    kPixModes
};
enum CoeffMode {
    kCoeffRealistic,
    kCoeffRandom,
    kCoeffMaxPos,
    kCoeffMaxNeg,
    kCoeffMinMax,
    kCoeffModes
};

class WienerNonsepBase {
  public:
    WienerNonsepBase() : rnd_(0, (1 << 30) - 1) {
    }

  protected:
    int Rand(int lo, int hi) {
        return lo + rnd_.random() % (hi - lo + 1);
    }

    void FillPixels(uint16_t *buf, int stride, int mode, int bd) {
        const int max = (1 << bd) - 1;
        const int rows = kBufSize / stride;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < stride; ++c) {
                int v;
                switch (mode) {
                case kPixRandom: v = Rand(0, max); break;
                case kPixMax: v = max; break;
                case kPixZero: v = 0; break;
                case kPixMinMax: v = Rand(0, 1) ? max : 0; break;
                default:
                    v = ((r * 7 + c * 5) << (bd - 8)) + Rand(-8, 8);
                    v = v < 0 ? 0 : v > max ? max : v;
                    break;
                }
                buf[r * stride + c] = (uint16_t)v;
            }
        }
    }

    // Fills every filter position, also the ones the shape does not use.
    void GenFilter(const FilterShape &s, int mode, int16_t *filter) {
        for (int i = 0; i < kFilterLen; ++i) {
            switch (mode) {
            case kCoeffRealistic: filter[i] = (int16_t)Rand(-24, 39); break;
            case kCoeffRandom: filter[i] = (int16_t)Rand(-2048, 2047); break;
            case kCoeffMaxPos: filter[i] = 2047; break;
            case kCoeffMaxNeg: filter[i] = -2048; break;
            default: filter[i] = Rand(0, 1) ? 2047 : -2048; break;
            }
        }
        if (mode != kCoeffRealistic)
            return;
        // Center taps that make each filter sum to zero, as the encoder
        // derives them.
        if (s.num_pixels % 2) {
            int sum = 0;
            for (int k = 0; k < s.num_pixels - 1; ++k)
                sum += filter[s.config[k][2]];
            filter[s.config[s.num_pixels - 1][2]] = (int16_t)-sum;
        }
        if (s.num_pixels2 % 2) {
            int sum = 0;
            for (int k = 0; k < s.num_pixels2 - 1; ++k)
                sum += filter[s.config2[k][2]];
            filter[s.config2[s.num_pixels2 - 1][2]] = (int16_t)-sum;
        }
    }

    static NonsepFilterConfig MakeConfig(const FilterShape &s, int prec_bits) {
        NonsepFilterConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.prec_bits = prec_bits;
        cfg.num_pixels = s.num_pixels;
        cfg.num_pixels2 = s.num_pixels2;
        cfg.config = s.config;
        cfg.config2 = s.config2;
        cfg.strict_bounds = 0;
        cfg.subtract_center = 0;
        cfg.asymmetric = 0;
        cfg.asymmetric2 = s.num_pixels2 & ~1;
        return cfg;
    }

    SVTRandom rnd_;
};

//////////////////////////////////////////////////////////////////////////////
// av2_convolve_symmetric_highbd / av2_convolve_symmetric_blk8x8_highbd
//////////////////////////////////////////////////////////////////////////////

struct ConvSymParam {
    ConvSymFunc ref_func;
    ConvSymFunc tst_func;
    SvtCpuFlags required;
};

class AvmConvolveSymmetricTest : public ::testing::TestWithParam<ConvSymParam>,
                                 public WienerNonsepBase {
  public:
    AvmConvolveSymmetricTest() : p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        dgd_ = (uint16_t *)malloc(kBufSize * sizeof(*dgd_));
        dst_ref_ = (uint16_t *)malloc(kBufSize * sizeof(*dst_ref_));
        dst_tst_ = (uint16_t *)malloc(kBufSize * sizeof(*dst_tst_));
        ASSERT_NE(dgd_, nullptr);
        ASSERT_NE(dst_ref_, nullptr);
        ASSERT_NE(dst_tst_, nullptr);
    }

    void TearDown() override {
        free(dgd_);
        free(dst_ref_);
        free(dst_tst_);
    }

  protected:
    void RunOne(const FilterShape &s, int bd, int prec_bits, int pix_mode,
                int coeff_mode, const BlockSize &sz) {
        const NonsepFilterConfig cfg = MakeConfig(s, prec_bits);
        int16_t filter[kFilterLen];
        GenFilter(s, coeff_mode, filter);
        // Random block origin inside the buffer and random strides.
        const int row_begin = Rand(0, kMaxH - sz.rows);
        const int col_begin = Rand(0, kMaxW - sz.cols);
        const int dst_stride = Rand(kMaxW, kMaxStride);
        const uint16_t *dgd = dgd_ + kBorder * stride_ + kBorder;
        for (int i = 0; i < kBufSize; ++i)
            dst_ref_[i] = dst_tst_[i] = (uint16_t)Rand(0, 65535);

        p_.ref_func(dgd,
                    stride_,
                    &cfg,
                    filter,
                    dst_ref_,
                    dst_stride,
                    bd,
                    row_begin,
                    row_begin + sz.rows,
                    col_begin,
                    col_begin + sz.cols);
        p_.tst_func(dgd,
                    stride_,
                    &cfg,
                    filter,
                    dst_tst_,
                    dst_stride,
                    bd,
                    row_begin,
                    row_begin + sz.rows,
                    col_begin,
                    col_begin + sz.cols);
        for (int i = 0; i < kBufSize; ++i) {
            if (dst_ref_[i] != dst_tst_[i]) {
                FAIL() << "shape " << s.name << " bd " << bd << " prec "
                       << prec_bits << " pix_mode " << pix_mode
                       << " coeff_mode " << coeff_mode << " block " << sz.rows
                       << "x" << sz.cols << " at (" << row_begin << ", "
                       << col_begin << ") stride " << stride_ << " dst_stride "
                       << dst_stride << ": mismatch at row " << i / dst_stride
                       << " col " << i % dst_stride << " ref " << dst_ref_[i]
                       << " tst " << dst_tst_[i];
            }
        }
    }

    void RunTest() {
        for (const FilterShape &s : kSymShapes) {
            for (int bd : kBitDepths) {
                for (int pix_mode = 0; pix_mode < kPixModes; ++pix_mode) {
                    stride_ = Rand(kMaxW + 2 * kBorder, kMaxStride);
                    FillPixels(dgd_, stride_, pix_mode, bd);
                    for (int coeff_mode = 0; coeff_mode < kCoeffModes;
                         ++coeff_mode) {
                        for (const BlockSize &sz : kSizes) {
                            RunOne(s, bd, 7, pix_mode, coeff_mode, sz);
                            if (HasFatalFailure() || HasFailure())
                                return;
                        }
                    }
                }
                // Other filter precisions.
                for (int prec_bits : {0, 1, 4, 10, 12}) {
                    stride_ = Rand(kMaxW + 2 * kBorder, kMaxStride);
                    FillPixels(dgd_, stride_, kPixRandom, bd);
                    for (const BlockSize &sz : kSizes) {
                        RunOne(
                            s, bd, prec_bits, kPixRandom, kCoeffRealistic, sz);
                        RunOne(s, bd, prec_bits, kPixRandom, kCoeffRandom, sz);
                        if (HasFatalFailure() || HasFailure())
                            return;
                    }
                }
            }
        }
    }

    void RunSpeedTest() {
        const int bd = 10;
        const int w = 64, h = 16;
        stride_ = kMaxStride;
        FillPixels(dgd_, stride_, kPixSmooth, bd);
        memset(dst_ref_, 0, kBufSize * sizeof(*dst_ref_));
        memset(dst_tst_, 0, kBufSize * sizeof(*dst_tst_));
        const uint16_t *dgd = dgd_ + kBorder * stride_ + kBorder;
        const FilterShape *shapes[] = {&kSymShapes[0], &kSymShapes[2]};
        for (const FilterShape *s : shapes) {
            const NonsepFilterConfig cfg = MakeConfig(*s, 7);
            int16_t filter[kFilterLen];
            GenFilter(*s, kCoeffRealistic, filter);
            for (int bs : {4, 8}) {
                const int iters = 20000;
                double time[2];
                for (int f = 0; f < 2; ++f) {
                    const ConvSymFunc func = f ? p_.tst_func : p_.ref_func;
                    uint16_t *dst = f ? dst_tst_ : dst_ref_;
                    uint64_t s0, u0, s1, u1;
                    svt_av2_get_time(&s0, &u0);
                    for (int it = 0; it < iters; ++it) {
                        for (int r = 0; r < h; r += bs) {
                            for (int c = 0; c < w; c += bs) {
                                func(dgd,
                                     stride_,
                                     &cfg,
                                     filter,
                                     dst,
                                     kMaxStride,
                                     bd,
                                     r,
                                     r + bs,
                                     c,
                                     c + bs);
                            }
                        }
                    }
                    svt_av2_get_time(&s1, &u1);
                    time[f] =
                        svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
                }
                EXPECT_EQ(memcmp(dst_ref_, dst_tst_, kBufSize * 2), 0);
                printf("%-12s %dx%d blocks: c %8.2f ms  simd %8.2f ms  x%.2f\n",
                       s->name,
                       bs,
                       bs,
                       time[0],
                       time[1],
                       time[0] / time[1]);
            }
        }
    }

    ConvSymParam p_;
    uint16_t *dgd_ = nullptr;
    uint16_t *dst_ref_ = nullptr;
    uint16_t *dst_tst_ = nullptr;
    int stride_ = kMaxStride;
};
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmConvolveSymmetricTest);

TEST_P(AvmConvolveSymmetricTest, MatchesC) {
    RunTest();
}

TEST_P(AvmConvolveSymmetricTest, DISABLED_Speed) {
    RunSpeedTest();
}

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, AvmConvolveSymmetricTest,
    ::testing::Values(ConvSymParam{av2_convolve_symmetric_highbd_c,
                                   av2_convolve_symmetric_highbd_neon,
                                   SVT_CPU_FLAGS_NEON},
                      ConvSymParam{av2_convolve_symmetric_blk8x8_highbd_c,
                                   av2_convolve_symmetric_blk8x8_highbd_neon,
                                   SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

//////////////////////////////////////////////////////////////////////////////
// av2_convolve_symmetric_dual_highbd
//////////////////////////////////////////////////////////////////////////////

struct ConvSymDualParam {
    ConvSymDualFunc ref_func;
    ConvSymDualFunc tst_func;
    SvtCpuFlags required;
};

class AvmConvolveSymmetricDualTest
    : public ::testing::TestWithParam<ConvSymDualParam>,
      public WienerNonsepBase {
  public:
    AvmConvolveSymmetricDualTest() : p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        dgd_ = (uint16_t *)malloc(kBufSize * sizeof(*dgd_));
        dgd2_ = (uint16_t *)malloc(kBufSize * sizeof(*dgd2_));
        dst_ref_ = (uint16_t *)malloc(kBufSize * sizeof(*dst_ref_));
        dst_tst_ = (uint16_t *)malloc(kBufSize * sizeof(*dst_tst_));
        ASSERT_NE(dgd_, nullptr);
        ASSERT_NE(dgd2_, nullptr);
        ASSERT_NE(dst_ref_, nullptr);
        ASSERT_NE(dst_tst_, nullptr);
    }

    void TearDown() override {
        free(dgd_);
        free(dgd2_);
        free(dst_ref_);
        free(dst_tst_);
    }

  protected:
    void RunOne(const FilterShape &s, int bd, int prec_bits, int pix_mode,
                int coeff_mode, const BlockSize &sz) {
        const NonsepFilterConfig cfg = MakeConfig(s, prec_bits);
        int16_t filter[kFilterLen];
        GenFilter(s, coeff_mode, filter);
        const int row_begin = Rand(0, kMaxH - sz.rows);
        const int col_begin = Rand(0, kMaxW - sz.cols);
        const int dst_stride = Rand(kMaxW, kMaxStride);
        const uint16_t *dgd = dgd_ + kBorder * stride_ + kBorder;
        const uint16_t *dgd2 = dgd2_ + kBorder * stride2_ + kBorder;
        for (int i = 0; i < kBufSize; ++i)
            dst_ref_[i] = dst_tst_[i] = (uint16_t)Rand(0, 65535);

        p_.ref_func(dgd,
                    stride_,
                    dgd2,
                    stride2_,
                    &cfg,
                    filter,
                    dst_ref_,
                    dst_stride,
                    bd,
                    row_begin,
                    row_begin + sz.rows,
                    col_begin,
                    col_begin + sz.cols);
        p_.tst_func(dgd,
                    stride_,
                    dgd2,
                    stride2_,
                    &cfg,
                    filter,
                    dst_tst_,
                    dst_stride,
                    bd,
                    row_begin,
                    row_begin + sz.rows,
                    col_begin,
                    col_begin + sz.cols);
        for (int i = 0; i < kBufSize; ++i) {
            if (dst_ref_[i] != dst_tst_[i]) {
                FAIL() << "shape " << s.name << " bd " << bd << " prec "
                       << prec_bits << " pix_mode " << pix_mode
                       << " coeff_mode " << coeff_mode << " block " << sz.rows
                       << "x" << sz.cols << " at (" << row_begin << ", "
                       << col_begin << ") strides " << stride_ << "/"
                       << stride2_ << " dst_stride " << dst_stride
                       << ": mismatch at row " << i / dst_stride << " col "
                       << i % dst_stride << " ref " << dst_ref_[i] << " tst "
                       << dst_tst_[i];
            }
        }
    }

    void RunTest() {
        for (const FilterShape &s : kDualShapes) {
            for (int bd : kBitDepths) {
                for (int pix_mode = 0; pix_mode < kPixModes; ++pix_mode) {
                    stride_ = Rand(kMaxW + 2 * kBorder, kMaxStride);
                    stride2_ = Rand(kMaxW + 2 * kBorder, kMaxStride);
                    FillPixels(dgd_, stride_, pix_mode, bd);
                    // The second input uses an independent pattern.
                    FillPixels(dgd2_, stride2_, (pix_mode + 2) % kPixModes, bd);
                    for (int coeff_mode = 0; coeff_mode < kCoeffModes;
                         ++coeff_mode) {
                        for (const BlockSize &sz : kSizes) {
                            RunOne(s, bd, 7, pix_mode, coeff_mode, sz);
                            if (HasFatalFailure() || HasFailure())
                                return;
                        }
                    }
                }
                for (int prec_bits : {0, 1, 4, 10, 12}) {
                    stride_ = Rand(kMaxW + 2 * kBorder, kMaxStride);
                    stride2_ = Rand(kMaxW + 2 * kBorder, kMaxStride);
                    FillPixels(dgd_, stride_, kPixRandom, bd);
                    FillPixels(dgd2_, stride2_, kPixRandom, bd);
                    for (const BlockSize &sz : kSizes) {
                        RunOne(
                            s, bd, prec_bits, kPixRandom, kCoeffRealistic, sz);
                        RunOne(s, bd, prec_bits, kPixRandom, kCoeffRandom, sz);
                        if (HasFatalFailure() || HasFailure())
                            return;
                    }
                }
            }
        }
    }

    void RunSpeedTest() {
        const int bd = 10;
        const int w = 64, h = 16;
        stride_ = stride2_ = kMaxStride;
        FillPixels(dgd_, stride_, kPixSmooth, bd);
        FillPixels(dgd2_, stride2_, kPixSmooth, bd);
        memset(dst_ref_, 0, kBufSize * sizeof(*dst_ref_));
        memset(dst_tst_, 0, kBufSize * sizeof(*dst_tst_));
        const uint16_t *dgd = dgd_ + kBorder * stride_ + kBorder;
        const uint16_t *dgd2 = dgd2_ + kBorder * stride2_ + kBorder;
        const FilterShape &s = kDualShapes[0];
        const NonsepFilterConfig cfg = MakeConfig(s, 7);
        int16_t filter[kFilterLen];
        GenFilter(s, kCoeffRealistic, filter);
        const int iters = 20000, bs = 4;
        double time[2];
        for (int f = 0; f < 2; ++f) {
            const ConvSymDualFunc func = f ? p_.tst_func : p_.ref_func;
            uint16_t *dst = f ? dst_tst_ : dst_ref_;
            uint64_t s0, u0, s1, u1;
            svt_av2_get_time(&s0, &u0);
            for (int it = 0; it < iters; ++it) {
                for (int r = 0; r < h; r += bs) {
                    for (int c = 0; c < w; c += bs) {
                        func(dgd,
                             stride_,
                             dgd2,
                             stride2_,
                             &cfg,
                             filter,
                             dst,
                             kMaxStride,
                             bd,
                             r,
                             r + bs,
                             c,
                             c + bs);
                    }
                }
            }
            svt_av2_get_time(&s1, &u1);
            time[f] = svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
        }
        EXPECT_EQ(memcmp(dst_ref_, dst_tst_, kBufSize * 2), 0);
        printf("%-12s %dx%d blocks: c %8.2f ms  simd %8.2f ms  x%.2f\n",
               s.name,
               bs,
               bs,
               time[0],
               time[1],
               time[0] / time[1]);
    }

    ConvSymDualParam p_;
    uint16_t *dgd_ = nullptr;
    uint16_t *dgd2_ = nullptr;
    uint16_t *dst_ref_ = nullptr;
    uint16_t *dst_tst_ = nullptr;
    int stride_ = kMaxStride;
    int stride2_ = kMaxStride;
};
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmConvolveSymmetricDualTest);

TEST_P(AvmConvolveSymmetricDualTest, MatchesC) {
    RunTest();
}

TEST_P(AvmConvolveSymmetricDualTest, DISABLED_Speed) {
    RunSpeedTest();
}

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmConvolveSymmetricDualTest,
                         ::testing::Values(ConvSymDualParam{
                             av2_convolve_symmetric_dual_highbd_c,
                             av2_convolve_symmetric_dual_highbd_neon,
                             SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

//////////////////////////////////////////////////////////////////////////////
// av2_accumulate_wienerns_correlation
//////////////////////////////////////////////////////////////////////////////

struct AccumCorrParam {
    AccumCorrFunc ref_func;
    AccumCorrFunc tst_func;
    SvtCpuFlags required;
};

class AvmAccumulateWienernsCorrelationTest
    : public ::testing::TestWithParam<AccumCorrParam>,
      public WienerNonsepBase {
  public:
    AvmAccumulateWienernsCorrelationTest() : p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    enum { kBufRandom, kBufSmall, kBufMax, kBufMin, kBufMinMax, kBufModes };

    int16_t RandSample(int mode) {
        switch (mode) {
        case kBufRandom: return (int16_t)Rand(-32768, 32767);
        case kBufSmall: return (int16_t)Rand(-8190, 8190);
        case kBufMax: return 32767;
        case kBufMin: return -32768;
        default: return Rand(0, 1) ? 32767 : -32768;
        }
    }

    double RandDouble() {
        // Mix of integer and fractional values of various magnitudes.
        const double v = (double)Rand(-(1 << 29), 1 << 29);
        switch (Rand(0, 2)) {
        case 0: return v;
        case 1: return v * 1048576.0 + (double)Rand(0, 1 << 20) / 1048576.0;
        default: return v / 3.0;
        }
    }

    void RunTest() {
        // The A and b blocks used by the encoder for one class; the guard
        // past num_feat values must stay untouched.
        constexpr int kASize = WIENERNS_TAPS_MAX * WIENERNS_TAPS_MAX + 8;
        constexpr int kBSize = WIENERNS_TAPS_MAX + 8;
        double A_ref[kASize], A_tst[kASize], b_ref[kBSize], b_tst[kBSize];
        int16_t buf[WIENERNS_TAPS_MAX];
        for (int num_feat = 1; num_feat <= WIENERNS_TAPS_MAX; ++num_feat) {
            for (int mode = 0; mode < kBufModes; ++mode) {
                for (int i = 0; i < kASize; ++i)
                    A_ref[i] = A_tst[i] = RandDouble();
                for (int i = 0; i < kBSize; ++i)
                    b_ref[i] = b_tst[i] = RandDouble();
                for (int iter = 0; iter < 200; ++iter) {
                    for (int i = 0; i < WIENERNS_TAPS_MAX; ++i)
                        buf[i] = RandSample(mode);
                    const int16_t y = RandSample(iter & 1 ? mode : kBufRandom);
                    p_.ref_func(A_ref, b_ref, buf, y, num_feat);
                    p_.tst_func(A_tst, b_tst, buf, y, num_feat);
                }
                ASSERT_EQ(memcmp(A_ref, A_tst, sizeof(A_ref)), 0)
                    << "A mismatch, num_feat " << num_feat << " mode " << mode;
                ASSERT_EQ(memcmp(b_ref, b_tst, sizeof(b_ref)), 0)
                    << "b mismatch, num_feat " << num_feat << " mode " << mode;
            }
        }
    }

    void RunSpeedTest() {
        constexpr int kASize = WIENERNS_TAPS_MAX * WIENERNS_TAPS_MAX;
        // Same layout as the encoder's per-unit statistics: the b block of
        // all classes follows the A block of all classes.
        struct Stats {
            double A[WIENERNS_MAX_CLASSES * kASize];
            double b[WIENERNS_MAX_CLASSES * WIENERNS_TAPS_MAX];
        };
        Stats *stats = (Stats *)malloc(2 * sizeof(*stats));
        ASSERT_NE(stats, nullptr);
        int16_t buf[64][WIENERNS_TAPS_MAX];
        int16_t y[64];
        for (int i = 0; i < 64; ++i) {
            for (int k = 0; k < WIENERNS_TAPS_MAX; ++k)
                buf[i][k] = (int16_t)Rand(-1023, 1023);
            y[i] = (int16_t)Rand(-255, 255);
        }
        for (int num_feat : {16, 18}) {
            memset(stats, 0, 2 * sizeof(*stats));
            const int iters = 2000000;
            double time[2];
            for (int f = 0; f < 2; ++f) {
                const AccumCorrFunc func = f ? p_.tst_func : p_.ref_func;
                uint64_t s0, u0, s1, u1;
                svt_av2_get_time(&s0, &u0);
                for (int it = 0; it < iters; ++it) {
                    const int c = it & 3;
                    func(stats[f].A + c * kASize,
                         stats[f].b + c * WIENERNS_TAPS_MAX,
                         buf[it & 63],
                         y[it & 63],
                         num_feat);
                }
                svt_av2_get_time(&s1, &u1);
                time[f] =
                    svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
            }
            EXPECT_EQ(memcmp(&stats[0], &stats[1], sizeof(*stats)), 0);
            printf("num_feat %2d: c %8.2f ms  simd %8.2f ms  x%.2f\n",
                   num_feat,
                   time[0],
                   time[1],
                   time[0] / time[1]);
        }
        free(stats);
    }

    AccumCorrParam p_;
};
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(
    AvmAccumulateWienernsCorrelationTest);

TEST_P(AvmAccumulateWienernsCorrelationTest, MatchesC) {
    RunTest();
}

TEST_P(AvmAccumulateWienernsCorrelationTest, DISABLED_Speed) {
    RunSpeedTest();
}

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmAccumulateWienernsCorrelationTest,
                         ::testing::Values(AccumCorrParam{
                             av2_accumulate_wienerns_correlation_c,
                             av2_accumulate_wienerns_correlation_neon,
                             SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
