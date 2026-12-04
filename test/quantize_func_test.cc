/*
 * Copyright(c) 2019 Netflix, Inc.
 * Copyright (c) 2017, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

#include "gtest/gtest.h"

#include "aom_dsp_rtcd.h"
#include "md_config_process.h"
#include "random.h"
#include "util.h"

#include "definitions.h"
#include "pcs.h"
#include "transforms.h"
#include "unit_test_utility.h"
#include "av2/common/idct.h"
#include "av2/common/scan.h"
#include "av2/encoder/av2_quantize.h"

namespace {
using svt_av2_test_tool::SVTRandom;
#define QUAN_PARAM_LIST                                                      \
    const TranLow *coeff_ptr, intptr_t n_coeffs, const int32_t *zbin_ptr,    \
        const int32_t *round_ptr, const int32_t *quant_ptr,                  \
        const int32_t *quant_shift_ptr, TranLow *qcoeff_ptr,                 \
        TranLow *dqcoeff_ptr, const int32_t *dequant_ptr, uint16_t *eob_ptr, \
        const int16_t *scan, const int16_t *iscan
#define QUAN_HBD_PARAM int16_t log_scale

typedef void (*QuantizeHbdFunc)(QUAN_PARAM_LIST, QUAN_HBD_PARAM);

enum QuantType { TYPE_B, TYPE_DC, TYPE_FP };

using std::tuple;
typedef tuple<QuantizeHbdFunc, QuantizeHbdFunc, TxSize, QuantType, SvtBitDepth>
    QuantizeHbdParam;

typedef struct {
    QUANTS quant;
    Dequants dequant;
} QuanTable;

const int kTestNum = 1000;

template <typename ParamType, typename FuncType>
class QuantizeTest : public ::testing::TestWithParam<ParamType> {
  protected:
    QuantizeTest()
        : rnd_(32, true),
          quant_ref_(nullptr),
          quant_(nullptr),
          tx_size_(SV1_TX_4X4),
          type_(TYPE_FP),
          bd_(SVT_EIGHT_BIT) {
    }

    virtual ~QuantizeTest() {
    }

    virtual void SetUp() {
        qtab_ =
            reinterpret_cast<QuanTable *>(svt_aom_memalign(32, sizeof(*qtab_)));
        const int n_coeffs = coeff_num();
        coeff_ = reinterpret_cast<TranLow *>(
            svt_aom_memalign(32, 6 * n_coeffs * sizeof(TranLow)));
        InitQuantizer();
    }

    virtual void TearDown() {
        svt_aom_free(qtab_);
        qtab_ = NULL;
        svt_aom_free(coeff_);
        coeff_ = NULL;
    }

    void InitQuantizer() {
        av2_build_quantizer((avm_bit_depth_t)bd_,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            &qtab_->quant,
                            &qtab_->dequant);
    }

    virtual void QuantizeRun(bool is_loop, int q = 0, int test_num = 1) = 0;

    int coeff_num() const {
        return av2_get_max_eob(tx_size_);
    }

    // Number of q-indices the quantizer tables are built for at this bit depth
    int qindex_range() const {
        return bd_ == SVT_EIGHT_BIT ? QINDEX_RANGE_8_BITS
               : bd_ == SVT_TEN_BIT ? QINDEX_RANGE_10_BITS
                                    : QINDEX_RANGE;
    }

    void FillCoeff(TranLow c) {
        const int n_coeffs = coeff_num();
        for (int i = 0; i < n_coeffs; ++i) {
            coeff_[i] = c;
        }
    }

    void FillCoeffRandom() {
        const int n_coeffs = coeff_num();
        FillCoeffZero();
        int num = rnd_.random() % n_coeffs;
        for (int i = 0; i < num; ++i) {
            coeff_[i] = GetRandomCoeff();
        }
    }

    void FillCoeffRandomRows(int num) {
        FillCoeffZero();
        for (int i = 0; i < num; ++i) {
            coeff_[i] = GetRandomCoeff();
        }
    }

    void FillCoeffZero() {
        FillCoeff(0);
    }

    void FillDcOnly() {
        FillCoeffZero();
        coeff_[0] = GetRandomCoeff();
    }

    void FillDcLargeNegative() {
        FillCoeffZero();
        // Generate a qcoeff which contains 512/-512 (0x0100/0xFE00) to catch
        // issues like BUG=883 where the constant being compared was incorrectly
        // initialized.
        coeff_[0] = -8191;
    }

    TranLow GetRandomCoeff() {
        TranLow coeff;
        if (bd_ == SVT_EIGHT_BIT) {
            coeff = clamp(
                static_cast<int16_t>(rnd_.random()), INT16_MIN + 1, INT16_MAX);
        } else {
            TranLow min = -(1 << (7 + bd_));
            TranLow max = -min - 1;
            coeff = clamp(static_cast<TranLow>(rnd_.random()), min, max);
        }
        return coeff;
    }

    SVTRandom rnd_;
    QuanTable *qtab_;
    TranLow *coeff_;
    FuncType quant_ref_;
    FuncType quant_;
    TxSize tx_size_;
    QuantType type_;
    SvtBitDepth bd_;
};

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
class QuantizeHbdTest : public QuantizeTest<QuantizeHbdParam, QuantizeHbdFunc> {
  protected:
    QuantizeHbdTest() {
        quant_ref_ = TEST_GET_PARAM(0);
        quant_ = TEST_GET_PARAM(1);
        tx_size_ = TEST_GET_PARAM(2);
        type_ = TEST_GET_PARAM(3);
        bd_ = TEST_GET_PARAM(4);
    }

    void QuantizeRun(bool is_loop, int q = 0, int test_num = 1) override {
        TranLow *coeff_ptr = coeff_;
        const intptr_t n_coeffs = coeff_num();

        TranLow *qcoeff_ref = coeff_ptr + n_coeffs;
        TranLow *dqcoeff_ref = qcoeff_ref + n_coeffs;

        TranLow *qcoeff = dqcoeff_ref + n_coeffs;
        TranLow *dqcoeff = qcoeff + n_coeffs;
        uint16_t *eob = (uint16_t *)(dqcoeff + n_coeffs);

        // Testing uses 2-D DCT scan order table
        const SCAN_ORDER *const sc = get_scan(tx_size_, DCT_DCT);

        // Testing uses luminance quantization table
        const int32_t *zbin = qtab_->quant.y_zbin[q];

        const int32_t *round = 0;
        const int32_t *quant = 0;
        if (type_ == TYPE_B) {
            round = qtab_->quant.y_round[q];
            quant = qtab_->quant.y_quant[q];
        } else if (type_ == TYPE_FP) {
            round = qtab_->quant.y_round_fp[q];
            quant = qtab_->quant.y_quant_fp[q];
        }

        const int32_t *quant_shift = qtab_->quant.y_quant_shift[q];
        const int32_t *dequant = qtab_->dequant.y_dequant_QTX[q];

        for (int i = 0; i < test_num; ++i) {
            if (is_loop)
                FillCoeffRandom();

            memset(qcoeff_ref, 0, 5 * n_coeffs * sizeof(*qcoeff_ref));

            quant_ref_(coeff_ptr,
                       n_coeffs,
                       zbin,
                       round,
                       quant,
                       quant_shift,
                       qcoeff_ref,
                       dqcoeff_ref,
                       dequant,
                       &eob[0],
                       sc->scan,
                       sc->iscan,
                       av2_get_tx_scale((TX_SIZE)tx_size_));

            quant_(coeff_ptr,
                   n_coeffs,
                   zbin,
                   round,
                   quant,
                   quant_shift,
                   qcoeff,
                   dqcoeff,
                   dequant,
                   &eob[1],
                   sc->scan,
                   sc->iscan,
                   av2_get_tx_scale((TX_SIZE)tx_size_));

            for (int j = 0; j < n_coeffs; ++j) {
                ASSERT_EQ(qcoeff_ref[j], qcoeff[j])
                    << "Q mismatch on test: " << i << " at position: " << j
                    << " Q: " << q << " coeff: " << coeff_ptr[j];
            }

            for (int j = 0; j < n_coeffs; ++j) {
                ASSERT_EQ(dqcoeff_ref[j], dqcoeff[j])
                    << "Dq mismatch on test: " << i << " at position: " << j
                    << " Q: " << q << " coeff: " << coeff_ptr[j];
            }

            ASSERT_EQ(eob[0], eob[1])
                << "eobs mismatch on test: " << i << " Q: " << q;
        }
    }
};
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(QuantizeHbdTest);

TEST_P(QuantizeHbdTest, ZeroInput) {
    FillCoeffZero();
    QuantizeRun(false);
}

TEST_P(QuantizeHbdTest, LargeNegativeInput) {
    FillDcLargeNegative();
    QuantizeRun(false, 0, 1);
}

TEST_P(QuantizeHbdTest, DcOnlyInput) {
    FillDcOnly();
    QuantizeRun(false, 0, 1);
}

TEST_P(QuantizeHbdTest, RandomInput) {
    QuantizeRun(true, 0, kTestNum);
}

TEST_P(QuantizeHbdTest, MultipleQ) {
    for (int q = 0; q < qindex_range(); ++q) {
        QuantizeRun(true, q, kTestNum);
    }
}

// Force the coeff to be half the value of the dequant.  This exposes a
// mismatch found in av1_quantize_fp_sse2().
TEST_P(QuantizeHbdTest, CoeffHalfDequant) {
    FillCoeff(16);
    QuantizeRun(false, 25, 1);
}

TEST_P(QuantizeHbdTest, DISABLED_Speed) {
    TranLow *coeff_ptr = coeff_;
    const intptr_t n_coeffs = coeff_num();

    TranLow *qcoeff_ref = coeff_ptr + n_coeffs;
    TranLow *dqcoeff_ref = qcoeff_ref + n_coeffs;

    TranLow *qcoeff = dqcoeff_ref + n_coeffs;
    TranLow *dqcoeff = qcoeff + n_coeffs;
    uint16_t *eob = (uint16_t *)(dqcoeff + n_coeffs);

    // Testing uses 2-D DCT scan order table
    const SCAN_ORDER *const sc = get_scan(tx_size_, DCT_DCT);

    // Testing uses luminance quantization table
    const int q = 22;
    const int32_t *zbin = qtab_->quant.y_zbin[q];
    const int32_t *round_fp = qtab_->quant.y_round_fp[q];
    const int32_t *quant_fp = qtab_->quant.y_quant_fp[q];
    const int32_t *quant_shift = qtab_->quant.y_quant_shift[q];
    const int32_t *dequant = qtab_->dequant.y_dequant_QTX[q];
    const int kNumTests = 5000000;
    double time_c, time_o;
    uint64_t start_time_seconds, start_time_useconds;
    uint64_t middle_time_seconds, middle_time_useconds;
    uint64_t finish_time_seconds, finish_time_useconds;
    int rows = tx_size_high[tx_size_];
    int cols = tx_size_wide[tx_size_];
    rows = AOMMIN(32, rows);
    cols = AOMMIN(32, cols);
    for (int cnt = 0; cnt <= rows; cnt++) {
        FillCoeffRandomRows(cnt * cols);

        svt_av2_get_time(&start_time_seconds, &start_time_useconds);
        for (int n = 0; n < kNumTests; ++n) {
            quant_ref_(coeff_ptr,
                       n_coeffs,
                       zbin,
                       round_fp,
                       quant_fp,
                       quant_shift,
                       qcoeff,
                       dqcoeff,
                       dequant,
                       eob,
                       sc->scan,
                       sc->iscan,
                       av2_get_tx_scale((TX_SIZE)tx_size_));
        }

        svt_av2_get_time(&middle_time_seconds, &middle_time_useconds);

        for (int n = 0; n < kNumTests; ++n) {
            quant_(coeff_ptr,
                   n_coeffs,
                   zbin,
                   round_fp,
                   quant_fp,
                   quant_shift,
                   qcoeff,
                   dqcoeff,
                   dequant,
                   eob,
                   sc->scan,
                   sc->iscan,
                   av2_get_tx_scale((TX_SIZE)tx_size_));
        }
        svt_av2_get_time(&finish_time_seconds, &finish_time_useconds);
        time_c = svt_av2_compute_overall_elapsed_time_ms(start_time_seconds,
                                                         start_time_useconds,
                                                         middle_time_seconds,
                                                         middle_time_useconds);
        time_o = svt_av2_compute_overall_elapsed_time_ms(middle_time_seconds,
                                                         middle_time_useconds,
                                                         finish_time_seconds,
                                                         finish_time_useconds);

        printf("c_time = %f \t simd_time = %f \t Gain = %f \n",
               time_c,
               time_o,
               (time_c / time_o));
    }
}

#endif  // CONFIG_ENABLE_HIGH_BIT_DEPTH

using std::make_tuple;

#ifdef ARCH_X86_64

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
// av2_highbd_quantize_fp_{c,sse4_1,avx2} take a trailing use_tcq_deadzone_boost
// param that the other QuantizeHbdFunc implementations don't; adapt them to
// the common signature, with the boost given as a template parameter so both
// dead-zone variants are checked against C.
template <int boost>
static void av2_highbd_quantize_fp_c_test(QUAN_PARAM_LIST, QUAN_HBD_PARAM) {
    av2_highbd_quantize_fp_c(coeff_ptr,
                             n_coeffs,
                             zbin_ptr,
                             round_ptr,
                             quant_ptr,
                             quant_shift_ptr,
                             qcoeff_ptr,
                             dqcoeff_ptr,
                             dequant_ptr,
                             eob_ptr,
                             scan,
                             iscan,
                             log_scale,
                             boost);
}
template <int boost>
static void av2_highbd_quantize_fp_sse4_1_test(QUAN_PARAM_LIST,
                                               QUAN_HBD_PARAM) {
    av2_highbd_quantize_fp_sse4_1(coeff_ptr,
                                  n_coeffs,
                                  zbin_ptr,
                                  round_ptr,
                                  quant_ptr,
                                  quant_shift_ptr,
                                  qcoeff_ptr,
                                  dqcoeff_ptr,
                                  dequant_ptr,
                                  eob_ptr,
                                  scan,
                                  iscan,
                                  log_scale,
                                  boost);
}
template <int boost>
static void av2_highbd_quantize_fp_avx2_test(QUAN_PARAM_LIST, QUAN_HBD_PARAM) {
    av2_highbd_quantize_fp_avx2(coeff_ptr,
                                n_coeffs,
                                zbin_ptr,
                                round_ptr,
                                quant_ptr,
                                quant_shift_ptr,
                                qcoeff_ptr,
                                dqcoeff_ptr,
                                dequant_ptr,
                                eob_ptr,
                                scan,
                                iscan,
                                log_scale,
                                boost);
}

const QuantizeHbdParam kQHbdParamArraySse41[] = {
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_sse4_1_test<0>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_sse4_1_test<1>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TWELVE_BIT)};

const QuantizeHbdParam kQHbdParamArrayAvx2[] = {
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<0>,
               &av2_highbd_quantize_fp_avx2_test<0>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_EIGHT_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TEN_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_16X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_4X16), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_16X4), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_32X8), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_8X32), TYPE_FP, SVT_TWELVE_BIT),
    make_tuple(&av2_highbd_quantize_fp_c_test<1>,
               &av2_highbd_quantize_fp_avx2_test<1>,
               static_cast<TxSize>(SV1_TX_64X64), TYPE_FP, SVT_TWELVE_BIT)};
#endif  // CONFIG_ENABLE_HIGH_BIT_DEPTH

#if CONFIG_ENABLE_HIGH_BIT_DEPTH
INSTANTIATE_TEST_SUITE_P(SSE4_1, QuantizeHbdTest,
                         ::testing::ValuesIn(kQHbdParamArraySse41));
INSTANTIATE_TEST_SUITE_P(AVX2, QuantizeHbdTest,
                         ::testing::ValuesIn(kQHbdParamArrayAvx2));
#endif  // CONFIG_ENABLE_HIGH_BIT_DEPTH
#endif  // ARCH_X86_64
}  // namespace
