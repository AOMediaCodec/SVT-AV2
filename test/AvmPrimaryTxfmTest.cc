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
 * @file AvmPrimaryTxfmTest.cc
 *
 * @brief Unit test for the primary transform kernels against the C reference
 * (fwd_txfm_c, inv_txfm_c):
 * - fwd_txfm_neon
 * - inv_txfm_neon
 *
 * Every transform size and every primary type the C supports at that size,
 * with and without DDT, bit depths 8/10/12, lossless, random, sparse and
 * extreme inputs.
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>

#include <chrono>
#include <random>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/idct.h"

namespace {

using FwdTxfmFunc = void (*)(const int16_t *resi, tran_low_t *coeff,
                             int diff_stride, TxfmParam *txfm_param);
using InvTxfmFunc = void (*)(const tran_low_t *input, uint16_t *dest,
                             int stride, const TxfmParam *txfm_param);

struct PrimaryTxfmParam {
    FwdTxfmFunc fwd_func;
    InvTxfmFunc inv_func;
    SvtCpuFlags required;
};

// 1-D types the C kernels implement at each length: all of them up to 16,
// DCT2 and identity at 32, DCT2 only at 64.
static bool type_1d_supported(int type_1d, int size) {
    if (size <= 16)
        return true;
    if (size == 32)
        return type_1d == DCT2 || type_1d == IDT;
    return type_1d == DCT2;
}

static bool fwd_type_supported(TX_SIZE tx_size, int tx_type) {
    return type_1d_supported(g_hor_tx_type[tx_type], tx_size_wide[tx_size]) &&
           type_1d_supported(g_ver_tx_type[tx_type], tx_size_high[tx_size]);
}

// The inverse runs 64-point sizes as 32-point transforms.
static bool inv_type_supported(TX_SIZE tx_size, int tx_type) {
    return type_1d_supported(g_hor_tx_type[tx_type],
                             AVMMIN(32, tx_size_wide[tx_size])) &&
           type_1d_supported(g_ver_tx_type[tx_type],
                             AVMMIN(32, tx_size_high[tx_size]));
}

static double ElapsedNs(std::chrono::steady_clock::time_point t0,
                        std::chrono::steady_clock::time_point t1) {
    return std::chrono::duration<double, std::nano>(t1 - t0).count();
}

static const int kBitDepths[] = {8, 10, 12};
static const int kResiStride = 72;
static const int kDstStride = 80;
static const int kDstRows = 64 + 2;

class AvmPrimaryTxfmTest : public ::testing::TestWithParam<PrimaryTxfmParam> {
  public:
    AvmPrimaryTxfmTest() : gen_(0x5eed), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        // The lossless paths call the Walsh-Hadamard kernels through RTCD.
        svt_aom_setup_common_rtcd_internal(caps);
        svt_aom_setup_rtcd_internal(caps);
    }

  protected:
    int32_t Rand(int32_t lo, int32_t hi) {
        return std::uniform_int_distribution<int32_t>(lo, hi)(gen_);
    }

    // Residual patterns: random within the bit depth, constant and
    // alternating extremes, small values, and the full int16 range.
    void FillResidual(int pattern, int width, int height, int bd) {
        const int max = (1 << bd) - 1;
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                int v;
                switch (pattern) {
                case 0: v = Rand(-max, max); break;
                case 1: v = max; break;
                case 2: v = -max; break;
                case 3: v = ((i + j) & 1) ? max : -max; break;
                case 4: v = Rand(0, 1) ? max : -max; break;
                case 5: v = Rand(-3, 3); break;
                case 6: v = Rand(INT16_MIN, INT16_MAX); break;
                default: v = (i == 0 && j == 0) ? max : 0; break;
                }
                resi_[i * kResiStride + j] = (int16_t)v;
            }
        }
    }

    // Coefficient patterns: dense random beyond the clamp range, sparse
    // top-left blocks of random extent (small eob), a single coefficient,
    // constant and alternating extremes, int32 extremes, all zero, scattered
    // small values and DC only.
    // Returns the number of non-zero coefficients.
    int FillCoeff(int pattern, int width, int height, int bd) {
        const int lim = 1 << (bd + 8);
        const int n = width * height;
        memset(coeff_, 0, sizeof(coeff_));
        switch (pattern) {
        case 0:
            for (int i = 0; i < n; ++i)
                coeff_[i] = Rand(-2 * lim, 2 * lim);
            break;
        case 1: {
            const int rows = Rand(1, height), cols = Rand(1, width);
            for (int i = 0; i < rows; ++i)
                for (int j = 0; j < cols; ++j)
                    coeff_[i * width + j] =
                        Rand(0, 2) ? Rand(-lim / 4, lim / 4) : 0;
            break;
        }
        case 2: coeff_[Rand(0, n - 1)] = Rand(-lim, lim); break;
        case 3:
            for (int i = 0; i < n; ++i)
                coeff_[i] = lim - 1;
            break;
        case 4:
            for (int i = 0; i < n; ++i)
                coeff_[i] = (i & 1) ? lim - 1 : -lim;
            break;
        case 5: {
            static const int32_t kExt[] = {
                INT32_MIN, INT32_MAX, -(1 << 30), 1 << 30, 0, -1, 1};
            for (int i = 0; i < n; ++i)
                coeff_[i] = kExt[Rand(0, 6)];
            break;
        }
        case 6: break;
        case 7:
            for (int i = 0; i < n; ++i)
                coeff_[i] = Rand(0, 7) ? 0 : Rand(-64, 64);
            break;
        default: coeff_[0] = Rand(-lim, lim); break;
        }
        int nz = 0;
        for (int i = 0; i < n; ++i)
            nz += coeff_[i] != 0;
        return nz;
    }

    void RunFwd(const TxfmParam &param, int pattern) {
        const int width = tx_size_wide[param.tx_size];
        const int height = tx_size_high[param.tx_size];
        FillResidual(pattern, width, height, param.bd);
        TxfmParam ref_param = param, tst_param = param;
        memset(ref_out_, 0xA5, sizeof(ref_out_));
        memset(tst_out_, 0x5A, sizeof(tst_out_));
        fwd_txfm_c(resi_, ref_out_, kResiStride, &ref_param);
        p_.fwd_func(resi_, tst_out_, kResiStride, &tst_param);
        // The whole width x height buffer is written, including the entries
        // left behind by the 64-wide re-pack.
        const int n = param.lossless ? 16 : width * height;
        for (int i = 0; i < n; ++i) {
            ASSERT_EQ(ref_out_[i], tst_out_[i])
                << "fwd tx_size " << param.tx_size << " type "
                << param.primary_tx_type << " ddt " << param.use_ddt << " bd "
                << param.bd << " lossless " << param.lossless << " pattern "
                << pattern << " at " << i;
        }
    }

    void RunInv(TxfmParam param, int pattern) {
        const int width = AVMMIN(32, tx_size_wide[param.tx_size]);
        const int height = AVMMIN(32, tx_size_high[param.tx_size]);
        const int nz = FillCoeff(pattern, width, height, param.bd);
        if (param.lossless) {
            // Lossless coefficients come from the Walsh-Hadamard transform.
            for (int i = 0; i < 16; ++i)
                coeff_[i] = Rand(-(1 << (param.bd + 3)), 1 << (param.bd + 3));
            param.eob = Rand(0, 1) ? 1 : 16;
        } else {
            param.eob = AVMMAX(nz, 1);
        }
        // Prediction near both clipping ends, and out-of-range pixels, which
        // show whether the intermediate clamp is kept.
        const int max = (1 << param.bd) - 1;
        const int dst_mode = Rand(0, 3);
        for (int i = 0; i < kDstRows * kDstStride; ++i) {
            const int v = dst_mode == 0   ? Rand(0, max)
                          : dst_mode == 1 ? Rand(0, 3)
                          : dst_mode == 2 ? max - Rand(0, 3)
                                          : Rand(0, UINT16_MAX);
            ref_dst_[i] = tst_dst_[i] = (uint16_t)v;
        }
        memcpy(coeff_copy_, coeff_, sizeof(coeff_));
        TxfmParam ref_param = param, tst_param = param;
        inv_txfm_c(coeff_, ref_dst_ + kDstStride, kDstStride, &ref_param);
        p_.inv_func(coeff_copy_, tst_dst_ + kDstStride, kDstStride, &tst_param);
        for (int i = 0; i < kDstRows * kDstStride; ++i) {
            ASSERT_EQ(ref_dst_[i], tst_dst_[i])
                << "inv tx_size " << param.tx_size << " type "
                << param.primary_tx_type << " ddt " << param.use_ddt << " bd "
                << param.bd << " lossless " << param.lossless << " pattern "
                << pattern << " eob " << param.eob << " at row "
                << i / kDstStride - 1 << " col " << i % kDstStride;
        }
    }

    void RunFwdTest(int iterations) {
        for (int bd : kBitDepths) {
            for (int tx_size = 0; tx_size < TX_SIZES_ALL; ++tx_size) {
                for (int tx_type = 0; tx_type < TX_TYPES; ++tx_type) {
                    if (!fwd_type_supported((TX_SIZE)tx_size, tx_type))
                        continue;
                    for (int ddt = 0; ddt < 2; ++ddt) {
                        TxfmParam param;
                        memset(&param, 0, sizeof(param));
                        param.tx_size = (TX_SIZE)tx_size;
                        param.primary_tx_type = (PRIMARY_TX_TYPE)tx_type;
                        param.use_ddt = ddt;
                        param.bd = bd;
                        for (int pattern = 0; pattern < 8; ++pattern) {
                            const int iters = pattern == 0 ? iterations : 1;
                            for (int it = 0; it < iters; ++it) {
                                RunFwd(param, pattern);
                                if (HasFatalFailure())
                                    return;
                            }
                        }
                    }
                }
            }
            TxfmParam param;
            memset(&param, 0, sizeof(param));
            param.tx_size = TX_4X4;
            param.primary_tx_type = DCT_DCT;
            param.lossless = 1;
            param.bd = bd;
            for (int pattern = 0; pattern < 8; ++pattern) {
                RunFwd(param, pattern);
                if (HasFatalFailure())
                    return;
            }
        }
    }

    void RunInvTest(int iterations) {
        for (int bd : kBitDepths) {
            for (int tx_size = 0; tx_size < TX_SIZES_ALL; ++tx_size) {
                for (int tx_type = 0; tx_type < TX_TYPES; ++tx_type) {
                    if (!inv_type_supported((TX_SIZE)tx_size, tx_type))
                        continue;
                    for (int ddt = 0; ddt < 2; ++ddt) {
                        TxfmParam param;
                        memset(&param, 0, sizeof(param));
                        param.tx_size = (TX_SIZE)tx_size;
                        param.primary_tx_type = (PRIMARY_TX_TYPE)tx_type;
                        param.use_ddt = ddt;
                        param.bd = bd;
                        for (int pattern = 0; pattern < 9; ++pattern) {
                            const int iters =
                                (pattern <= 2 || pattern == 7) ? iterations : 1;
                            for (int it = 0; it < iters; ++it) {
                                RunInv(param, pattern);
                                if (HasFatalFailure())
                                    return;
                            }
                        }
                    }
                }
            }
            TxfmParam param;
            memset(&param, 0, sizeof(param));
            param.tx_size = TX_4X4;
            param.primary_tx_type = DCT_DCT;
            param.lossless = 1;
            param.bd = bd;
            for (int it = 0; it < 4 * iterations; ++it) {
                RunInv(param, 0);
                if (HasFatalFailure())
                    return;
            }
        }
    }

    // Time per call of C and the tested kernel (best of 5 runs), DCT_DCT,
    // 10-bit, dense input for the forward, top-left quarter non-zero for the
    // inverse.
    void RunSpeedTest() {
        for (int tx_size = 0; tx_size < TX_SIZES_ALL; ++tx_size) {
            const int width = tx_size_wide[tx_size];
            const int height = tx_size_high[tx_size];
            const int iters = AVMMAX(2000, (1 << 21) / (width * height));
            TxfmParam param;
            memset(&param, 0, sizeof(param));
            param.tx_size = (TX_SIZE)tx_size;
            param.primary_tx_type = DCT_DCT;
            param.bd = 10;
            FillResidual(0, width, height, param.bd);
            const int iw = AVMMIN(32, width), ih = AVMMIN(32, height);
            memset(coeff_, 0, sizeof(coeff_));
            for (int i = 0; i < AVMMAX(1, ih / 2); ++i)
                for (int j = 0; j < AVMMAX(1, iw / 2); ++j)
                    coeff_[i * iw + j] = Rand(-200, 200);
            for (int i = 0; i < kDstRows * kDstStride; ++i)
                ref_dst_[i] = (uint16_t)Rand(0, 1023);
            double t_fwd[2] = {1e30, 1e30}, t_inv[2] = {1e30, 1e30};
            for (int run = 0; run < 5; ++run) {
                for (int k = 0; k < 2; ++k) {
                    const FwdTxfmFunc fwd = k ? p_.fwd_func : fwd_txfm_c;
                    const InvTxfmFunc inv = k ? p_.inv_func : inv_txfm_c;
                    auto t0 = std::chrono::steady_clock::now();
                    for (int i = 0; i < iters; ++i)
                        fwd(resi_, ref_out_, kResiStride, &param);
                    auto t1 = std::chrono::steady_clock::now();
                    t_fwd[k] = AVMMIN(t_fwd[k], ElapsedNs(t0, t1) / iters);
                    t0 = std::chrono::steady_clock::now();
                    for (int i = 0; i < iters; ++i)
                        inv(coeff_, ref_dst_ + kDstStride, kDstStride, &param);
                    t1 = std::chrono::steady_clock::now();
                    t_inv[k] = AVMMIN(t_inv[k], ElapsedNs(t0, t1) / iters);
                }
            }
            printf(
                "%2dx%-2d fwd C %8.1f ns  SIMD %8.1f ns  x%5.2f | "
                "inv C %8.1f ns  SIMD %8.1f ns  x%5.2f\n",
                width,
                height,
                t_fwd[0],
                t_fwd[1],
                t_fwd[0] / t_fwd[1],
                t_inv[0],
                t_inv[1],
                t_inv[0] / t_inv[1]);
        }
    }

    std::mt19937 gen_;
    PrimaryTxfmParam p_;
    int16_t resi_[64 * kResiStride];
    tran_low_t ref_out_[64 * 64];
    tran_low_t tst_out_[64 * 64];
    tran_low_t coeff_[32 * 32];
    tran_low_t coeff_copy_[32 * 32];
    uint16_t ref_dst_[kDstRows * kDstStride];
    uint16_t tst_dst_[kDstRows * kDstStride];
};

TEST_P(AvmPrimaryTxfmTest, FwdMatchesC) {
    RunFwdTest(8);
}

TEST_P(AvmPrimaryTxfmTest, InvMatchesC) {
    RunInvTest(8);
}

TEST_P(AvmPrimaryTxfmTest, DISABLED_Speed) {
    RunSpeedTest();
}

#if ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, AvmPrimaryTxfmTest,
    ::testing::Values(PrimaryTxfmParam{
        fwd_txfm_neon, inv_txfm_neon, SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
