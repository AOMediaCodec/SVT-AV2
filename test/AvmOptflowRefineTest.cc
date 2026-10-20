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
 * @file AvmOptflowRefineTest.cc
 *
 * @brief Unit test for the avm optical-flow MV refinement kernels:
 * - av2_copy_pred_array_highbd_{sse4_1,avx2,avx512,neon}
 * - av2_bicubic_grad_interpolation_highbd_{sse4_1,avx2,avx512,neon}
 * - av2_opfl_mv_refinement_nxn_{sse4_1,avx2,avx512}
 * - av2_opfl_mv_refinement_8x8_sse4_1
 * The inputs of each stage are produced by the C version of the previous
 * stage, so the kernels see the value ranges of the real pipeline
 * (av2_get_optflow_based_mv).
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/reconinter.h"
#include "utility.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using CopyPredFunc = void (*)(const uint16_t *src1, const uint16_t *src2,
                              int src_stride, int16_t *dst1, int16_t *dst2,
                              int bw, int bh, int d0, int d1, int bd,
                              int centered);
using GradFunc = void (*)(const int16_t *pred_src, int16_t *x_grad,
                          int16_t *y_grad, const int stride,
                          const int blk_width, const int blk_height);
using RefineNxnFunc = int (*)(const int16_t *pdiff, int pstride,
                              const int16_t *gx, const int16_t *gy, int gstride,
                              int bw, int bh, int n, int d0, int d1,
                              int grad_prec_bits, int mv_prec_bits, int mi_x,
                              int mi_y, int mi_cols, int mi_rows, int is_decode,
                              int *vx0, int *vy0, int *vx1, int *vy1);
using Refine8x8Func = void (*)(const int16_t *pdiff, int pstride,
                               const int16_t *gx, const int16_t *gy,
                               int gstride, int d0, int d1, int grad_prec_bits,
                               int mv_prec_bits, int *vx0, int *vy0, int *vx1,
                               int *vy1);

struct OptflowFuncs {
    CopyPredFunc copy_pred;
    GradFunc grad;
    RefineNxnFunc refine_nxn;
    Refine8x8Func refine_8x8;  // may be null
    SvtCpuFlags required;
};

// Block sizes an optical-flow block can take (the kernels need bw, bh >= 8)
static const int kBlockDims[][2] = {{8, 8},
                                    {16, 8},
                                    {8, 16},
                                    {16, 16},
                                    {32, 16},
                                    {32, 32},
                                    {64, 32},
                                    {64, 64},
                                    {128, 64},
                                    {128, 128},
                                    {256, 128},
                                    {256, 256}};
static const int kNumBlockDims =
    (int)(sizeof(kBlockDims) / sizeof(kBlockDims[0]));
// Temporal distances after reduce_temporal_dist(): opposite signs, magnitude
// 1 or 2
static const int kDists[][2] = {
    {1, -1}, {2, -2}, {1, -2}, {2, -1}, {-1, 1}, {-2, 2}, {-1, 2}, {-2, 1}};
static const int kNumDists = (int)(sizeof(kDists) / sizeof(kDists[0]));
static const int kBitDepths[] = {8, 10, 12};
static const int kMaxDim = MAX_SB_SIZE;
static const int kMaxBlocks =
    (MAX_SB_SIZE / OF_MIN_BSIZE) * (MAX_SB_SIZE / OF_MIN_BSIZE);
// Frame of 426x240 in 4x4 units, as the Campfire clip used by the gates
static const int kMiCols = 107;
static const int kMiRows = 60;

class AvmOptflowRefineTest : public ::testing::TestWithParam<OptflowFuncs> {
  public:
    AvmOptflowRefineTest() : rnd_(16, false), f_(GetParam()) {
        src0_ = alloc_u16(kMaxDim * kMaxDim);
        src1_ = alloc_u16(kMaxDim * kMaxDim);
        for (int i = 0; i < 2; ++i) {
            tmp0_[i] = alloc_s16(kMaxDim * kMaxDim);
            tmp1_[i] = alloc_s16(kMaxDim * kMaxDim);
            gx_[i] = alloc_s16(kMaxDim * kMaxDim);
            gy_[i] = alloc_s16(kMaxDim * kMaxDim);
        }
    }

    ~AvmOptflowRefineTest() {
        svt_aom_free(src0_);
        svt_aom_free(src1_);
        for (int i = 0; i < 2; ++i) {
            svt_aom_free(tmp0_[i]);
            svt_aom_free(tmp1_[i]);
            svt_aom_free(gx_[i]);
            svt_aom_free(gy_[i]);
        }
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & f_.required) != f_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

    static uint16_t *alloc_u16(size_t n) {
        return reinterpret_cast<uint16_t *>(
            svt_aom_memalign(64, n * sizeof(uint16_t)));
    }
    static int16_t *alloc_s16(size_t n) {
        return reinterpret_cast<int16_t *>(
            svt_aom_memalign(64, n * sizeof(int16_t)));
    }

    void fill_sources(int bd) {
        const int mask = (1 << bd) - 1;
        for (int i = 0; i < kMaxDim * kMaxDim; ++i) {
            src0_[i] = rnd_.random() & mask;
            // keep the second prediction close to the first most of the time,
            // as two predictions of the same block are
            const int delta = (int)(rnd_.random() & 0xff) - 128;
            int v = (int)src0_[i] + delta;
            if (rnd_.random() % 8 == 0)
                v = rnd_.random() & mask;
            src1_[i] = (uint16_t)AVMMAX(0, AVMMIN(mask, v));
        }
    }

    void run_pipeline(int times) {
        const int stride = kMaxDim;
        for (int bd : kBitDepths) {
            for (int it = 0; it < times; ++it) {
                fill_sources(bd);
                const int *dim = kBlockDims[rnd_.random() % kNumBlockDims];
                const int bw = dim[0], bh = dim[1];
                const int *dist = kDists[rnd_.random() % kNumDists];
                const int d0 = dist[0], d1 = dist[1];
                const int centered = rnd_.random() & 1;

                // stage 1: prediction difference and average (dst2/dst1)
                av2_copy_pred_array_highbd_c(src0_,
                                             src1_,
                                             stride,
                                             tmp0_[0],
                                             tmp1_[0],
                                             bw,
                                             bh,
                                             d0,
                                             d1,
                                             bd,
                                             centered);
                f_.copy_pred(src0_,
                             src1_,
                             stride,
                             tmp0_[1],
                             tmp1_[1],
                             bw,
                             bh,
                             d0,
                             d1,
                             bd,
                             centered);
                for (int i = 0; i < bw * bh; ++i) {
                    ASSERT_EQ(tmp0_[0][i], tmp0_[1][i])
                        << "copy_pred dst1 mismatch at " << i << " bw=" << bw
                        << " bh=" << bh << " d=" << d0 << "," << d1
                        << " bd=" << bd << " centered=" << centered;
                    ASSERT_EQ(tmp1_[0][i], tmp1_[1][i])
                        << "copy_pred dst2 mismatch at " << i << " bw=" << bw
                        << " bh=" << bh << " d=" << d0 << "," << d1
                        << " bd=" << bd << " centered=" << centered;
                }

                // stage 2: gradients, per OPFL_GRAD_UNIT sub-block as
                // av2_compute_subpel_gradients_interp() does
                const int sub_bw = AVMMIN(OPFL_GRAD_UNIT, bw);
                const int sub_bh = AVMMIN(OPFL_GRAD_UNIT, bh);
                for (int i = 0; i < bh; i += sub_bh) {
                    for (int j = 0; j < bw; j += sub_bw) {
                        const int off = i * bw + j;
                        av2_bicubic_grad_interpolation_highbd_c(tmp0_[0] + off,
                                                                gx_[0] + off,
                                                                gy_[0] + off,
                                                                bw,
                                                                sub_bw,
                                                                sub_bh);
                        f_.grad(tmp0_[0] + off,
                                gx_[1] + off,
                                gy_[1] + off,
                                bw,
                                sub_bw,
                                sub_bh);
                    }
                }
                for (int i = 0; i < bw * bh; ++i) {
                    ASSERT_EQ(gx_[0][i], gx_[1][i])
                        << "gx mismatch at " << i << " bw=" << bw
                        << " bh=" << bh << " bd=" << bd;
                    ASSERT_EQ(gy_[0][i], gy_[1][i])
                        << "gy mismatch at " << i << " bw=" << bw
                        << " bh=" << bh << " bd=" << bd;
                }

                // stage 3: least-squares MV offsets per n x n sub-block
                const int grad_prec_bits = 3 - SUBPEL_GRAD_DELTA_BITS - 2;
                const int n = (bw <= 8 && bh <= 8 && (rnd_.random() & 1))
                                  ? OF_MIN_BSIZE
                                  : OF_BSIZE;
                const int mi_x = (int)(rnd_.random() % (kMiCols * 4));
                const int mi_y = (int)(rnd_.random() % (kMiRows * 4));
                const int is_decode = rnd_.random() & 1;
                int vx0[2][kMaxBlocks], vy0[2][kMaxBlocks], vx1[2][kMaxBlocks],
                    vy1[2][kMaxBlocks];
                for (int k = 0; k < 2; ++k) {
                    memset(vx0[k], 0, sizeof(vx0[k]));
                    memset(vy0[k], 0, sizeof(vy0[k]));
                    memset(vx1[k], 0, sizeof(vx1[k]));
                    memset(vy1[k], 0, sizeof(vy1[k]));
                }
                const int n_ref =
                    av2_opfl_mv_refinement_nxn_c(tmp1_[0],
                                                 bw,
                                                 gx_[0],
                                                 gy_[0],
                                                 bw,
                                                 bw,
                                                 bh,
                                                 n,
                                                 d0,
                                                 d1,
                                                 grad_prec_bits,
                                                 MV_REFINE_PREC_BITS,
                                                 mi_x,
                                                 mi_y,
                                                 kMiCols,
                                                 kMiRows,
                                                 is_decode,
                                                 vx0[0],
                                                 vy0[0],
                                                 vx1[0],
                                                 vy1[0]);
                const int n_tst = f_.refine_nxn(tmp1_[0],
                                                bw,
                                                gx_[0],
                                                gy_[0],
                                                bw,
                                                bw,
                                                bh,
                                                n,
                                                d0,
                                                d1,
                                                grad_prec_bits,
                                                MV_REFINE_PREC_BITS,
                                                mi_x,
                                                mi_y,
                                                kMiCols,
                                                kMiRows,
                                                is_decode,
                                                vx0[1],
                                                vy0[1],
                                                vx1[1],
                                                vy1[1]);
                ASSERT_EQ(n_ref, n_tst) << "n_blocks mismatch bw=" << bw
                                        << " bh=" << bh << " n=" << n;
                // The C skips (leaves at zero) the sub-blocks the decoder finds
                // outside the picture; the SIMD may still compute them. Those
                // never reach a pixel, so compare the inside sub-blocks only.
                for (int i = 0; i < n_ref; ++i) {
                    const int sb_x = mi_x + (i % (bw / n)) * n;
                    const int sb_y = mi_y + (i / (bw / n)) * n;
                    if (is_decode && (sb_x >= kMiCols * MI_SIZE ||
                                      sb_y >= kMiRows * MI_SIZE))
                        continue;
                    const bool same =
                        vx0[0][i] == vx0[1][i] && vy0[0][i] == vy0[1][i] &&
                        vx1[0][i] == vx1[1][i] && vy1[0][i] == vy1[1][i];
                    ASSERT_TRUE(same)
                        << "refine mismatch blk " << i << " of " << n_ref
                        << " bw=" << bw << " bh=" << bh << " n=" << n
                        << " d=" << d0 << "," << d1 << " bd=" << bd
                        << " mi=" << mi_x << "," << mi_y
                        << " is_decode=" << is_decode << " ref=" << vx0[0][i]
                        << "," << vy0[0][i] << "/" << vx1[0][i] << ","
                        << vy1[0][i] << " tst=" << vx0[1][i] << "," << vy0[1][i]
                        << "/" << vx1[1][i] << "," << vy1[1][i];
                }

                // 8x8 single sub-block kernel
                if (f_.refine_8x8) {
                    int r[4] = {0, 0, 0, 0}, t[4] = {0, 0, 0, 0};
                    av2_opfl_mv_refinement_8x8_c(tmp1_[0],
                                                 bw,
                                                 gx_[0],
                                                 gy_[0],
                                                 bw,
                                                 d0,
                                                 d1,
                                                 grad_prec_bits,
                                                 MV_REFINE_PREC_BITS,
                                                 &r[0],
                                                 &r[1],
                                                 &r[2],
                                                 &r[3]);
                    f_.refine_8x8(tmp1_[0],
                                  bw,
                                  gx_[0],
                                  gy_[0],
                                  bw,
                                  d0,
                                  d1,
                                  grad_prec_bits,
                                  MV_REFINE_PREC_BITS,
                                  &t[0],
                                  &t[1],
                                  &t[2],
                                  &t[3]);
                    for (int i = 0; i < 4; ++i) {
                        ASSERT_EQ(r[i], t[i])
                            << "8x8 mismatch out " << i << " d=" << d0 << ","
                            << d1 << " bd=" << bd;
                    }
                }
            }
        }
    }

  protected:
    SVTRandom rnd_;
    OptflowFuncs f_;
    uint16_t *src0_;
    uint16_t *src1_;
    int16_t *tmp0_[2];
    int16_t *tmp1_[2];
    int16_t *gx_[2];
    int16_t *gy_[2];
};

TEST_P(AvmOptflowRefineTest, MatchTest) {
    run_pipeline(300);
}

// Shapes and inputs outside the pipeline above: 4-wide copies, no second
// output, saturated and alternating pixels, gradient blocks of any multiple
// of 8 wide and of few rows. Whole buffers are compared to catch stray
// writes.
TEST_P(AvmOptflowRefineTest, EdgeCases) {
    const int n = kMaxDim * kMaxDim;
    for (int bd : kBitDepths) {
        const int mask = (1 << bd) - 1;
        for (int it = 0; it < 2000; ++it) {
            const int pattern = it % 4;
            for (int i = 0; i < n; ++i) {
                int a = rnd_.random() & mask, b = rnd_.random() & mask;
                if (pattern == 1) {
                    a = mask;
                    b = 0;
                } else if (pattern == 2) {
                    a = (i & 1) ? mask : 0;
                    b = (i & 1) ? 0 : mask;
                } else if (pattern == 3) {
                    a = (rnd_.random() & 1) ? mask : 0;
                    b = (rnd_.random() & 1) ? mask : 0;
                }
                src0_[i] = (uint16_t)a;
                src1_[i] = (uint16_t)b;
            }
            static const int kW[] = {4, 8, 16, 24, 32, 64, 128};
            const int bw = kW[rnd_.random() % 7];
            const int bh = 2 * (1 + rnd_.random() % 16);
            // Larger distances than the pipeline uses reach the edge of the
            // 16-bit range of the products.
            static const int kWideDists[][2] = {{4, -4}, {-3, 5}, {7, -9}};
            const int *dist = (it % 8 == 7) ? kWideDists[rnd_.random() % 3]
                                            : kDists[rnd_.random() % kNumDists];
            const int stride = bw + (rnd_.random() % 3) * 8;
            const int centered = rnd_.random() & 1;
            const int with_dst2 = rnd_.random() & 1;
            for (int k = 0; k < 2; ++k) {
                for (int i = 0; i < n; ++i) {
                    tmp0_[k][i] = tmp1_[k][i] = (int16_t)(0x5a5a + i);
                }
            }
            av2_copy_pred_array_highbd_c(src0_,
                                         src1_,
                                         stride,
                                         tmp0_[0],
                                         with_dst2 ? tmp1_[0] : nullptr,
                                         bw,
                                         bh,
                                         dist[0],
                                         dist[1],
                                         bd,
                                         centered);
            f_.copy_pred(src0_,
                         src1_,
                         stride,
                         tmp0_[1],
                         with_dst2 ? tmp1_[1] : nullptr,
                         bw,
                         bh,
                         dist[0],
                         dist[1],
                         bd,
                         centered);
            ASSERT_EQ(memcmp(tmp0_[0], tmp0_[1], n * sizeof(int16_t)), 0)
                << "copy_pred dst1 bw=" << bw << " bh=" << bh << " bd=" << bd
                << " pattern=" << pattern;
            ASSERT_EQ(memcmp(tmp1_[0], tmp1_[1], n * sizeof(int16_t)), 0)
                << "copy_pred dst2 bw=" << bw << " bh=" << bh << " bd=" << bd
                << " pattern=" << pattern;

            if (bw < 8) {
                continue;
            }
            // Gradients of values in the range of the copy output, saturated
            // half of the time.
            int16_t *pred = tmp0_[0];
            for (int i = 0; i < n; ++i) {
                pred[i] =
                    (it & 1)
                        ? ((rnd_.random() & 1) ? OPFL_PRED_MAX : -OPFL_PRED_MAX)
                        : (int16_t)(rnd_.random() % (2 * OPFL_PRED_MAX + 1) -
                                    OPFL_PRED_MAX);
            }
            const int gh = 1 + rnd_.random() % 24;
            for (int k = 0; k < 2; ++k) {
                for (int i = 0; i < n; ++i) {
                    gx_[k][i] = gy_[k][i] = (int16_t)(0x3c3c - i);
                }
            }
            av2_bicubic_grad_interpolation_highbd_c(
                pred, gx_[0], gy_[0], stride, bw, gh);
            f_.grad(pred, gx_[1], gy_[1], stride, bw, gh);
            ASSERT_EQ(memcmp(gx_[0], gx_[1], n * sizeof(int16_t)), 0)
                << "gx bw=" << bw << " bh=" << gh << " stride=" << stride
                << " bd=" << bd;
            ASSERT_EQ(memcmp(gy_[0], gy_[1], n * sizeof(int16_t)), 0)
                << "gy bw=" << bw << " bh=" << gh << " stride=" << stride
                << " bd=" << bd;
        }
    }
}

// Speed of the copy and gradient kernels against C.
TEST_P(AvmOptflowRefineTest, DISABLED_Speed) {
    static const int kSizes[][2] = {{8, 8}, {16, 16}, {32, 32}, {64, 64}};
    for (int bd : {8, 10}) {
        fill_sources(bd);
        for (const auto &sz : kSizes) {
            const int bw = sz[0], bh = sz[1];
            const int iters = (1 << 22) / (bw * bh);
            double us[2][2];
            for (int v = 0; v < 2; ++v) {
                const CopyPredFunc copy =
                    v ? f_.copy_pred : av2_copy_pred_array_highbd_c;
                const GradFunc grad =
                    v ? f_.grad : av2_bicubic_grad_interpolation_highbd_c;
                auto start = std::chrono::steady_clock::now();
                for (int it = 0; it < iters; ++it) {
                    copy(src0_,
                         src1_,
                         bw,
                         tmp0_[v],
                         tmp1_[v],
                         bw,
                         bh,
                         1,
                         -1,
                         bd,
                         0);
                }
                us[0][v] = std::chrono::duration<double, std::micro>(
                               std::chrono::steady_clock::now() - start)
                               .count();
                start = std::chrono::steady_clock::now();
                const int sub_bw = AVMMIN(OPFL_GRAD_UNIT, bw),
                          sub_bh = AVMMIN(OPFL_GRAD_UNIT, bh);
                for (int it = 0; it < iters; ++it) {
                    for (int i = 0; i < bh; i += sub_bh) {
                        for (int j = 0; j < bw; j += sub_bw) {
                            const int off = i * bw + j;
                            grad(tmp0_[0] + off,
                                 gx_[v] + off,
                                 gy_[v] + off,
                                 bw,
                                 sub_bw,
                                 sub_bh);
                        }
                    }
                }
                us[1][v] = std::chrono::duration<double, std::micro>(
                               std::chrono::steady_clock::now() - start)
                               .count();
            }
            printf(
                "bd%-2d %3dx%-3d copy_pred C %7.1f ns test %6.1f ns x%5.2f | "
                "grad C %7.1f ns test %6.1f ns x%5.2f\n",
                bd,
                bw,
                bh,
                us[0][0] / iters * 1000,
                us[0][1] / iters * 1000,
                us[0][0] / us[0][1],
                us[1][0] / iters * 1000,
                us[1][1] / iters * 1000,
                us[1][0] / us[1][1]);
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmOptflowRefineTest);

TEST(AvmOptflowRefineDispatch, FollowsCpuFlags) {
    svt_aom_setup_common_rtcd_internal(0);
#ifndef ARCH_AARCH64
    // AArch64 builds with Neon guaranteed do not assign the C version of a
    // kernel that has a Neon one.
    EXPECT_EQ(av2_copy_pred_array_highbd, &av2_copy_pred_array_highbd_c);
    EXPECT_EQ(av2_bicubic_grad_interpolation_highbd,
              &av2_bicubic_grad_interpolation_highbd_c);
#endif
    EXPECT_EQ(av2_opfl_mv_refinement_nxn, &av2_opfl_mv_refinement_nxn_c);
    EXPECT_EQ(av2_opfl_mv_refinement_8x8, &av2_opfl_mv_refinement_8x8_c);

    const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
    svt_aom_setup_common_rtcd_internal(caps);
#ifdef ARCH_X86_64
    if (caps & SVT_CPU_FLAGS_SSE4_1) {
        EXPECT_EQ(av2_opfl_mv_refinement_8x8,
                  &av2_opfl_mv_refinement_8x8_sse4_1);
    }
    if ((caps & SVT_CPU_FLAGS_SSE4_1) && !(caps & SVT_CPU_FLAGS_AVX2)) {
        EXPECT_EQ(av2_copy_pred_array_highbd,
                  &av2_copy_pred_array_highbd_sse4_1);
        EXPECT_EQ(av2_bicubic_grad_interpolation_highbd,
                  &av2_bicubic_grad_interpolation_highbd_sse4_1);
        EXPECT_EQ(av2_opfl_mv_refinement_nxn,
                  &av2_opfl_mv_refinement_nxn_sse4_1);
    }
    bool avx512_bound = false;
#if EN_AVX512_SUPPORT
    if (caps & SVT_CPU_FLAGS_AVX512F) {
        avx512_bound = true;
        EXPECT_EQ(av2_copy_pred_array_highbd,
                  &av2_copy_pred_array_highbd_avx512);
        EXPECT_EQ(av2_bicubic_grad_interpolation_highbd,
                  &av2_bicubic_grad_interpolation_highbd_avx512);
        EXPECT_EQ(av2_opfl_mv_refinement_nxn,
                  &av2_opfl_mv_refinement_nxn_avx512);
    }
#endif
    if ((caps & SVT_CPU_FLAGS_AVX2) && !avx512_bound) {
        EXPECT_EQ(av2_copy_pred_array_highbd, &av2_copy_pred_array_highbd_avx2);
        EXPECT_EQ(av2_bicubic_grad_interpolation_highbd,
                  &av2_bicubic_grad_interpolation_highbd_avx2);
        EXPECT_EQ(av2_opfl_mv_refinement_nxn, &av2_opfl_mv_refinement_nxn_avx2);
    }
#endif  // ARCH_X86_64
#ifdef ARCH_AARCH64
    if (caps & SVT_CPU_FLAGS_NEON) {
        EXPECT_EQ(av2_copy_pred_array_highbd, &av2_copy_pred_array_highbd_neon);
        EXPECT_EQ(av2_bicubic_grad_interpolation_highbd,
                  &av2_bicubic_grad_interpolation_highbd_neon);
    }
#endif  // ARCH_AARCH64
}

#ifdef ARCH_X86_64

static const OptflowFuncs kOptflowFuncs_sse4_1 = {
    av2_copy_pred_array_highbd_sse4_1,
    av2_bicubic_grad_interpolation_highbd_sse4_1,
    av2_opfl_mv_refinement_nxn_sse4_1,
    av2_opfl_mv_refinement_8x8_sse4_1,
    SVT_CPU_FLAGS_SSE4_1};

static const OptflowFuncs kOptflowFuncs_avx2 = {
    av2_copy_pred_array_highbd_avx2,
    av2_bicubic_grad_interpolation_highbd_avx2,
    av2_opfl_mv_refinement_nxn_avx2,
    nullptr,
    SVT_CPU_FLAGS_AVX2};

INSTANTIATE_TEST_SUITE_P(SSE4_1, AvmOptflowRefineTest,
                         ::testing::Values(kOptflowFuncs_sse4_1));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmOptflowRefineTest,
                         ::testing::Values(kOptflowFuncs_avx2));

#if EN_AVX512_SUPPORT
static const OptflowFuncs kOptflowFuncs_avx512 = {
    av2_copy_pred_array_highbd_avx512,
    av2_bicubic_grad_interpolation_highbd_avx512,
    av2_opfl_mv_refinement_nxn_avx512,
    nullptr,
    SVT_CPU_FLAGS_AVX512F};

INSTANTIATE_TEST_SUITE_P(AVX512, AvmOptflowRefineTest,
                         ::testing::Values(kOptflowFuncs_avx512));
#endif

#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
static const OptflowFuncs kOptflowFuncs_neon = {
    av2_copy_pred_array_highbd_neon,
    av2_bicubic_grad_interpolation_highbd_neon,
    av2_opfl_mv_refinement_nxn_c,
    nullptr,
    SVT_CPU_FLAGS_NEON};

INSTANTIATE_TEST_SUITE_P(NEON, AvmOptflowRefineTest,
                         ::testing::Values(kOptflowFuncs_neon));
#endif  // ARCH_AARCH64

}  // namespace
