/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tuple>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/av2_txfm.h"
#include "av2/common/blockd.h"
#include "av2/common/common_data.h"
#include "random.h"
#include "svt_time.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;

namespace {

typedef void (*FwdTxfm2dFunc)(const int16_t *resi, tran_low_t *coeff,
                              int diff_stride, TxfmParam *txfm_param);

typedef std::tuple<uint64_t, FwdTxfm2dFunc, int> FwdTxfm2dParam;

const int kMaxStride = 2 * MAX_TX_SIZE;
const int kResiBufSize = MAX_TX_SIZE * kMaxStride;
const int kNumPatterns = 5;

class AvmFwdTxfm2dTest : public ::testing::TestWithParam<FwdTxfm2dParam> {
  public:
    AvmFwdTxfm2dTest()
        : required_(TEST_GET_PARAM(0)),
          test_func_(TEST_GET_PARAM(1)),
          bd_(TEST_GET_PARAM(2)),
          rnd_(0, 0x7fffffff) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & required_) != required_)
            GTEST_SKIP() << "instruction set not supported by the CPU";
        svt_aom_setup_rtcd_internal(caps);
    }

  protected:
    static bool is_valid_combo(TX_SIZE tx_size,
                               PRIMARY_TX_TYPE primary_tx_type) {
        const int w = tx_size_wide[tx_size];
        const int h = tx_size_high[tx_size];
        const int row_1d = g_hor_tx_type[primary_tx_type];
        const int col_1d = g_ver_tx_type[primary_tx_type];
        if (w == 64 && row_1d != DCT2)
            return false;
        if (h == 64 && col_1d != DCT2)
            return false;
        if (w == 32 && row_1d != DCT2 && row_1d != IDT)
            return false;
        if (h == 32 && col_1d != DCT2 && col_1d != IDT)
            return false;
        return true;
    }

    void fill_residual(int pattern, int stride, int16_t *resi) {
        const int max_val = (1 << bd_) - 1;
        const int sign = (rnd_.random() & 1) ? 1 : -1;
        for (int i = 0; i < kResiBufSize; ++i) {
            const int r = i / stride;
            const int c = i % stride;
            int v;
            switch (pattern) {
            case 2: v = sign * max_val; break;
            case 3: v = ((r + c) & 1) ? max_val : -max_val; break;
            case 4: v = (rnd_.random() & 1) ? 0 : rnd_.random() % 17 - 8; break;
            default: v = rnd_.random() % (2 * max_val + 1) - max_val; break;
            }
            resi[i] = static_cast<int16_t>(v);
        }
    }

    void set_txfm_param(TX_SIZE tx_size, PRIMARY_TX_TYPE primary_tx_type,
                        int use_ddt, TxfmParam *param) const {
        memset(param, 0, sizeof(*param));
        param->primary_tx_type = primary_tx_type;
        param->tx_size = tx_size;
        param->bd = bd_;
        param->lossless = 0;
        param->use_ddt = use_ddt;
        param->is_inter = use_ddt;
    }

    void run_match_test() {
        DECLARE_ALIGNED(64, int16_t, resi[kResiBufSize]);
        DECLARE_ALIGNED(64, tran_low_t, coeff_ref[MAX_TX_SQUARE]);
        DECLARE_ALIGNED(64, tran_low_t, coeff_tst[MAX_TX_SQUARE]);
        for (int tx_size = 0; tx_size < TX_SIZES_ALL; ++tx_size) {
            const int cols = tx_size_wide[tx_size];
            const int num_coeffs = av2_get_max_eob((TX_SIZE)tx_size);
            const int strides[2] = {cols, kMaxStride};
            for (int tx_type = 0; tx_type < PRIMARY_TX_TYPES; ++tx_type) {
                if (!is_valid_combo((TX_SIZE)tx_size, (PRIMARY_TX_TYPE)tx_type))
                    continue;
                for (int use_ddt = 0; use_ddt < 2; ++use_ddt) {
                    for (int s = 0; s < 2; ++s) {
                        for (int pattern = 0; pattern < kNumPatterns;
                             ++pattern) {
                            fill_residual(pattern, strides[s], resi);
                            for (int i = 0; i < MAX_TX_SQUARE; ++i)
                                coeff_ref[i] = coeff_tst[i] = rnd_.random();
                            TxfmParam param;
                            set_txfm_param((TX_SIZE)tx_size,
                                           (PRIMARY_TX_TYPE)tx_type,
                                           use_ddt,
                                           &param);

                            fwd_txfm_c(resi, coeff_ref, strides[s], &param);
                            test_func_(resi, coeff_tst, strides[s], &param);

                            for (int i = 0; i < num_coeffs; ++i) {
                                ASSERT_EQ(coeff_ref[i], coeff_tst[i])
                                    << "tx_size=" << tx_size
                                    << " tx_type=" << tx_type << " bd=" << bd_
                                    << " use_ddt=" << use_ddt
                                    << " stride=" << strides[s]
                                    << " pattern=" << pattern << " pos=" << i;
                            }
                        }
                    }
                }
            }
        }
    }

    void run_lossless_test() {
        DECLARE_ALIGNED(64, int16_t, resi[kResiBufSize]);
        DECLARE_ALIGNED(64, tran_low_t, coeff_ref[MAX_TX_SQUARE]);
        DECLARE_ALIGNED(64, tran_low_t, coeff_tst[MAX_TX_SQUARE]);
        const int num_coeffs = av2_get_max_eob(TX_4X4);
        const int strides[2] = {tx_size_wide[TX_4X4], kMaxStride};
        for (int s = 0; s < 2; ++s) {
            for (int pattern = 0; pattern < kNumPatterns; ++pattern) {
                fill_residual(pattern, strides[s], resi);
                for (int i = 0; i < MAX_TX_SQUARE; ++i)
                    coeff_ref[i] = coeff_tst[i] = rnd_.random();
                TxfmParam param;
                set_txfm_param(TX_4X4, DCT_DCT, 0, &param);
                param.lossless = 1;

                fwd_txfm_c(resi, coeff_ref, strides[s], &param);
                test_func_(resi, coeff_tst, strides[s], &param);

                for (int i = 0; i < num_coeffs; ++i) {
                    ASSERT_EQ(coeff_ref[i], coeff_tst[i])
                        << "bd=" << bd_ << " stride=" << strides[s]
                        << " pattern=" << pattern << " pos=" << i;
                }
            }
        }
    }

    void run_speed_test() {
        DECLARE_ALIGNED(64, int16_t, resi[kResiBufSize]);
        DECLARE_ALIGNED(64, tran_low_t, coeff[MAX_TX_SQUARE]);
        for (int tx_size = 0; tx_size < TX_SIZES_ALL; ++tx_size) {
            const int cols = tx_size_wide[tx_size];
            const int rows = tx_size_high[tx_size];
            fill_residual(0, cols, resi);
            TxfmParam param;
            set_txfm_param((TX_SIZE)tx_size, DCT_DCT, 0, &param);
            const int num_loops = (1 << 22) / (cols * rows);

            uint64_t start_s, start_us, mid_s, mid_us, end_s, end_us;
            svt_av2_get_time(&start_s, &start_us);
            for (int i = 0; i < num_loops; ++i)
                fwd_txfm_c(resi, coeff, cols, &param);
            svt_av2_get_time(&mid_s, &mid_us);
            for (int i = 0; i < num_loops; ++i)
                test_func_(resi, coeff, cols, &param);
            svt_av2_get_time(&end_s, &end_us);
            const double time_c = svt_av2_compute_overall_elapsed_time_ms(
                start_s, start_us, mid_s, mid_us);
            const double time_simd = svt_av2_compute_overall_elapsed_time_ms(
                mid_s, mid_us, end_s, end_us);

            printf(
                "bd[%2d] \t tx_size[%2d] (%2dx%2d) \t c_time=%.2f ms \t "
                "simd_time=%.2f ms \t gain=%.2f\n",
                bd_,
                tx_size,
                cols,
                rows,
                time_c,
                time_simd,
                time_c / time_simd);
        }
    }

    const uint64_t required_;
    const FwdTxfm2dFunc test_func_;
    const int bd_;
    SVTRandom rnd_;
};

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmFwdTxfm2dTest);

TEST_P(AvmFwdTxfm2dTest, MatchTest) {
    run_match_test();
}

TEST_P(AvmFwdTxfm2dTest, LosslessTest) {
    run_lossless_test();
}

TEST_P(AvmFwdTxfm2dTest, DISABLED_SpeedTest) {
    run_speed_test();
}

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, AvmFwdTxfm2dTest,
    ::testing::Combine(::testing::Values((uint64_t)SVT_CPU_FLAGS_AVX2),
                       ::testing::Values(fwd_txfm_avx2),
                       ::testing::Values(8, 10, 12)));

#if EN_AVX512_SUPPORT
INSTANTIATE_TEST_SUITE_P(
    AVX512, AvmFwdTxfm2dTest,
    ::testing::Combine(::testing::Values((uint64_t)SVT_CPU_FLAGS_AVX512F),
                       ::testing::Values(fwd_txfm_avx512),
                       ::testing::Values(8, 10, 12)));
#endif  // EN_AVX512_SUPPORT
#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, AvmFwdTxfm2dTest,
    ::testing::Combine(::testing::Values((uint64_t)SVT_CPU_FLAGS_NEON),
                       ::testing::Values(fwd_txfm_neon),
                       ::testing::Values(8, 10)));

#if HAVE_NEON_RDM
INSTANTIATE_TEST_SUITE_P(
    NEON_RDM, AvmFwdTxfm2dTest,
    ::testing::Combine(::testing::Values((uint64_t)SVT_CPU_FLAGS_NEON_RDM),
                       ::testing::Values(fwd_txfm_neon_rdm),
                       ::testing::Values(8, 10)));
#endif  // HAVE_NEON_RDM
#endif  // ARCH_AARCH64

}  // namespace
