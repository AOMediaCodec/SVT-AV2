/*
 * Copyright(c) 2026 Intel Corporation
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at https://www.aomedia.org/license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

// The 8-bit CCSO kernels against their 16-bit originals (C against C, AVX2
// against AVX2) on the same 8-bit samples, widened for the 16-bit kernel: the
// source class derivation, the trial filters of the search (with the class
// maps, edge and band offset or band offset only), the filters of the apply
// (without the class maps) and the block distortion. The whole output buffers
// are compared, guard bands included.

#include <stdint.h>
#include <string.h>
#include <tuple>
#include <vector>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
namespace {

// CCSO_PADDING_SIZE: the padding of the classifier luma
static const int kPad = 5;
// Guard samples around every plane, so the reads and writes past the blocks
// land in compared memory
static const int kGuard = 64;
static const int kMaxVal = 255;
// quant_sz (ccso.h)
static const int kQstep[16] = {
    16, 8, 32, 0, 56, 40, 64, 128, 48, 24, 96, 192, 80, 112, 160, 256};

// The two classifier sample offsets of a filter support (as
// derive_ccso_sample_pos)
static void sample_pos(int *loc, int stride, int sup) {
    static const int kPos[7][2][2] = {{{-1, 0}, {1, 0}},
                                      {{0, -1}, {0, 1}},
                                      {{-1, -1}, {1, 1}},
                                      {{-1, 1}, {1, -1}},
                                      {{-1, -2}, {1, 2}},
                                      {{1, -2}, {-1, 2}},
                                      {{0, 2}, {0, -2}}};
    for (int i = 0; i < 2; i++)
        loc[i] = kPos[sup][i][0] * stride + kPos[sup][i][1];
}

// One plane of 8-bit samples and its widened copy, with guards
struct Plane {
    int w = 0, h = 0, stride = 0, border = 0;
    std::vector<uint8_t> p8;
    std::vector<uint16_t> p16;
    void init(int width, int height, int bord, SVTRandom &rnd) {
        w = width;
        h = height;
        border = bord;
        stride = w + 2 * border;
        p8.resize((size_t)stride * (h + 2 * border));
        p16.resize(p8.size());
        for (size_t i = 0; i < p8.size(); i++) {
            p8[i] = (uint8_t)rnd.random();
            p16[i] = p8[i];
        }
    }
    uint8_t *row8(int r) {
        return &p8[(size_t)(r + border) * stride + border];
    }
    uint16_t *row16(int r) {
        return &p16[(size_t)(r + border) * stride + border];
    }
    void check(const char *what) const {
        for (size_t i = 0; i < p8.size(); i++) {
            ASSERT_EQ(p16[i], p8[i])
                << what << ": mismatch at " << (int)(i / stride) - border
                << ", " << (int)(i % stride) - border;
        }
    }
};

// A frame: the padded classifier luma, a plane (the output of the filters, or
// the recon of the distortion), the source plane and the two class maps
class AvmLbdCcsoBase {
  public:
    AvmLbdCcsoBase() : px_(0, 255), offs_(-128, 127), any_(0, 1 << 30) {
    }

    void make(int pw, int ph, int ss_x, int ss_y) {
        ss_x_ = ss_x;
        ss_y_ = ss_y;
        luma_.init(pw << ss_x, ph << ss_y, kPad + kGuard, px_);
        dst_.init(pw, ph, kGuard, px_);
        org_.init(pw, ph, kGuard, px_);
        // The class maps are at luma size; a class is 0, 1 or 2
        cls_stride_ = (pw << ss_x) + 2 * kGuard;
        const size_t cls_size =
            (size_t)cls_stride_ * ((ph << ss_y) + 2 * kGuard);
        cls0_a_.resize(cls_size);
        cls1_a_.resize(cls_size);
        for (size_t i = 0; i < cls_size; i++) {
            cls0_a_[i] = (uint8_t)(any_.random() % 3);
            cls1_a_[i] = (uint8_t)(any_.random() % 3);
        }
        cls0_b_ = cls0_a_;
        cls1_b_ = cls1_a_;
        for (int i = 0; i < 1024; i++)
            offset_[i] = (int8_t)offs_.random();
    }

    uint8_t *cls(std::vector<uint8_t> &c, int r) {
        return &c[(size_t)((r << ss_y_) + kGuard) * cls_stride_ + kGuard];
    }

    // The blocks of the plane, the last ones clipped by its right and bottom
    // edges
    template <typename F>
    void blocks(int blk_x, int blk_y, F f) {
        for (int y = 0; y < dst_.h; y += blk_y)
            for (int x = 0; x < dst_.w; x += blk_x)
                f(x, y);
    }

  protected:
    SVTRandom px_, offs_, any_;
    int ss_x_ = 0, ss_y_ = 0;
    Plane luma_, dst_, org_;
    int cls_stride_ = 0;
    std::vector<uint8_t> cls0_a_, cls1_a_, cls0_b_, cls1_b_;
    int8_t offset_[1024];
};

// The plane sizes (not multiples of 16 for the remainder paths), block sizes
// and subsamplings of the tests
static const int kSizes[][2] = {{77, 45}, {128, 64}, {203, 131}};
static const int kBlk[] = {16, 32, 64, 128};
static const int kSs[][2] = {{0, 0}, {1, 1}, {1, 0}};

// ---------------------------------------------------------------- source class
// derivation
using DeriveHbd = void (*)(const uint16_t *, uint8_t *const, uint8_t *const,
                           const int, const int, const int, const int,
                           const int, const int, const int, const int,
                           const int, const int, const int *, const int,
                           const int, const int);
using DeriveLbd = void (*)(const uint8_t *, uint8_t *const, uint8_t *const,
                           const int, const int, const int, const int,
                           const int, const int, const int, const int,
                           const int, const int, const int *, const int,
                           const int, const int);

class AvmLbdCcsoDeriveTest
    : public AvmLbdCcsoBase,
      public ::testing::TestWithParam<std::tuple<DeriveHbd, DeriveLbd>> {};

TEST_P(AvmLbdCcsoDeriveTest, MatchTest) {
    const DeriveHbd ref = std::get<0>(GetParam());
    const DeriveLbd tst = std::get<1>(GetParam());
    for (auto &ss : kSs)
        for (auto &sz : kSizes)
            for (int blk : kBlk)
                for (int edge_clf = 0; edge_clf < 2; edge_clf++) {
                    make(sz[0], sz[1], ss[0], ss[1]);
                    const int q = kQstep[any_.random() % 16];
                    int loc[2];
                    sample_pos(loc, luma_.stride, any_.random() % 7);
                    blocks(blk, blk, [&](int x, int y) {
                        ref(luma_.row16(y << ss_y_),
                            cls(cls0_a_, y),
                            cls(cls1_a_, y),
                            luma_.stride,
                            cls_stride_,
                            x,
                            y,
                            dst_.w,
                            dst_.h,
                            ss_x_,
                            ss_y_,
                            q,
                            -q,
                            loc,
                            blk,
                            blk,
                            edge_clf);
                        tst(luma_.row8(y << ss_y_),
                            cls(cls0_b_, y),
                            cls(cls1_b_, y),
                            luma_.stride,
                            cls_stride_,
                            x,
                            y,
                            dst_.w,
                            dst_.h,
                            ss_x_,
                            ss_y_,
                            q,
                            -q,
                            loc,
                            blk,
                            blk,
                            edge_clf);
                    });
                    for (size_t i = 0; i < cls0_a_.size(); i++) {
                        ASSERT_EQ(cls0_a_[i], cls0_b_[i])
                            << "class 0 at " << i << ", ss " << ss[0] << ss[1]
                            << " blk " << blk;
                        ASSERT_EQ(cls1_a_[i], cls1_b_[i])
                            << "class 1 at " << i << ", ss " << ss[0] << ss[1]
                            << " blk " << blk;
                    }
                }
}

// ---------------------------------------------------------------- trial
// filters of the search
using WithBufHbd = void (*)(const uint16_t *, uint16_t *, const uint8_t *,
                            const uint8_t *, const int, const int, const int,
                            const int, const int, const int, const int,
                            const int8_t *, const int, const int, const int,
                            const int, const int, const uint8_t, const uint8_t);
using WithBufLbd = void (*)(const uint8_t *, uint8_t *, const uint8_t *,
                            const uint8_t *, const int, const int, const int,
                            const int, const int, const int, const int,
                            const int8_t *, const int, const int, const int,
                            const int, const int, const uint8_t, const uint8_t);

// max band log2: up to 3 with the edge offsets, up to 6 with the band offset
// only
class AvmLbdCcsoWithBufTest
    : public AvmLbdCcsoBase,
      public ::testing::TestWithParam<
          std::tuple<WithBufHbd, WithBufLbd, int /**< max band log2 */>> {};

TEST_P(AvmLbdCcsoWithBufTest, MatchTest) {
    const WithBufHbd ref = std::get<0>(GetParam());
    const WithBufLbd tst = std::get<1>(GetParam());
    const int max_band_log2 = std::get<2>(GetParam());
    for (int band_log2 = 0; band_log2 <= max_band_log2; band_log2++)
        for (auto &ss : kSs)
            for (auto &sz : kSizes)
                for (int blk : kBlk) {
                    make(sz[0], sz[1], ss[0], ss[1]);
                    const uint8_t shift = (uint8_t)(8 - band_log2);
                    blocks(blk, blk, [&](int x, int y) {
                        ref(luma_.row16(y << ss_y_),
                            dst_.row16(y),
                            cls(cls0_a_, y),
                            cls(cls1_a_, y),
                            luma_.stride,
                            dst_.stride,
                            cls_stride_,
                            x,
                            y,
                            dst_.w,
                            dst_.h,
                            offset_,
                            blk,
                            blk,
                            ss_x_,
                            ss_y_,
                            kMaxVal,
                            shift,
                            max_band_log2 > 3);
                        tst(luma_.row8(y << ss_y_),
                            dst_.row8(y),
                            cls(cls0_a_, y),
                            cls(cls1_a_, y),
                            luma_.stride,
                            dst_.stride,
                            cls_stride_,
                            x,
                            y,
                            dst_.w,
                            dst_.h,
                            offset_,
                            blk,
                            blk,
                            ss_x_,
                            ss_y_,
                            kMaxVal,
                            shift,
                            max_band_log2 > 3);
                    });
                    dst_.check("trial filter");
                    if (HasFatalFailure())
                        return;
                }
}

// ---------------------------------------------------------------- filters of
// the apply
using WoBufHbd = void (*)(const uint16_t *, uint16_t *, const int, const int,
                          const int, const int, int *, const int8_t *,
                          const int, const int, const int, const int, const int,
                          const int, const int *, const int, const int,
                          const int, const bool, const uint8_t, const int,
                          const uint8_t);
using WoBufLbd = void (*)(const uint8_t *, uint8_t *, const int, const int,
                          const int, const int, int *, const int8_t *,
                          const int, const int, const int, const int, const int,
                          const int, const int *, const int, const int,
                          const int, const bool, const uint8_t, const int,
                          const uint8_t);

class AvmLbdCcsoWoBufTest
    : public AvmLbdCcsoBase,
      public ::testing::TestWithParam<std::tuple<WoBufHbd, WoBufLbd>> {};

TEST_P(AvmLbdCcsoWoBufTest, MatchTest) {
    const WoBufHbd ref = std::get<0>(GetParam());
    const WoBufLbd tst = std::get<1>(GetParam());
    for (int band_log2 = 0; band_log2 <= 3; band_log2++)
        for (auto &ss : kSs)
            for (auto &sz : kSizes)
                for (int blk : kBlk)
                    for (int edge_clf = 0; edge_clf < 2; edge_clf++) {
                        make(sz[0], sz[1], ss[0], ss[1]);
                        const uint8_t shift = (uint8_t)(8 - band_log2);
                        const int q = kQstep[any_.random() % 16];
                        int loc[2], scratch_a[2], scratch_b[2];
                        sample_pos(loc, luma_.stride, any_.random() % 7);
                        blocks(blk, blk, [&](int x, int y) {
                            ref(luma_.row16(y << ss_y_),
                                dst_.row16(y),
                                x,
                                y,
                                dst_.w,
                                dst_.h,
                                scratch_a,
                                offset_,
                                luma_.stride,
                                dst_.stride,
                                ss_x_,
                                ss_y_,
                                q,
                                -q,
                                loc,
                                kMaxVal,
                                blk,
                                blk,
                                band_log2 == 0,
                                shift,
                                edge_clf,
                                0);
                            tst(luma_.row8(y << ss_y_),
                                dst_.row8(y),
                                x,
                                y,
                                dst_.w,
                                dst_.h,
                                scratch_b,
                                offset_,
                                luma_.stride,
                                dst_.stride,
                                ss_x_,
                                ss_y_,
                                q,
                                -q,
                                loc,
                                kMaxVal,
                                blk,
                                blk,
                                band_log2 == 0,
                                shift,
                                edge_clf,
                                0);
                        });
                        dst_.check("apply filter");
                        if (HasFatalFailure())
                            return;
                    }
}

using WoBufBoHbd = void (*)(const uint16_t *, uint16_t *, const int, const int,
                            const int, const int, const int8_t *, const int,
                            const int, const int, const int, const int,
                            const int, const int, const bool, const uint8_t);
using WoBufBoLbd = void (*)(const uint8_t *, uint8_t *, const int, const int,
                            const int, const int, const int8_t *, const int,
                            const int, const int, const int, const int,
                            const int, const int, const bool, const uint8_t);

class AvmLbdCcsoWoBufBoTest
    : public AvmLbdCcsoBase,
      public ::testing::TestWithParam<std::tuple<WoBufBoHbd, WoBufBoLbd>> {};

TEST_P(AvmLbdCcsoWoBufBoTest, MatchTest) {
    const WoBufBoHbd ref = std::get<0>(GetParam());
    const WoBufBoLbd tst = std::get<1>(GetParam());
    for (int band_log2 = 0; band_log2 <= 6; band_log2++)
        for (auto &ss : kSs)
            for (auto &sz : kSizes)
                for (int blk : kBlk) {
                    make(sz[0], sz[1], ss[0], ss[1]);
                    const uint8_t shift = (uint8_t)(8 - band_log2);
                    blocks(blk, blk, [&](int x, int y) {
                        ref(luma_.row16(y << ss_y_),
                            dst_.row16(y),
                            x,
                            y,
                            dst_.w,
                            dst_.h,
                            offset_,
                            luma_.stride,
                            dst_.stride,
                            ss_x_,
                            ss_y_,
                            kMaxVal,
                            blk,
                            blk,
                            band_log2 == 0,
                            shift);
                        tst(luma_.row8(y << ss_y_),
                            dst_.row8(y),
                            x,
                            y,
                            dst_.w,
                            dst_.h,
                            offset_,
                            luma_.stride,
                            dst_.stride,
                            ss_x_,
                            ss_y_,
                            kMaxVal,
                            blk,
                            blk,
                            band_log2 == 0,
                            shift);
                    });
                    dst_.check("apply filter, band offset only");
                    if (HasFatalFailure())
                        return;
                }
}

// ---------------------------------------------------------------- block
// distortion
using DistHbd = uint64_t (*)(const uint16_t *, const int, const uint16_t *,
                             const int, const int, const int, const int,
                             const int, const int, const int, const int);
using DistLbd = uint64_t (*)(const uint8_t *, const int, const uint8_t *,
                             const int, const int, const int, const int,
                             const int, const int, const int, const int);

class AvmLbdCcsoDistTest
    : public AvmLbdCcsoBase,
      public ::testing::TestWithParam<std::tuple<DistHbd, DistLbd>> {};

TEST_P(AvmLbdCcsoDistTest, MatchTest) {
    const DistHbd ref = std::get<0>(GetParam());
    const DistLbd tst = std::get<1>(GetParam());
    for (auto &sz : kSizes)
        for (int log2_x = 4; log2_x <= 7; log2_x++)
            for (int log2_y = 4; log2_y <= 7; log2_y++)
                for (int extreme = 0; extreme < 2; extreme++) {
                    make(sz[0], sz[1], 0, 0);
                    if (extreme) {
                        // The largest errors, for the 32-bit accumulators
                        for (size_t i = 0; i < dst_.p8.size(); i++) {
                            dst_.p8[i] = 0;
                            dst_.p16[i] = 0;
                            org_.p8[i] = 255;
                            org_.p16[i] = 255;
                        }
                    }
                    blocks(1 << log2_x, 1 << log2_y, [&](int x, int y) {
                        const uint64_t a = ref(org_.row16(y),
                                               org_.stride,
                                               dst_.row16(y),
                                               dst_.stride,
                                               x,
                                               y,
                                               log2_y,
                                               log2_x,
                                               dst_.h,
                                               dst_.w,
                                               8);
                        const uint64_t b = tst(org_.row8(y),
                                               org_.stride,
                                               dst_.row8(y),
                                               dst_.stride,
                                               x,
                                               y,
                                               log2_y,
                                               log2_x,
                                               dst_.h,
                                               dst_.w,
                                               8);
                        ASSERT_EQ(a, b) << "block " << x << ", " << y
                                        << " log2 " << log2_x << "x" << log2_y;
                    });
                }
}

INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdCcsoDeriveTest,
    ::testing::Values(std::make_tuple(ccso_derive_src_block_c,
                                      ccso_derive_src_block_lbd_c)));
INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdCcsoWithBufTest,
    ::testing::Values(std::make_tuple(ccso_filter_block_hbd_with_buf_c,
                                      ccso_filter_block_lbd_with_buf_c, 3),
                      std::make_tuple(ccso_filter_block_hbd_with_buf_bo_only_c,
                                      ccso_filter_block_lbd_with_buf_bo_only_c,
                                      6)));
INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdCcsoWoBufTest,
    ::testing::Values(std::make_tuple(ccso_filter_block_hbd_wo_buf_c,
                                      ccso_filter_block_lbd_wo_buf_c)));
INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdCcsoWoBufBoTest,
    ::testing::Values(std::make_tuple(ccso_filter_block_hbd_wo_buf_bo_only_c,
                                      ccso_filter_block_lbd_wo_buf_bo_only_c)));
INSTANTIATE_TEST_SUITE_P(
    C, AvmLbdCcsoDistTest,
    ::testing::Values(std::make_tuple(compute_distortion_block_c,
                                      compute_distortion_block_lbd_c)));

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdCcsoDeriveTest,
    ::testing::Values(std::make_tuple(ccso_derive_src_block_avx2,
                                      ccso_derive_src_block_lbd_avx2)));
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdCcsoWithBufTest,
    ::testing::Values(
        std::make_tuple(ccso_filter_block_hbd_with_buf_avx2,
                        ccso_filter_block_lbd_with_buf_avx2, 3),
        std::make_tuple(ccso_filter_block_hbd_with_buf_bo_only_avx2,
                        ccso_filter_block_lbd_with_buf_bo_only_avx2, 6)));
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdCcsoWoBufTest,
    ::testing::Values(std::make_tuple(ccso_filter_block_hbd_wo_buf_avx2,
                                      ccso_filter_block_lbd_wo_buf_avx2)));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmLbdCcsoWoBufBoTest,
                         ::testing::Values(std::make_tuple(
                             ccso_filter_block_hbd_wo_buf_bo_only_avx2,
                             ccso_filter_block_lbd_wo_buf_bo_only_avx2)));
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmLbdCcsoDistTest,
    ::testing::Values(std::make_tuple(compute_distortion_block_avx2,
                                      compute_distortion_block_lbd_avx2)));
#endif

}  // namespace
