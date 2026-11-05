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
 * - avm_comp_mask_pred (C, SSSE3, AVX2) against avm_highbd_comp_mask_pred_c
 * - avm_upsampled_pred (C, SSE2), avm_comp_avg_upsampled_pred (C, SSE2,
 *   AVX2) and avm_comp_mask_upsampled_pred against their 16-bit C
 *   counterparts at bd = 8, with the RTCD of each instruction set (they
 *   interpolate through the dispatched convolutions)
 * - the 8-bit kernel table of the motion search (svt_get_avm_vfp_lbd: SAD,
 *   variance, 4-way SAD, masked SAD, masked sub-pixel variance) against the
 *   16-bit one at bd = 8 (svt_get_avm_vfp), entry by entry, with the RTCD of
 *   each instruction set
 * - svt_aom_subtract_block (C, SSE2, AVX2) against avm_highbd_subtract_block_c
 *   at bd = 8
 * - the AVX2 SAD and 4-way SAD of the AV2-only shapes 4x32, 32x4, 8x64 and
 *   64x8 (and of 32x8 / 64x16, which share their code) against C
 *
 * Test strategy:
 * Each 8-bit kernel must return exactly what its 16-bit counterpart returns
 * for the same 8-bit samples (the value the motion search of 8-bit encodes
 * uses today), for every block size of the AV2 encoder, both mask
 * polarities, every sub-pixel offset and filter length, on random and
 * extreme (0 / 255 samples, 0 / 64 mask) data.
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/encoder/encoder_utils.h"
#include "svt_malloc.h"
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

// ------------------------------------------------------- comp_mask_pred
using HbdCompMaskPredFunc = void (*)(uint16_t *comp_pred, const uint16_t *pred,
                                     int width, int height, const uint16_t *ref,
                                     int ref_stride, const uint8_t *mask,
                                     int mask_stride, int invert_mask);
using LbdCompMaskPredFunc = void (*)(uint8_t *comp_pred, const uint8_t *pred,
                                     int width, int height, const uint8_t *ref,
                                     int ref_stride, const uint8_t *mask,
                                     int mask_stride, int invert_mask);

using AvmLbdCompMaskPredParam =
    std::tuple<int, int, uint64_t, LbdCompMaskPredFunc>;

class AvmLbdCompMaskPredTest
    : public ::testing::TestWithParam<AvmLbdCompMaskPredParam> {
  public:
    AvmLbdCompMaskPredTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          required_(TEST_GET_PARAM(2)),
          tst_func_(TEST_GET_PARAM(3)) {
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
        static uint8_t out8[kMaxSize * kMaxSize];
        static uint16_t out16[kMaxSize * kMaxSize];
        for (int iter = 0; iter < 8; ++iter) {
            data_->fill(extreme);
            const int r_off = kStride + (iter * 3) % 16;
            const int m_stride = (iter & 1) ? width_ : kStride;
            for (int inv = 0; inv < 2; ++inv) {
                avm_highbd_comp_mask_pred_c(out16,
                                            data_->pred16,
                                            width_,
                                            height_,
                                            data_->ref16 + r_off,
                                            kStride,
                                            data_->mask,
                                            m_stride,
                                            inv);
                tst_func_(out8,
                          data_->pred8,
                          width_,
                          height_,
                          data_->ref8 + r_off,
                          kStride,
                          data_->mask,
                          m_stride,
                          inv);
                for (int i = 0; i < width_ * height_; ++i)
                    ASSERT_EQ(out16[i], out8[i])
                        << width_ << "x" << height_ << " invert " << inv
                        << " sample " << i;
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const uint64_t required_;
    const LbdCompMaskPredFunc tst_func_;
    LbdMsData *data_ = nullptr;
};

TEST_P(AvmLbdCompMaskPredTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdCompMaskPredTest, ExtremeTest) {
    run(true);
}

// The masked compound block sizes (8x8 and up, as the 16-bit SIMD)
#define COMPOUND_SIZES(P, req, func)                                         \
    P(8, 8, req, func), P(8, 16, req, func), P(16, 8, req, func),            \
        P(16, 16, req, func), P(16, 32, req, func), P(32, 16, req, func),    \
        P(32, 32, req, func), P(32, 64, req, func), P(64, 32, req, func),    \
        P(64, 64, req, func), P(64, 128, req, func), P(128, 64, req, func),  \
        P(128, 128, req, func), P(128, 256, req, func),                      \
        P(256, 128, req, func), P(256, 256, req, func), P(8, 32, req, func), \
        P(32, 8, req, func), P(16, 64, req, func), P(64, 16, req, func),     \
        P(8, 64, req, func), P(64, 8, req, func)

#define CMP_PARAM(w, h, req, func) std::make_tuple(w, h, (uint64_t)(req), func)

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdCompMaskPredTest,
    ::testing::Values(COMPOUND_SIZES(CMP_PARAM, 0, avm_comp_mask_pred_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    SSSE3, AvmLbdCompMaskPredTest,
    ::testing::Values(COMPOUND_SIZES(CMP_PARAM, SVT_CPU_FLAGS_SSSE3,
                                     avm_comp_mask_pred_ssse3)));

INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdCompMaskPredTest,
    ::testing::Values(COMPOUND_SIZES(CMP_PARAM, SVT_CPU_FLAGS_AVX2,
                                     avm_comp_mask_pred_avx2)));
#endif  // ARCH_X86_64

// ------------------------------------------------ upsampled predictions
using LbdUpsampledPredFunc = void (*)(
    struct macroblockd *xd, const struct AV2Common *const cm, int mi_row,
    int mi_col, const struct mv *const mv, uint8_t *comp_pred, int width,
    int height, int subpel_x_q3, int subpel_y_q3, const uint8_t *ref,
    int ref_stride, int bd, int subpel_search, int is_scaled_ref);
using LbdCompAvgUpsampledPredFunc =
    void (*)(struct macroblockd *xd, const struct AV2Common *const cm,
             int mi_row, int mi_col, const struct mv *const mv,
             uint8_t *comp_pred, const uint8_t *pred, int width, int height,
             int subpel_x_q3, int subpel_y_q3, const uint8_t *ref,
             int ref_stride, int bd, int subpel_search, int is_scaled_ref);

// An instruction set: the CPU flags the RTCD is set up with, the flag it
// needs, and the 8-bit kernels of that level
struct LbdUpsampledIsa {
    uint64_t rtcd_flags;
    uint64_t required;
    LbdUpsampledPredFunc upsampled;
    LbdCompAvgUpsampledPredFunc comp_avg;
};

using AvmLbdUpsampledPredParam = std::tuple<int, int, LbdUpsampledIsa>;

// The reference: the 8-tap filters read 3 rows / columns before the block
// and 4 after, the SIMD convolutions up to 16 more columns
static const int kRefBorder = 16;
static const int kRefStride = kMaxSize + 2 * kRefBorder + 16;
static const int kRefSize = kRefStride * (kMaxSize + 2 * kRefBorder);
// The SSE2 prediction stages its intermediate rows in the output buffer, at
// a stride of MAX_SB_SIZE
static const int kOutSize = kMaxSize * (kMaxSize + 2 * kRefBorder);

class AvmLbdUpsampledPredTest
    : public ::testing::TestWithParam<AvmLbdUpsampledPredParam> {
  public:
    AvmLbdUpsampledPredTest()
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
        svt_aom_setup_rtcd_internal(cpu_flags & isa_.rtcd_flags);
        ASSERT_EQ(avm_upsampled_pred, isa_.upsampled);
        ASSERT_EQ(avm_comp_avg_upsampled_pred, isa_.comp_avg);
        ref8_ = (uint8_t *)svt_aom_memalign(32, kRefSize);
        ref16_ = (uint16_t *)svt_aom_memalign(32, kRefSize * sizeof(uint16_t));
        pred8_ = (uint8_t *)svt_aom_memalign(32, kMaxSize * kMaxSize);
        pred16_ = (uint16_t *)svt_aom_memalign(
            32, kMaxSize * kMaxSize * sizeof(uint16_t));
        mask_ = (uint8_t *)svt_aom_memalign(32, kMaxSize * kMaxSize);
        out8_ = (uint8_t *)svt_aom_memalign(32, kOutSize);
        out16_ = (uint16_t *)svt_aom_memalign(32, kOutSize * sizeof(uint16_t));
        ASSERT_NE(ref8_, nullptr);
        ASSERT_NE(ref16_, nullptr);
        ASSERT_NE(pred8_, nullptr);
        ASSERT_NE(pred16_, nullptr);
        ASSERT_NE(mask_, nullptr);
        ASSERT_NE(out8_, nullptr);
        ASSERT_NE(out16_, nullptr);
    }

    void TearDown() override {
        svt_aom_free(ref8_);
        svt_aom_free(ref16_);
        svt_aom_free(pred8_);
        svt_aom_free(pred16_);
        svt_aom_free(mask_);
        svt_aom_free(out8_);
        svt_aom_free(out16_);
    }

    void fill(bool extreme) {
        for (int i = 0; i < kRefSize; ++i) {
            const uint8_t v = (uint8_t)rnd_.random();
            ref8_[i] = extreme ? ((v & 1) ? 255 : 0) : v;
            ref16_[i] = ref8_[i];
        }
        for (int i = 0; i < kMaxSize * kMaxSize; ++i) {
            const uint8_t v = (uint8_t)rnd_.random();
            pred8_[i] = extreme ? ((v & 1) ? 255 : 0) : v;
            pred16_[i] = pred8_[i];
            const int m = (int)(rnd_.random() % 65);
            mask_[i] = (uint8_t)(extreme ? ((m & 1) ? 64 : 0) : m);
        }
    }

    void check(const char *what, int ss, int sx, int sy) {
        for (int i = 0; i < width_ * height_; ++i)
            ASSERT_EQ(out16_[i], out8_[i])
                << what << " " << width_ << "x" << height_ << " subpel_search "
                << ss << " offsets " << sx << "," << sy << " sample " << i;
    }

    void run(bool extreme) {
        // The masked compound exists from 8x8 on
        const bool masked = width_ >= 8 && height_ >= 8;
        fill(extreme);
        const int off = kRefBorder * kRefStride + kRefBorder + 3;
        const uint8_t *ref8 = ref8_ + off;
        const uint16_t *ref16 = ref16_ + off;
        for (int ss = USE_2_TAPS; ss <= USE_8_TAPS; ++ss) {
            for (int sx = 0; sx < 8; ++sx) {
                for (int sy = 0; sy < 8; ++sy) {
                    avm_highbd_upsampled_pred_c(NULL,
                                                NULL,
                                                0,
                                                0,
                                                NULL,
                                                out16_,
                                                width_,
                                                height_,
                                                sx,
                                                sy,
                                                ref16,
                                                kRefStride,
                                                8,
                                                ss,
                                                0);
                    isa_.upsampled(NULL,
                                   NULL,
                                   0,
                                   0,
                                   NULL,
                                   out8_,
                                   width_,
                                   height_,
                                   sx,
                                   sy,
                                   ref8,
                                   kRefStride,
                                   8,
                                   ss,
                                   0);
                    check("upsampled", ss, sx, sy);

                    avm_highbd_comp_avg_upsampled_pred_c(NULL,
                                                         NULL,
                                                         0,
                                                         0,
                                                         NULL,
                                                         out16_,
                                                         pred16_,
                                                         width_,
                                                         height_,
                                                         sx,
                                                         sy,
                                                         ref16,
                                                         kRefStride,
                                                         8,
                                                         ss,
                                                         0);
                    isa_.comp_avg(NULL,
                                  NULL,
                                  0,
                                  0,
                                  NULL,
                                  out8_,
                                  pred8_,
                                  width_,
                                  height_,
                                  sx,
                                  sy,
                                  ref8,
                                  kRefStride,
                                  8,
                                  ss,
                                  0);
                    check("comp_avg", ss, sx, sy);

                    if (!masked)
                        continue;
                    for (int inv = 0; inv < 2; ++inv) {
                        avm_highbd_comp_mask_upsampled_pred_c(NULL,
                                                              NULL,
                                                              0,
                                                              0,
                                                              NULL,
                                                              out16_,
                                                              pred16_,
                                                              width_,
                                                              height_,
                                                              sx,
                                                              sy,
                                                              ref16,
                                                              kRefStride,
                                                              mask_,
                                                              width_,
                                                              inv,
                                                              8,
                                                              ss,
                                                              0);
                        avm_comp_mask_upsampled_pred_c(NULL,
                                                       NULL,
                                                       0,
                                                       0,
                                                       NULL,
                                                       out8_,
                                                       pred8_,
                                                       width_,
                                                       height_,
                                                       sx,
                                                       sy,
                                                       ref8,
                                                       kRefStride,
                                                       mask_,
                                                       width_,
                                                       inv,
                                                       8,
                                                       ss,
                                                       0);
                        check(inv ? "comp_mask inverted" : "comp_mask",
                              ss,
                              sx,
                              sy);
                    }
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const LbdUpsampledIsa isa_;
    uint8_t *ref8_ = nullptr, *pred8_ = nullptr, *mask_ = nullptr;
    uint8_t *out8_ = nullptr;
    uint16_t *ref16_ = nullptr, *pred16_ = nullptr, *out16_ = nullptr;
};

TEST_P(AvmLbdUpsampledPredTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdUpsampledPredTest, ExtremeTest) {
    run(true);
}

#define UP_PARAM(w, h, isa) std::make_tuple(w, h, isa)

#define UP_SIZES(isa)                                                          \
    UP_PARAM(4, 4, isa), UP_PARAM(4, 8, isa), UP_PARAM(8, 4, isa),             \
        UP_PARAM(8, 8, isa), UP_PARAM(8, 16, isa), UP_PARAM(16, 8, isa),       \
        UP_PARAM(16, 16, isa), UP_PARAM(16, 32, isa), UP_PARAM(32, 16, isa),   \
        UP_PARAM(32, 32, isa), UP_PARAM(32, 64, isa), UP_PARAM(64, 32, isa),   \
        UP_PARAM(64, 64, isa), UP_PARAM(64, 128, isa), UP_PARAM(128, 64, isa), \
        UP_PARAM(128, 128, isa), UP_PARAM(128, 256, isa),                      \
        UP_PARAM(256, 128, isa), UP_PARAM(256, 256, isa),                      \
        UP_PARAM(4, 16, isa), UP_PARAM(16, 4, isa), UP_PARAM(8, 32, isa),      \
        UP_PARAM(32, 8, isa), UP_PARAM(16, 64, isa), UP_PARAM(64, 16, isa),    \
        UP_PARAM(4, 32, isa), UP_PARAM(32, 4, isa), UP_PARAM(8, 64, isa),      \
        UP_PARAM(64, 8, isa)

static const LbdUpsampledIsa kUpIsaC = {
    0, 0, avm_upsampled_pred_c, avm_comp_avg_upsampled_pred_c};

INSTANTIATE_TEST_SUITE_P(C, AvmLbdUpsampledPredTest,
                         ::testing::Values(UP_SIZES(kUpIsaC)));

#ifdef ARCH_X86_64
// The flags up to the instruction set's own
static const LbdUpsampledIsa kUpIsaSsse3 = {(SVT_CPU_FLAGS_SSSE3 << 1) - 1,
                                            SVT_CPU_FLAGS_SSSE3,
                                            avm_upsampled_pred_sse2,
                                            avm_comp_avg_upsampled_pred_sse2};
static const LbdUpsampledIsa kUpIsaAvx2 = {(SVT_CPU_FLAGS_AVX2 << 1) - 1,
                                           SVT_CPU_FLAGS_AVX2,
                                           avm_upsampled_pred_sse2,
                                           avm_comp_avg_upsampled_pred_avx2};

INSTANTIATE_TEST_SUITE_P(SSSE3, AvmLbdUpsampledPredTest,
                         ::testing::Values(UP_SIZES(kUpIsaSsse3)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdUpsampledPredTest,
                         ::testing::Values(UP_SIZES(kUpIsaAvx2)));
#endif  // ARCH_X86_64

// ------------------------------------------------ the 8-bit kernel table
using AvmLbdVfpParam = std::tuple<int, int, BLOCK_SIZE, uint64_t>;

class AvmLbdVfpTest : public ::testing::TestWithParam<AvmLbdVfpParam> {
  public:
    AvmLbdVfpTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          bsize_(TEST_GET_PARAM(2)),
          rtcd_flags_(TEST_GET_PARAM(3)) {
    }

    void SetUp() override {
        const uint64_t cpu_flags = svt_aom_get_cpu_flags_to_use();
        // The flags up to the instruction set's own
        const uint64_t required = (rtcd_flags_ + 1) >> 1;
        if ((cpu_flags & required) != required)
            GTEST_SKIP() << "instruction set not supported by the CPU";
        // The tables are filled at the end of the RTCD setup
        svt_aom_setup_common_rtcd_internal(cpu_flags & rtcd_flags_);
        svt_aom_setup_rtcd_internal(cpu_flags & rtcd_flags_);
        data_ = new LbdMsData(&rnd_);
    }

    void TearDown() override {
        const uint64_t cpu_flags = svt_aom_get_cpu_flags_to_use();
        svt_aom_setup_common_rtcd_internal(cpu_flags);
        svt_aom_setup_rtcd_internal(cpu_flags);
        delete data_;
    }

    void run(bool extreme) {
        const avm_variance_fn_ptr_lbd_t *lbd = svt_get_avm_vfp_lbd(bsize_);
        const avm_variance_fn_ptr_t *hbd = svt_get_avm_vfp(bsize_, AVM_BITS_8);
        ASSERT_NE(lbd, nullptr);
        ASSERT_NE(hbd, nullptr);
        for (int iter = 0; iter < 8; ++iter) {
            data_->fill(extreme);
            // The source block aligned as in the encoder (the 16-bit SSE2
            // kernels read it aligned), the references at any position
            const int r_off = kStride + 1 + (iter * 3) % 16;
            const uint8_t *src8 = data_->src8;
            const uint16_t *src16 = data_->src16;
            const uint8_t *ref8 = data_->ref8 + r_off;
            const uint16_t *ref16 = data_->ref16 + r_off;

            ASSERT_EQ(hbd->sdf(src16, kStride, ref16, kStride),
                      lbd->sdf(src8, kStride, ref8, kStride))
                << "sdf " << width_ << "x" << height_;

            unsigned int sse16 = 0, sse8 = 1;
            ASSERT_EQ(hbd->vf(src16, kStride, ref16, kStride, &sse16),
                      lbd->vf(src8, kStride, ref8, kStride, &sse8))
                << "vf " << width_ << "x" << height_;
            ASSERT_EQ(sse16, sse8) << "vf sse " << width_ << "x" << height_;

            // The 4 references of a search step: around the centre
            const uint8_t *refs8[4] = {
                ref8 - kStride, ref8 - 1, ref8 + 1, ref8 + kStride};
            const uint16_t *refs16[4] = {
                ref16 - kStride, ref16 - 1, ref16 + 1, ref16 + kStride};
            unsigned int sad16[4], sad8[4] = {1, 1, 1, 1};
            hbd->sdx4df(src16, kStride, refs16, kStride, sad16);
            lbd->sdx4df(src8, kStride, refs8, kStride, sad8);
            for (int k = 0; k < 4; ++k)
                ASSERT_EQ(sad16[k], sad8[k])
                    << "sdx4df " << k << " " << width_ << "x" << height_;

            for (int inv = 0; inv < 2; ++inv) {
                ASSERT_EQ(hbd->msdf(src16,
                                    kStride,
                                    ref16,
                                    kStride,
                                    data_->pred16,
                                    data_->mask,
                                    kStride,
                                    inv),
                          lbd->msdf(src8,
                                    kStride,
                                    ref8,
                                    kStride,
                                    data_->pred8,
                                    data_->mask,
                                    kStride,
                                    inv))
                    << "msdf " << width_ << "x" << height_;
                const int xo = iter, yo = (iter * 3) & 7;
                ASSERT_EQ(hbd->msvf(src16,
                                    kStride,
                                    xo,
                                    yo,
                                    ref16,
                                    kStride,
                                    data_->pred16,
                                    data_->mask,
                                    kStride,
                                    inv,
                                    &sse16),
                          lbd->msvf(src8,
                                    kStride,
                                    xo,
                                    yo,
                                    ref8,
                                    kStride,
                                    data_->pred8,
                                    data_->mask,
                                    kStride,
                                    inv,
                                    &sse8))
                    << "msvf " << width_ << "x" << height_;
                ASSERT_EQ(sse16, sse8)
                    << "msvf sse " << width_ << "x" << height_;
            }
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const BLOCK_SIZE bsize_;
    const uint64_t rtcd_flags_;
    LbdMsData *data_ = nullptr;
};

TEST_P(AvmLbdVfpTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdVfpTest, ExtremeTest) {
    run(true);
}

#define VFP_PARAM(w, h, flags) \
    std::make_tuple(w, h, BLOCK_##w##X##h, (uint64_t)(flags))

// Every block size of the 16-bit table
#define VFP_SIZES(flags)                                                    \
    VFP_PARAM(4, 4, flags), VFP_PARAM(4, 8, flags), VFP_PARAM(8, 4, flags), \
        VFP_PARAM(8, 8, flags), VFP_PARAM(8, 16, flags),                    \
        VFP_PARAM(16, 8, flags), VFP_PARAM(16, 16, flags),                  \
        VFP_PARAM(16, 32, flags), VFP_PARAM(32, 16, flags),                 \
        VFP_PARAM(32, 32, flags), VFP_PARAM(32, 64, flags),                 \
        VFP_PARAM(64, 32, flags), VFP_PARAM(64, 64, flags),                 \
        VFP_PARAM(64, 128, flags), VFP_PARAM(128, 64, flags),               \
        VFP_PARAM(128, 128, flags), VFP_PARAM(128, 256, flags),             \
        VFP_PARAM(256, 128, flags), VFP_PARAM(256, 256, flags),             \
        VFP_PARAM(4, 16, flags), VFP_PARAM(16, 4, flags),                   \
        VFP_PARAM(8, 32, flags), VFP_PARAM(32, 8, flags),                   \
        VFP_PARAM(16, 64, flags), VFP_PARAM(64, 16, flags),                 \
        VFP_PARAM(4, 32, flags), VFP_PARAM(32, 4, flags),                   \
        VFP_PARAM(8, 64, flags), VFP_PARAM(64, 8, flags)

INSTANTIATE_TEST_SUITE_P(C, AvmLbdVfpTest, ::testing::Values(VFP_SIZES(0)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSE2, AvmLbdVfpTest,
                         ::testing::Values(VFP_SIZES((SVT_CPU_FLAGS_SSE2 << 1) -
                                                     1)));
INSTANTIATE_TEST_SUITE_P(
    SSSE3, AvmLbdVfpTest,
    ::testing::Values(VFP_SIZES((SVT_CPU_FLAGS_SSSE3 << 1) - 1)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdVfpTest,
                         ::testing::Values(VFP_SIZES((SVT_CPU_FLAGS_AVX2 << 1) -
                                                     1)));
#endif  // ARCH_X86_64

// ------------------------------------------------------- subtract_block
using LbdSubtractFunc = void (*)(int rows, int cols, int16_t *diff,
                                 ptrdiff_t diff_stride, const uint8_t *src,
                                 ptrdiff_t src_stride, const uint8_t *pred,
                                 ptrdiff_t pred_stride);

using AvmLbdSubtractParam = std::tuple<int, int, uint64_t, LbdSubtractFunc>;

class AvmLbdSubtractTest
    : public ::testing::TestWithParam<AvmLbdSubtractParam> {
  public:
    AvmLbdSubtractTest()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          required_(TEST_GET_PARAM(2)),
          tst_func_(TEST_GET_PARAM(3)) {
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
        static int16_t diff16[kMaxSize * kMaxSize];
        static int16_t diff8[kMaxSize * kMaxSize];
        for (int iter = 0; iter < 8; ++iter) {
            data_->fill(extreme);
            const int s_off = (iter * 5) % 16;
            const int p_stride = (iter & 1) ? width_ : kStride;
            avm_highbd_subtract_block_c(height_,
                                        width_,
                                        diff16,
                                        width_,
                                        data_->src16 + s_off,
                                        kStride,
                                        data_->pred16,
                                        p_stride,
                                        8);
            tst_func_(height_,
                      width_,
                      diff8,
                      width_,
                      data_->src8 + s_off,
                      kStride,
                      data_->pred8,
                      p_stride);
            ASSERT_EQ(
                0, memcmp(diff16, diff8, width_ * height_ * sizeof(diff8[0])))
                << width_ << "x" << height_ << " iteration " << iter;
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const uint64_t required_;
    const LbdSubtractFunc tst_func_;
    LbdMsData *data_ = nullptr;
};

TEST_P(AvmLbdSubtractTest, MatchTest) {
    run(false);
}

TEST_P(AvmLbdSubtractTest, ExtremeTest) {
    run(true);
}

#define SUB_PARAM(w, h, req, func) std::make_tuple(w, h, (uint64_t)(req), func)

// The TPL blocks and the other sizes up to 128 wide (the SIMD kernels stop
// there)
#define SUB_SIZES(req, func)                                          \
    SUB_PARAM(4, 4, req, func), SUB_PARAM(8, 8, req, func),           \
        SUB_PARAM(16, 16, req, func), SUB_PARAM(32, 32, req, func),   \
        SUB_PARAM(64, 64, req, func), SUB_PARAM(128, 128, req, func), \
        SUB_PARAM(8, 4, req, func), SUB_PARAM(4, 8, req, func),       \
        SUB_PARAM(16, 8, req, func), SUB_PARAM(8, 16, req, func),     \
        SUB_PARAM(32, 16, req, func), SUB_PARAM(16, 32, req, func),   \
        SUB_PARAM(64, 16, req, func), SUB_PARAM(16, 64, req, func),   \
        SUB_PARAM(128, 64, req, func)

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdSubtractTest,
    ::testing::Values(SUB_SIZES(0, svt_aom_subtract_block_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSE2, AvmLbdSubtractTest,
                         ::testing::Values(SUB_SIZES(
                             SVT_CPU_FLAGS_SSE2, svt_aom_subtract_block_sse2)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdSubtractTest,
                         ::testing::Values(SUB_SIZES(
                             SVT_CPU_FLAGS_AVX2, svt_aom_subtract_block_avx2)));
#endif  // ARCH_X86_64

// --------------------------------- AVX2 SAD of the AV2-only block shapes
#ifdef ARCH_X86_64
using SadFunc = uint32_t (*)(const uint8_t *src, int src_stride,
                             const uint8_t *ref, int ref_stride);
using SadX4dFunc = void (*)(const uint8_t *src, int src_stride,
                            const uint8_t *const ref[4], int ref_stride,
                            uint32_t res[4]);

using AvmLbdSadAvx2Param =
    std::tuple<int, int, SadFunc, SadFunc, SadX4dFunc, SadX4dFunc>;

class AvmLbdSadAvx2Test : public ::testing::TestWithParam<AvmLbdSadAvx2Param> {
  public:
    AvmLbdSadAvx2Test()
        : rnd_(8, false),
          width_(TEST_GET_PARAM(0)),
          height_(TEST_GET_PARAM(1)),
          sad_c_(TEST_GET_PARAM(2)),
          sad_avx2_(TEST_GET_PARAM(3)),
          x4d_c_(TEST_GET_PARAM(4)),
          x4d_avx2_(TEST_GET_PARAM(5)) {
    }

    void SetUp() override {
        if (!(svt_aom_get_cpu_flags_to_use() & SVT_CPU_FLAGS_AVX2))
            GTEST_SKIP() << "instruction set not supported by the CPU";
        data_ = new LbdMsData(&rnd_);
    }

    void TearDown() override {
        delete data_;
    }

    void run(bool extreme) {
        for (int iter = 0; iter < 40; ++iter) {
            data_->fill(extreme);
            const int s_off = (iter * 5) % 16;
            const int stride = kStride - (iter % 3) * 8;
            const uint8_t *src = data_->src8 + s_off;
            const uint8_t *ref = data_->ref8 + kStride + 1 + (iter * 3) % 16;
            ASSERT_EQ(sad_c_(src, stride, ref, stride),
                      sad_avx2_(src, stride, ref, stride))
                << width_ << "x" << height_ << " iteration " << iter;
            const uint8_t *refs[4] = {
                ref - stride, ref - 1, ref + 1, ref + stride};
            uint32_t exp[4], got[4] = {1, 1, 1, 1};
            x4d_c_(src, stride, refs, stride, exp);
            x4d_avx2_(src, stride, refs, stride, got);
            for (int k = 0; k < 4; ++k)
                ASSERT_EQ(exp[k], got[k]) << width_ << "x" << height_ << " x4d "
                                          << k << " iteration " << iter;
        }
    }

  protected:
    SVTRandom rnd_;
    const int width_;
    const int height_;
    const SadFunc sad_c_, sad_avx2_;
    const SadX4dFunc x4d_c_, x4d_avx2_;
    LbdMsData *data_ = nullptr;
};

TEST_P(AvmLbdSadAvx2Test, MatchTest) {
    run(false);
}

TEST_P(AvmLbdSadAvx2Test, ExtremeTest) {
    run(true);
}

#define SAD_AVX2_PARAM(w, h)                     \
    std::make_tuple(w,                           \
                    h,                           \
                    svt_aom_sad##w##x##h##_c,    \
                    svt_aom_sad##w##x##h##_avx2, \
                    svt_aom_sad##w##x##h##x4d_c, \
                    svt_aom_sad##w##x##h##x4d_avx2)

// The AV2-only shapes, and the two kernels whose 4-way SAD shares their code
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdSadAvx2Test,
    ::testing::Values(SAD_AVX2_PARAM(4, 32), SAD_AVX2_PARAM(32, 4),
                      SAD_AVX2_PARAM(8, 64), SAD_AVX2_PARAM(64, 8),
                      SAD_AVX2_PARAM(32, 8), SAD_AVX2_PARAM(64, 16)));
#endif  // ARCH_X86_64

}  // namespace
