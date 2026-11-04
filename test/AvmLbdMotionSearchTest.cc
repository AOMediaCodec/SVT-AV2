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
 * @file AvmLbdMotionSearchTest.cc
 *
 * @brief Unit test for the pixel kernels of the 8-bit motion search:
 * - avm_masked_sad<W>x<H> (C, SSSE3, AVX2) against
 *   avm_highbd_masked_sad<W>x<H>_c at bd = 8
 * - avm_masked_sub_pixel_variance<W>x<H> (C, SSSE3) against
 *   avm_highbd_8_masked_sub_pixel_variance<W>x<H>_c
 *
 * Test strategy:
 * Each 8-bit kernel must return exactly what its 16-bit counterpart returns
 * for the same 8-bit samples (the value the motion search of 8-bit encodes
 * uses today), for every block size of the AV2 encoder, both mask
 * polarities, every sub-pixel offset, on random and extreme (0 / 255 samples,
 * 0 / 64 mask) data.
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;

namespace {

// The largest block plus the over-read of the SIMD kernels (the sub-pixel
// filters read up to 16 samples right of the block and one row below it)
static const int kMaxSize = 256;
static const int kStride = kMaxSize + 32;
static const int kRows = kMaxSize + 2;
static const int kBufSize = kStride * kRows;
static const int kMaskMax = 64;  // AVM_BLEND_A64_MAX_ALPHA

// The test data: 8-bit samples and their 16-bit copies, one mask
class LbdMsData {
  public:
    explicit LbdMsData(SVTRandom *rnd) : rnd_(rnd) {
    }

    void fill(bool extreme) {
        for (int i = 0; i < kBufSize; ++i) {
            src8[i] = sample(extreme);
            ref8[i] = sample(extreme);
            pred8[i] = sample(extreme);
            const int m = (int)(rnd_->random() % (kMaskMax + 1));
            mask[i] = (uint8_t)(extreme ? ((m & 1) ? kMaskMax : 0) : m);
            src16[i] = src8[i];
            ref16[i] = ref8[i];
            pred16[i] = pred8[i];
        }
    }

    uint8_t src8[kBufSize], ref8[kBufSize], pred8[kBufSize], mask[kBufSize];
    uint16_t src16[kBufSize], ref16[kBufSize], pred16[kBufSize];

  private:
    uint8_t sample(bool extreme) {
        const uint8_t v = (uint8_t)rnd_->random();
        return extreme ? ((v & 1) ? 255 : 0) : v;
    }

    SVTRandom *rnd_;
};

// ---------------------------------------------------------------- masked SAD
using HbdMaskedSadFunc = unsigned int (*)(const uint16_t *src, int src_stride,
                                          const uint16_t *ref, int ref_stride,
                                          const uint16_t *second_pred,
                                          const uint8_t *msk, int msk_stride,
                                          int invert_mask);
using LbdMaskedSadFunc = unsigned int (*)(const uint8_t *src, int src_stride,
                                          const uint8_t *ref, int ref_stride,
                                          const uint8_t *second_pred,
                                          const uint8_t *msk, int msk_stride,
                                          int invert_mask);

using AvmLbdMaskedSadParam =
    std::tuple<int, int, HbdMaskedSadFunc, uint64_t, LbdMaskedSadFunc>;

class AvmLbdMaskedSadTest
    : public ::testing::TestWithParam<AvmLbdMaskedSadParam> {
  public:
    AvmLbdMaskedSadTest()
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
        data_ = new LbdMsData(&rnd_);
    }

    void TearDown() override {
        delete data_;
    }

    void run(bool extreme) {
        const int iters = width_ * height_ >= 128 * 128 ? 8 : 40;
        for (int iter = 0; iter < iters; ++iter) {
            data_->fill(extreme);
            // Unaligned source and reference, the second prediction is
            // contiguous (stride = width) as in the motion search
            const int s_off = iter % 16;
            const int r_off = kStride + (iter * 7) % 16;
            const int m_stride = (iter & 1) ? width_ : kStride;
            for (int inv = 0; inv < 2; ++inv) {
                const unsigned int exp = ref_func_(data_->src16 + s_off,
                                                   kStride,
                                                   data_->ref16 + r_off,
                                                   kStride,
                                                   data_->pred16,
                                                   data_->mask,
                                                   m_stride,
                                                   inv);
                const unsigned int got = tst_func_(data_->src8 + s_off,
                                                   kStride,
                                                   data_->ref8 + r_off,
                                                   kStride,
                                                   data_->pred8,
                                                   data_->mask,
                                                   m_stride,
                                                   inv);
                ASSERT_EQ(exp, got) << width_ << "x" << height_ << " invert "
                                    << inv << " iteration " << iter;
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const HbdMaskedSadFunc ref_func_;
    const uint64_t required_;
    const LbdMaskedSadFunc tst_func_;
    LbdMsData *data_ = nullptr;
};

TEST_P(AvmLbdMaskedSadTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdMaskedSadTest, ExtremeTest) {
    run(true);
}

#define MSAD_PARAM(w, h, req, isa)                      \
    std::make_tuple(w,                                  \
                    h,                                  \
                    avm_highbd_masked_sad##w##x##h##_c, \
                    (uint64_t)(req),                    \
                    (LbdMaskedSadFunc)avm_masked_sad##w##x##h##_##isa)

// The block sizes up to 128 (SSSE3 has no 256 kernel, as the 16-bit one)
#define MSAD_SIZES_128(req, isa)                                       \
    MSAD_PARAM(4, 4, req, isa), MSAD_PARAM(4, 8, req, isa),            \
        MSAD_PARAM(8, 4, req, isa), MSAD_PARAM(8, 8, req, isa),        \
        MSAD_PARAM(8, 16, req, isa), MSAD_PARAM(16, 8, req, isa),      \
        MSAD_PARAM(16, 16, req, isa), MSAD_PARAM(16, 32, req, isa),    \
        MSAD_PARAM(32, 16, req, isa), MSAD_PARAM(32, 32, req, isa),    \
        MSAD_PARAM(32, 64, req, isa), MSAD_PARAM(64, 32, req, isa),    \
        MSAD_PARAM(64, 64, req, isa), MSAD_PARAM(64, 128, req, isa),   \
        MSAD_PARAM(128, 64, req, isa), MSAD_PARAM(128, 128, req, isa), \
        MSAD_PARAM(4, 16, req, isa), MSAD_PARAM(16, 4, req, isa),      \
        MSAD_PARAM(8, 32, req, isa), MSAD_PARAM(32, 8, req, isa),      \
        MSAD_PARAM(16, 64, req, isa), MSAD_PARAM(64, 16, req, isa),    \
        MSAD_PARAM(4, 32, req, isa), MSAD_PARAM(32, 4, req, isa),      \
        MSAD_PARAM(8, 64, req, isa), MSAD_PARAM(64, 8, req, isa)

#define MSAD_SIZES_256(req, isa)                                    \
    MSAD_PARAM(128, 256, req, isa), MSAD_PARAM(256, 128, req, isa), \
        MSAD_PARAM(256, 256, req, isa)

INSTANTIATE_TEST_SUITE_P(C, AvmLbdMaskedSadTest,
                         ::testing::Values(MSAD_SIZES_128(0, c),
                                           MSAD_SIZES_256(0, c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSSE3, AvmLbdMaskedSadTest,
                         ::testing::Values(MSAD_SIZES_128(SVT_CPU_FLAGS_SSSE3,
                                                          ssse3)));

INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdMaskedSadTest,
    ::testing::Values(MSAD_SIZES_128(SVT_CPU_FLAGS_AVX2, avx2),
                      MSAD_SIZES_256(SVT_CPU_FLAGS_AVX2, avx2)));
#endif  // ARCH_X86_64

// ------------------------------------------- masked sub-pixel variance
using HbdMaskedSubpelVarFunc = unsigned int (*)(
    const uint16_t *src, int src_stride, int xoffset, int yoffset,
    const uint16_t *ref, int ref_stride, const uint16_t *second_pred,
    const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);
using LbdMaskedSubpelVarFunc = unsigned int (*)(
    const uint8_t *src, int src_stride, int xoffset, int yoffset,
    const uint8_t *ref, int ref_stride, const uint8_t *second_pred,
    const uint8_t *msk, int msk_stride, int invert_mask, unsigned int *sse);

using AvmLbdMaskedSubpelVarParam = std::tuple<int, int, HbdMaskedSubpelVarFunc,
                                              uint64_t, LbdMaskedSubpelVarFunc>;

class AvmLbdMaskedSubpelVarTest
    : public ::testing::TestWithParam<AvmLbdMaskedSubpelVarParam> {
  public:
    AvmLbdMaskedSubpelVarTest()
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
        data_ = new LbdMsData(&rnd_);
    }

    void TearDown() override {
        delete data_;
    }

    void run(bool extreme) {
        // Every sub-pixel offset pair (the bilinear filters have 8 phases)
        const int iters = width_ * height_ >= 128 * 128 ? 2 : 4;
        for (int iter = 0; iter < iters; ++iter) {
            data_->fill(extreme);
            const int s_off = (iter * 5) % 16;
            const int r_off = kStride + (iter * 3) % 16;
            for (int xo = 0; xo < 8; ++xo) {
                for (int yo = 0; yo < 8; ++yo) {
                    for (int inv = 0; inv < 2; ++inv) {
                        unsigned int sse_exp = 0, sse_got = 1;
                        const unsigned int exp = ref_func_(data_->src16 + s_off,
                                                           kStride,
                                                           xo,
                                                           yo,
                                                           data_->ref16 + r_off,
                                                           kStride,
                                                           data_->pred16,
                                                           data_->mask,
                                                           kStride,
                                                           inv,
                                                           &sse_exp);
                        const unsigned int got = tst_func_(data_->src8 + s_off,
                                                           kStride,
                                                           xo,
                                                           yo,
                                                           data_->ref8 + r_off,
                                                           kStride,
                                                           data_->pred8,
                                                           data_->mask,
                                                           kStride,
                                                           inv,
                                                           &sse_got);
                        ASSERT_EQ(exp, got)
                            << width_ << "x" << height_ << " offsets " << xo
                            << "," << yo << " invert " << inv;
                        ASSERT_EQ(sse_exp, sse_got)
                            << width_ << "x" << height_ << " offsets " << xo
                            << "," << yo << " invert " << inv;
                    }
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const HbdMaskedSubpelVarFunc ref_func_;
    const uint64_t required_;
    const LbdMaskedSubpelVarFunc tst_func_;
    LbdMsData *data_ = nullptr;
};

TEST_P(AvmLbdMaskedSubpelVarTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdMaskedSubpelVarTest, ExtremeTest) {
    run(true);
}

#define MSPV_PARAM(w, h, req, isa)                                       \
    std::make_tuple(w,                                                   \
                    h,                                                   \
                    avm_highbd_8_masked_sub_pixel_variance##w##x##h##_c, \
                    (uint64_t)(req),                                     \
                    (LbdMaskedSubpelVarFunc)                             \
                        avm_masked_sub_pixel_variance##w##x##h##_##isa)

#define MSPV_SIZES(req, isa)                                            \
    MSPV_PARAM(4, 4, req, isa), MSPV_PARAM(4, 8, req, isa),             \
        MSPV_PARAM(8, 4, req, isa), MSPV_PARAM(8, 8, req, isa),         \
        MSPV_PARAM(8, 16, req, isa), MSPV_PARAM(16, 8, req, isa),       \
        MSPV_PARAM(16, 16, req, isa), MSPV_PARAM(16, 32, req, isa),     \
        MSPV_PARAM(32, 16, req, isa), MSPV_PARAM(32, 32, req, isa),     \
        MSPV_PARAM(32, 64, req, isa), MSPV_PARAM(64, 32, req, isa),     \
        MSPV_PARAM(64, 64, req, isa), MSPV_PARAM(64, 128, req, isa),    \
        MSPV_PARAM(128, 64, req, isa), MSPV_PARAM(128, 128, req, isa),  \
        MSPV_PARAM(128, 256, req, isa), MSPV_PARAM(256, 128, req, isa), \
        MSPV_PARAM(256, 256, req, isa), MSPV_PARAM(4, 16, req, isa),    \
        MSPV_PARAM(16, 4, req, isa), MSPV_PARAM(8, 32, req, isa),       \
        MSPV_PARAM(32, 8, req, isa), MSPV_PARAM(16, 64, req, isa),      \
        MSPV_PARAM(64, 16, req, isa), MSPV_PARAM(4, 32, req, isa),      \
        MSPV_PARAM(32, 4, req, isa), MSPV_PARAM(8, 64, req, isa),       \
        MSPV_PARAM(64, 8, req, isa)

INSTANTIATE_TEST_SUITE_P(C, AvmLbdMaskedSubpelVarTest,
                         ::testing::Values(MSPV_SIZES(0, c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSSE3, AvmLbdMaskedSubpelVarTest,
                         ::testing::Values(MSPV_SIZES(SVT_CPU_FLAGS_SSSE3,
                                                      ssse3)));
#endif  // ARCH_X86_64

}  // namespace
