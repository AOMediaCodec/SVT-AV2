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

/*
 * Bit-exactness of the SIMD kernels on the AVM transform-type / cross-chroma
 * search path against their C twins, and the dispatch-table entries that
 * select them:
 * - av2_fwd_cross_chroma_tx_block_avx2
 * - av2_highbd_block_error_{sse2,avx2}
 * - avm_highbd_quantize_b_{sse2,avx2}
 * - avm_sum_squares_2d_i16_{sse2,avx2}
 * - avm_sum_sse_2d_i16_{sse2,avx2}
 * - avm_sum_squares_i32_avx2
 * - av2_highbd_dr_prediction_z1_avx2 / _z3_avx2, the directional predictors the
 *   chroma intra path reaches through highbd_second_dr_predictor
 * Each kernel runs over its legal input space (every TX size, every CCTX type,
 * 8/10/12 bit, real AV2 quantizer tables) with deterministic random data and
 * must match the C result exactly.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "av2/common/idct.h"
#include "av2/common/scan.h"
#include "av2/encoder/av2_quantize.h"
#include "random.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

const int kBitDepths[] = {8, 10, 12};
const int kIterations = 20;

template <typename T>
T *alloc_aligned(size_t n) {
    return reinterpret_cast<T *>(svt_aom_memalign(64, n * sizeof(T)));
}

// Every kernel test carries the CPU feature it needs and skips otherwise.
template <typename Fn>
struct KernelParam {
    Fn fn;
    SvtCpuFlags required;
};

template <typename Fn>
class KernelTest : public ::testing::TestWithParam<KernelParam<Fn>> {
  protected:
    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & this->GetParam().required) != this->GetParam().required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }
};

// ---------------------------------------------------------------------------
// av2_fwd_cross_chroma_tx_block
// ---------------------------------------------------------------------------
using CctxFwdFn = void (*)(tran_low_t *coeff_c1, tran_low_t *coeff_c2,
                           TX_SIZE tx_size, CctxType cctx_type, int bd);
using AvmCctxFwdTest = KernelTest<CctxFwdFn>;

TEST_P(AvmCctxFwdTest, MatchesC) {
    tran_low_t *ref_c1 = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *ref_c2 = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *tst_c1 = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *tst_c2 = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    for (int bd : kBitDepths) {
        // Primary-transform output lies within +-(1 << (7 + bd)).
        SVTRandom rnd(8 + bd, true);
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            const TX_SIZE tx_size = static_cast<TX_SIZE>(tx);
            const int n = av2_get_max_eob(tx_size);
            for (int cctx = CCTX_NONE; cctx < CCTX_TYPES; ++cctx) {
                for (int it = 0; it < kIterations; ++it) {
                    for (int i = 0; i < n; ++i) {
                        ref_c1[i] = rnd.random();
                        ref_c2[i] = rnd.random();
                    }
                    memcpy(tst_c1, ref_c1, sizeof(tran_low_t) * n);
                    memcpy(tst_c2, ref_c2, sizeof(tran_low_t) * n);
                    av2_fwd_cross_chroma_tx_block_c(ref_c1,
                                                    ref_c2,
                                                    tx_size,
                                                    static_cast<CctxType>(cctx),
                                                    bd);
                    GetParam().fn(tst_c1,
                                  tst_c2,
                                  tx_size,
                                  static_cast<CctxType>(cctx),
                                  bd);
                    ASSERT_EQ(0, memcmp(ref_c1, tst_c1, sizeof(tran_low_t) * n))
                        << "c1 mismatch tx_size " << tx << " cctx " << cctx
                        << " bd " << bd;
                    ASSERT_EQ(0, memcmp(ref_c2, tst_c2, sizeof(tran_low_t) * n))
                        << "c2 mismatch tx_size " << tx << " cctx " << cctx
                        << " bd " << bd;
                }
            }
        }
    }
    svt_aom_free(ref_c1);
    svt_aom_free(ref_c2);
    svt_aom_free(tst_c1);
    svt_aom_free(tst_c2);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmCctxFwdTest);

// ---------------------------------------------------------------------------
// av2_highbd_block_error
// ---------------------------------------------------------------------------
using BlockErrorFn = int64_t (*)(const tran_low_t *coeff,
                                 const tran_low_t *dqcoeff, intptr_t block_size,
                                 int64_t *ssz, int bd);
using AvmHighbdBlockErrorTest = KernelTest<BlockErrorFn>;

TEST_P(AvmHighbdBlockErrorTest, MatchesC) {
    tran_low_t *coeff = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *dqcoeff = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    for (int bd : kBitDepths) {
        SVTRandom rnd(8 + bd, true);
        for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
            // The search passes the coefficient count of the TX size.
            const intptr_t block_size =
                av2_get_max_eob(static_cast<TX_SIZE>(tx));
            for (int it = 0; it < kIterations; ++it) {
                for (intptr_t j = 0; j < block_size; ++j) {
                    coeff[j] = rnd.random();
                    // dqcoeff is a dequantised copy: same sign, close value.
                    dqcoeff[j] = (it & 1) ? rnd.random() : coeff[j] - (j % 7);
                }
                int64_t ref_ssz = 0, tst_ssz = 0;
                const int64_t ref = av2_highbd_block_error_c(
                    coeff, dqcoeff, block_size, &ref_ssz, bd);
                const int64_t tst =
                    GetParam().fn(coeff, dqcoeff, block_size, &tst_ssz, bd);
                ASSERT_EQ(ref, tst)
                    << "error mismatch tx_size " << tx << " bd " << bd;
                ASSERT_EQ(ref_ssz, tst_ssz)
                    << "ssz mismatch tx_size " << tx << " bd " << bd;
            }
        }
    }
    svt_aom_free(coeff);
    svt_aom_free(dqcoeff);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdBlockErrorTest);

// ---------------------------------------------------------------------------
// avm_sum_squares_2d_i16 / avm_sum_sse_2d_i16
// The callers pass the residual (src_diff, |diff| < 2^bd) and the visible block
// dimensions, multiples of 4 up to the 64x64 transform; the SIMD falls back to
// C for other sizes, so those are covered too. The 4x4 kernels accumulate in
// 32 bits, which is exact for the residual range and not for arbitrary int16.
// ---------------------------------------------------------------------------
const int kMaxDim = 64;
const int kMaxStride = kMaxDim + 32;

using SumSquares2dFn = uint64_t (*)(const int16_t *src, int stride, int width,
                                    int height);
using AvmSumSquares2dTest = KernelTest<SumSquares2dFn>;

TEST_P(AvmSumSquares2dTest, MatchesC) {
    int16_t *src = alloc_aligned<int16_t>(kMaxDim * kMaxStride);
    SVTRandom stride_rnd(0, 8);
    for (int bd : kBitDepths) {
        SVTRandom rnd(bd + 1, true);
        for (int it = 0; it < kIterations; ++it) {
            for (int i = 0; i < kMaxDim * kMaxStride; ++i)
                src[i] = static_cast<int16_t>(rnd.random());
            for (int w = 1; w <= kMaxDim; ++w) {
                for (int h = 1; h <= kMaxDim; ++h) {
                    const int stride = w + 4 * stride_rnd.random();
                    const uint64_t ref =
                        avm_sum_squares_2d_i16_c(src, stride, w, h);
                    const uint64_t tst = GetParam().fn(src, stride, w, h);
                    ASSERT_EQ(ref, tst)
                        << "mismatch " << w << "x" << h << " stride " << stride;
                }
            }
        }
    }
    svt_aom_free(src);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmSumSquares2dTest);

using SumSse2dFn = uint64_t (*)(const int16_t *src, int stride, int width,
                                int height, int *sum);
using AvmSumSse2dTest = KernelTest<SumSse2dFn>;

TEST_P(AvmSumSse2dTest, MatchesC) {
    int16_t *src = alloc_aligned<int16_t>(kMaxDim * kMaxStride);
    SVTRandom stride_rnd(0, 8);
    for (int bd : kBitDepths) {
        SVTRandom rnd(bd + 1, true);
        for (int it = 0; it < kIterations; ++it) {
            for (int i = 0; i < kMaxDim * kMaxStride; ++i)
                src[i] = static_cast<int16_t>(rnd.random());
            for (int w = 1; w <= kMaxDim; ++w) {
                for (int h = 1; h <= kMaxDim; ++h) {
                    const int stride = w + 4 * stride_rnd.random();
                    int ref_sum = 0, tst_sum = 0;
                    const uint64_t ref =
                        avm_sum_sse_2d_i16_c(src, stride, w, h, &ref_sum);
                    const uint64_t tst =
                        GetParam().fn(src, stride, w, h, &tst_sum);
                    ASSERT_EQ(ref, tst) << "sse mismatch " << w << "x" << h
                                        << " stride " << stride;
                    ASSERT_EQ(ref_sum, tst_sum) << "sum mismatch " << w << "x"
                                                << h << " stride " << stride;
                }
            }
        }
    }
    svt_aom_free(src);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmSumSse2dTest);

// ---------------------------------------------------------------------------
// avm_sum_squares_i32: the CCTX search passes the coefficient count of the TX
// size (a multiple of 16, which the AVX2 kernel asserts).
// ---------------------------------------------------------------------------
using SumSquaresI32Fn = uint64_t (*)(const int32_t *src, int32_t n);
using AvmSumSquaresI32Test = KernelTest<SumSquaresI32Fn>;

TEST_P(AvmSumSquaresI32Test, MatchesC) {
    int32_t *src = alloc_aligned<int32_t>(MAX_TX_SQUARE);
    for (int bd : kBitDepths) {
        // Dequantised coefficients stay within the primary-transform range.
        SVTRandom rnd(8 + bd, true);
        for (int it = 0; it < kIterations; ++it) {
            for (int i = 0; i < MAX_TX_SQUARE; ++i)
                src[i] = rnd.random();
            for (int32_t n = 16; n <= MAX_TX_SQUARE; n += 16) {
                const uint64_t ref = avm_sum_squares_i32_c(src, n);
                const uint64_t tst = GetParam().fn(src, n);
                ASSERT_EQ(ref, tst) << "mismatch n " << n << " bd " << bd;
            }
        }
    }
    svt_aom_free(src);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmSumSquaresI32Test);

// ---------------------------------------------------------------------------
// avm_highbd_quantize_b, on the real AV2 quantizer tables at every TX size
// ---------------------------------------------------------------------------
using QuantizeBFn = void (*)(
    int use_tcq_deadzone_boost, const tran_low_t *coeff_ptr, intptr_t n_coeffs,
    const int32_t *zbin_ptr, const int32_t *round_ptr, const int32_t *quant_ptr,
    const int32_t *quant_shift_ptr, tran_low_t *qcoeff_ptr,
    tran_low_t *dqcoeff_ptr, const int32_t *dequant_ptr, uint16_t *eob_ptr,
    const int16_t *scan, const int16_t *iscan, const int log_scale);
using AvmHighbdQuantizeBTest = KernelTest<QuantizeBFn>;

static int max_qindex(int bd) {
    return bd == 8 ? MAXQ_8_BITS : bd == 10 ? MAXQ_10_BITS : MAXQ;
}

TEST_P(AvmHighbdQuantizeBTest, MatchesC) {
    QUANTS *quants = alloc_aligned<QUANTS>(1);
    Dequants *deq = alloc_aligned<Dequants>(1);
    tran_low_t *coeff = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *ref_q = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *ref_dq = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *tst_q = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    tran_low_t *tst_dq = alloc_aligned<tran_low_t>(MAX_TX_SQUARE);
    for (int bd : kBitDepths) {
        av2_build_quantizer(static_cast<avm_bit_depth_t>(bd),
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            quants,
                            deq);
        const int qmax = max_qindex(bd);
        // Two residual ranges: full range, and small so the zero-bin and the
        // eob search both see real work. Built once so every iteration draws
        // fresh data.
        SVTRandom rnd_full(8 + bd, true);
        SVTRandom rnd_small(4 + bd, true);
        const int qindices[] = {0, 1, 8, 64, 128, 180, 220, qmax - 1, qmax};
        for (int q : qindices) {
            for (int tx = 0; tx < TX_SIZES_ALL; ++tx) {
                const TX_SIZE tx_size = static_cast<TX_SIZE>(tx);
                const intptr_t n = av2_get_max_eob(tx_size);
                const int log_scale = av2_get_tx_scale(tx_size);
                const SCAN_ORDER *so = &av2_scan_orders[tx_size][DCT_DCT];
                for (int it = 0; it < kIterations; ++it) {
                    SVTRandom &rnd = (it & 1) ? rnd_full : rnd_small;
                    for (intptr_t i = 0; i < n; ++i)
                        coeff[i] = rnd.random();
                    for (int boost = 0; boost <= 1; ++boost) {
                        uint16_t ref_eob = 0xffff, tst_eob = 0xffff;
                        avm_highbd_quantize_b_c(boost,
                                                coeff,
                                                n,
                                                quants->y_zbin[q],
                                                quants->y_round[q],
                                                quants->y_quant[q],
                                                quants->y_quant_shift[q],
                                                ref_q,
                                                ref_dq,
                                                deq->y_dequant_QTX[q],
                                                &ref_eob,
                                                so->scan,
                                                so->iscan,
                                                log_scale);
                        GetParam().fn(boost,
                                      coeff,
                                      n,
                                      quants->y_zbin[q],
                                      quants->y_round[q],
                                      quants->y_quant[q],
                                      quants->y_quant_shift[q],
                                      tst_q,
                                      tst_dq,
                                      deq->y_dequant_QTX[q],
                                      &tst_eob,
                                      so->scan,
                                      so->iscan,
                                      log_scale);
                        ASSERT_EQ(ref_eob, tst_eob)
                            << "eob mismatch bd " << bd << " q " << q
                            << " tx_size " << tx;
                        ASSERT_EQ(0,
                                  memcmp(ref_q, tst_q, sizeof(tran_low_t) * n))
                            << "qcoeff mismatch bd " << bd << " q " << q
                            << " tx_size " << tx;
                        ASSERT_EQ(
                            0, memcmp(ref_dq, tst_dq, sizeof(tran_low_t) * n))
                            << "dqcoeff mismatch bd " << bd << " q " << q
                            << " tx_size " << tx;
                    }
                }
            }
        }
    }
    svt_aom_free(quants);
    svt_aom_free(deq);
    svt_aom_free(coeff);
    svt_aom_free(ref_q);
    svt_aom_free(ref_dq);
    svt_aom_free(tst_q);
    svt_aom_free(tst_dq);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdQuantizeBTest);

// ---------------------------------------------------------------------------
// Dispatch table: the pointers the search path calls must point at these
// kernels, or the port is not live.
// ---------------------------------------------------------------------------
TEST(AvmTxSearchKernelsDispatch, FollowsCpuFlags) {
    svt_aom_setup_common_rtcd_internal(0);
    EXPECT_EQ(av2_fwd_cross_chroma_tx_block, &av2_fwd_cross_chroma_tx_block_c);
    EXPECT_EQ(av2_highbd_block_error, &av2_highbd_block_error_c);
    EXPECT_EQ(avm_highbd_quantize_b, &avm_highbd_quantize_b_c);
    EXPECT_EQ(avm_sum_squares_2d_i16, &avm_sum_squares_2d_i16_c);
    EXPECT_EQ(avm_sum_squares_i32, &avm_sum_squares_i32_c);
    EXPECT_EQ(avm_sum_sse_2d_i16, &avm_sum_sse_2d_i16_c);

    const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
    svt_aom_setup_common_rtcd_internal(caps);
#ifdef ARCH_X86_64
    if ((caps & SVT_CPU_FLAGS_SSE2) && !(caps & SVT_CPU_FLAGS_AVX2)) {
        EXPECT_EQ(av2_highbd_block_error, &av2_highbd_block_error_sse2);
        EXPECT_EQ(avm_highbd_quantize_b, &avm_highbd_quantize_b_sse2);
        EXPECT_EQ(avm_sum_squares_2d_i16, &avm_sum_squares_2d_i16_sse2);
        EXPECT_EQ(avm_sum_sse_2d_i16, &avm_sum_sse_2d_i16_sse2);
    }
    if (caps & SVT_CPU_FLAGS_AVX2) {
        EXPECT_EQ(av2_fwd_cross_chroma_tx_block,
                  &av2_fwd_cross_chroma_tx_block_avx2);
        EXPECT_EQ(av2_highbd_block_error, &av2_highbd_block_error_avx2);
        EXPECT_EQ(avm_highbd_quantize_b, &avm_highbd_quantize_b_avx2);
        EXPECT_EQ(avm_sum_squares_2d_i16, &avm_sum_squares_2d_i16_avx2);
        EXPECT_EQ(avm_sum_squares_i32, &avm_sum_squares_i32_avx2);
        EXPECT_EQ(avm_sum_sse_2d_i16, &avm_sum_sse_2d_i16_avx2);
    }
#endif  // ARCH_X86_64
}

// ---------------------------------------------------------------------------
// av2_highbd_dr_prediction_z1 / _z3, over the parameter space the IBP second
// predictor uses: one of dx, dy is 1 and the other comes from
// dr_intra_derivative, mrl_index is 0, and the block is a transform size.
// recon_intra.c called the C versions here while the primary predictor already
// ran AVX2, so these are the shapes that had never been compared.
// ---------------------------------------------------------------------------
using DrPredFn = void (*)(uint16_t *dst, ptrdiff_t stride, int bw, int bh,
                          const uint16_t *above, const uint16_t *left, int dx,
                          int dy, int bd, int mrl_index);
using AvmIbpDrPredZ1Test = KernelTest<DrPredFn>;
using AvmIbpDrPredZ3Test = KernelTest<DrPredFn>;

// The derivatives the second predictor can pass, from dr_intra_derivative for
// the angles it accepts (0 < angle < 90 and 180 < angle < 270).
static const int kDerivatives[] = {1023, 547, 372, 273, 215, 178, 151, 132, 116,
                                   102,  90,  80,  71,  64,  57,  51,  45,  40,
                                   35,   31,  27,  23,  19,  15,  11,  7,   3};
static const int kDims[] = {4, 8, 16, 32, 64};
static const int kEdge = 2 * 64 + 32;

static void run_dr_pred(DrPredFn tst, bool z1) {
    uint16_t *above_buf = alloc_aligned<uint16_t>(kEdge);
    uint16_t *left_buf = alloc_aligned<uint16_t>(kEdge);
    uint16_t *ref = alloc_aligned<uint16_t>(64 * 64);
    uint16_t *tstbuf = alloc_aligned<uint16_t>(64 * 64);
    for (int bd : kBitDepths) {
        SVTRandom rnd(bd, false);
        for (int i = 0; i < kEdge; ++i) {
            above_buf[i] = static_cast<uint16_t>(rnd.random());
            left_buf[i] = static_cast<uint16_t>(rnd.random());
        }
        for (int bw : kDims) {
            for (int bh : kDims) {
                for (int d : kDerivatives) {
                    const int dx = z1 ? d : 1;
                    const int dy = z1 ? 1 : d;
                    memset(ref, 0, sizeof(uint16_t) * 64 * 64);
                    memset(tstbuf, 0, sizeof(uint16_t) * 64 * 64);
                    if (z1) {
                        av2_highbd_dr_prediction_z1_c(ref,
                                                      bw,
                                                      bw,
                                                      bh,
                                                      above_buf,
                                                      left_buf,
                                                      dx,
                                                      dy,
                                                      bd,
                                                      0);
                        tst(tstbuf,
                            bw,
                            bw,
                            bh,
                            above_buf,
                            left_buf,
                            dx,
                            dy,
                            bd,
                            0);
                    } else {
                        av2_highbd_dr_prediction_z3_c(ref,
                                                      bw,
                                                      bw,
                                                      bh,
                                                      above_buf,
                                                      left_buf,
                                                      dx,
                                                      dy,
                                                      bd,
                                                      0);
                        tst(tstbuf,
                            bw,
                            bw,
                            bh,
                            above_buf,
                            left_buf,
                            dx,
                            dy,
                            bd,
                            0);
                    }
                    ASSERT_EQ(0,
                              memcmp(ref, tstbuf, sizeof(uint16_t) * bw * bh))
                        << (z1 ? "z1" : "z3") << " mismatch " << bw << "x" << bh
                        << " d " << d << " bd " << bd;
                }
            }
        }
    }
    svt_aom_free(above_buf);
    svt_aom_free(left_buf);
    svt_aom_free(ref);
    svt_aom_free(tstbuf);
}

TEST_P(AvmIbpDrPredZ1Test, MatchesC) {
    run_dr_pred(GetParam().fn, true);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmIbpDrPredZ1Test);

TEST_P(AvmIbpDrPredZ3Test, MatchesC) {
    run_dr_pred(GetParam().fn, false);
}
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmIbpDrPredZ3Test);

#ifdef ARCH_X86_64

INSTANTIATE_TEST_SUITE_P(AVX2, AvmCctxFwdTest,
                         ::testing::Values(KernelParam<CctxFwdFn>{
                             av2_fwd_cross_chroma_tx_block_avx2,
                             SVT_CPU_FLAGS_AVX2}));

INSTANTIATE_TEST_SUITE_P(SSE2, AvmHighbdBlockErrorTest,
                         ::testing::Values(KernelParam<BlockErrorFn>{
                             av2_highbd_block_error_sse2, SVT_CPU_FLAGS_SSE2}));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmHighbdBlockErrorTest,
                         ::testing::Values(KernelParam<BlockErrorFn>{
                             av2_highbd_block_error_avx2, SVT_CPU_FLAGS_AVX2}));

INSTANTIATE_TEST_SUITE_P(SSE2, AvmSumSquares2dTest,
                         ::testing::Values(KernelParam<SumSquares2dFn>{
                             avm_sum_squares_2d_i16_sse2, SVT_CPU_FLAGS_SSE2}));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmSumSquares2dTest,
                         ::testing::Values(KernelParam<SumSquares2dFn>{
                             avm_sum_squares_2d_i16_avx2, SVT_CPU_FLAGS_AVX2}));

INSTANTIATE_TEST_SUITE_P(SSE2, AvmSumSse2dTest,
                         ::testing::Values(KernelParam<SumSse2dFn>{
                             avm_sum_sse_2d_i16_sse2, SVT_CPU_FLAGS_SSE2}));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmSumSse2dTest,
                         ::testing::Values(KernelParam<SumSse2dFn>{
                             avm_sum_sse_2d_i16_avx2, SVT_CPU_FLAGS_AVX2}));

INSTANTIATE_TEST_SUITE_P(AVX2, AvmIbpDrPredZ1Test,
                         ::testing::Values(KernelParam<DrPredFn>{
                             av2_highbd_dr_prediction_z1_avx2,
                             SVT_CPU_FLAGS_AVX2}));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmIbpDrPredZ3Test,
                         ::testing::Values(KernelParam<DrPredFn>{
                             av2_highbd_dr_prediction_z3_avx2,
                             SVT_CPU_FLAGS_AVX2}));

INSTANTIATE_TEST_SUITE_P(AVX2, AvmSumSquaresI32Test,
                         ::testing::Values(KernelParam<SumSquaresI32Fn>{
                             avm_sum_squares_i32_avx2, SVT_CPU_FLAGS_AVX2}));

INSTANTIATE_TEST_SUITE_P(SSE2, AvmHighbdQuantizeBTest,
                         ::testing::Values(KernelParam<QuantizeBFn>{
                             avm_highbd_quantize_b_sse2, SVT_CPU_FLAGS_SSE2}));
INSTANTIATE_TEST_SUITE_P(AVX2, AvmHighbdQuantizeBTest,
                         ::testing::Values(KernelParam<QuantizeBFn>{
                             avm_highbd_quantize_b_avx2, SVT_CPU_FLAGS_AVX2}));

#endif  // ARCH_X86_64

}  // namespace
