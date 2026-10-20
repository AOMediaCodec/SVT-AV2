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
 * @file AvmHighbdQuantizeFpTest.cc
 *
 * @brief Unit test for av2_highbd_quantize_fp against the C reference:
 * - av2_highbd_quantize_fp_neon
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "av2/common/blockd.h"
#include "av2/common/idct.h"
#include "av2/common/quant_common.h"
#include "av2/common/scan.h"
#include "av2/encoder/av2_quantize.h"
#include "random.h"
#include "svt_time.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using HighbdQuantizeFpFunc = void (*)(
    const tran_low_t *coeff_ptr, intptr_t n_coeffs, const int32_t *zbin_ptr,
    const int32_t *round_ptr, const int32_t *quant_ptr,
    const int32_t *quant_shift_ptr, tran_low_t *qcoeff_ptr,
    tran_low_t *dqcoeff_ptr, const int32_t *dequant_ptr, uint16_t *eob_ptr,
    const int16_t *scan, const int16_t *iscan, int16_t log_scale,
    int use_tcq_deadzone_boost);

struct QuantizeFpParam {
    HighbdQuantizeFpFunc tst_func;
    SvtCpuFlags required;
};

enum FillMode {
    kZero,
    kSmall,      // levels of a few steps, mostly in and near the dead zone
    kDeadZone,   // exactly at the dead-zone threshold and one off
    kFullRange,  // anywhere in the transform output range of the bit depth
    kExtreme,    // close to the int32 limits
    kDcOnly,
    kSparse,
    kFillModes
};

static const int kGuard = 16;
static const int kMaxCoeffs = 1024;
static const int kSentinel = 0x5a5a5a5a;

static int qindex_range(avm_bit_depth_t bd) {
    return bd == AVM_BITS_8    ? QINDEX_RANGE_8_BITS
           : bd == AVM_BITS_10 ? QINDEX_RANGE_10_BITS
                               : QINDEX_RANGE;
}

class AvmHighbdQuantizeFpTest
    : public ::testing::TestWithParam<QuantizeFpParam> {
  public:
    AvmHighbdQuantizeFpTest() : rnd_(0, 1 << 30), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        static const avm_bit_depth_t kBd[3] = {
            AVM_BITS_8, AVM_BITS_10, AVM_BITS_12};
        for (int i = 0; i < 3; ++i) {
            quants_[i] = (QUANTS *)calloc(1, sizeof(QUANTS));
            deq_[i] = (Dequants *)calloc(1, sizeof(Dequants));
            ASSERT_NE(quants_[i], nullptr);
            ASSERT_NE(deq_[i], nullptr);
            av2_build_quantizer(
                kBd[i], 0, 0, 0, 0, 0, 0, 0, 0, quants_[i], deq_[i]);
        }
    }

    void TearDown() override {
        for (int i = 0; i < 3; ++i) {
            free(quants_[i]);
            free(deq_[i]);
        }
    }

  protected:
    int Rand(int n) {
        return (int)(rnd_.random() % (uint32_t)n);
    }

    tran_low_t RandSign(int64_t v) {
        return (tran_low_t)(Rand(2) ? -v : v);
    }

    // Smallest |coeff| that the C reference does not zero.
    static int64_t DeadZone(int dequant, int log_scale, int boost) {
        const int64_t num = (int64_t)(boost ? 10 : 1) * dequant;
        const int64_t den = (int64_t)(boost ? 9 : 1) << (4 + log_scale);
        return (num + den - 1) / den;
    }

    void Fill(FillMode mode, int n, avm_bit_depth_t bd, const int32_t *dequant,
              int log_scale, int boost) {
        memset(coeff_, 0, sizeof(coeff_));
        const int64_t range = (int64_t)1 << (7 + bd + 1);
        switch (mode) {
        case kZero: break;
        case kSmall:
            for (int i = 0; i < n; ++i) {
                const int step = AVMMAX(dequant[i != 0] >> (3 + log_scale), 1);
                coeff_[i] = RandSign((int64_t)Rand(6) * step + Rand(step));
            }
            break;
        case kDeadZone:
            for (int i = 0; i < n; ++i) {
                const int64_t t = DeadZone(dequant[i != 0], log_scale, boost);
                coeff_[i] = RandSign(AVMMAX(t + Rand(3) - 1, 0));
            }
            break;
        case kFullRange:
            for (int i = 0; i < n; ++i)
                coeff_[i] = RandSign(rnd_.random() % range);
            break;
        case kExtreme:
            for (int i = 0; i < n; ++i)
                coeff_[i] = RandSign(INT32_MAX - (rnd_.random() % (1 << 20)));
            break;
        case kDcOnly: coeff_[0] = RandSign(rnd_.random() % range); break;
        default:
            for (int i = 0; i < n; ++i) {
                if (Rand(8) == 0)
                    coeff_[i] = RandSign(rnd_.random() % (range >> 4));
            }
            break;
        }
    }

    void RunOne(TX_SIZE tx_size, PRIMARY_TX_TYPE tx_type, int bdi, int qindex,
                int plane, int log_scale, int boost, FillMode mode) {
        static const avm_bit_depth_t kBd[3] = {
            AVM_BITS_8, AVM_BITS_10, AVM_BITS_12};
        const avm_bit_depth_t bd = kBd[bdi];
        const int n = av2_get_max_eob(tx_size);
        const SCAN_ORDER *sc = get_scan(tx_size, tx_type);
        const QUANTS *qt = quants_[bdi];
        const Dequants *dq = deq_[bdi];
        const int32_t *zbin = plane == 0   ? qt->y_zbin[qindex]
                              : plane == 1 ? qt->u_zbin[qindex]
                                           : qt->v_zbin[qindex];
        const int32_t *round = plane == 0   ? qt->y_round_fp[qindex]
                               : plane == 1 ? qt->u_round_fp[qindex]
                                            : qt->v_round_fp[qindex];
        const int32_t *quant = plane == 0   ? qt->y_quant_fp[qindex]
                               : plane == 1 ? qt->u_quant_fp[qindex]
                                            : qt->v_quant_fp[qindex];
        const int32_t *qshift = plane == 0   ? qt->y_quant_shift[qindex]
                                : plane == 1 ? qt->u_quant_shift[qindex]
                                             : qt->v_quant_shift[qindex];
        const int32_t *dequant = plane == 0   ? dq->y_dequant_QTX[qindex]
                                 : plane == 1 ? dq->u_dequant_QTX[qindex]
                                              : dq->v_dequant_QTX[qindex];
        Fill(mode, n, bd, dequant, log_scale, boost);

        for (int i = 0; i < n + kGuard; ++i) {
            ref_q_[i] = ref_dq_[i] = tst_q_[i] = tst_dq_[i] = kSentinel;
        }
        uint16_t ref_eob = 0xFFFF, tst_eob = 0xFFFF;
        av2_highbd_quantize_fp_c(coeff_,
                                 n,
                                 zbin,
                                 round,
                                 quant,
                                 qshift,
                                 ref_q_,
                                 ref_dq_,
                                 dequant,
                                 &ref_eob,
                                 sc->scan,
                                 sc->iscan,
                                 (int16_t)log_scale,
                                 boost);
        p_.tst_func(coeff_,
                    n,
                    zbin,
                    round,
                    quant,
                    qshift,
                    tst_q_,
                    tst_dq_,
                    dequant,
                    &tst_eob,
                    sc->scan,
                    sc->iscan,
                    (int16_t)log_scale,
                    boost);
        ASSERT_EQ(ref_eob, tst_eob)
            << "tx_size " << tx_size << " tx_type " << (int)tx_type << " bd "
            << bd << " q " << qindex << " log_scale " << log_scale << " boost "
            << boost << " mode " << mode;
        for (int i = 0; i < n + kGuard; ++i) {
            ASSERT_EQ(ref_q_[i], tst_q_[i])
                << "qcoeff at " << i << " tx_size " << tx_size << " bd " << bd
                << " q " << qindex << " log_scale " << log_scale << " boost "
                << boost << " mode " << mode << " coeff " << coeff_[i];
            ASSERT_EQ(ref_dq_[i], tst_dq_[i])
                << "dqcoeff at " << i << " tx_size " << tx_size << " bd " << bd
                << " q " << qindex << " log_scale " << log_scale << " boost "
                << boost << " mode " << mode << " coeff " << coeff_[i];
        }
    }

    SVTRandom rnd_;
    QuantizeFpParam p_;
    QUANTS *quants_[3] = {nullptr, nullptr, nullptr};
    Dequants *deq_[3] = {nullptr, nullptr, nullptr};
    tran_low_t coeff_[kMaxCoeffs + kGuard];
    tran_low_t ref_q_[kMaxCoeffs + kGuard];
    tran_low_t ref_dq_[kMaxCoeffs + kGuard];
    tran_low_t tst_q_[kMaxCoeffs + kGuard];
    tran_low_t tst_dq_[kMaxCoeffs + kGuard];
};

// Every transform size and scan, bit depth, dead-zone mode and fill mode, at
// the qindex extremes and a few random ones.
TEST_P(AvmHighbdQuantizeFpTest, AllSizesAndScans) {
    for (int t = 0; t < TX_SIZES_ALL; ++t) {
        const TX_SIZE tx_size = (TX_SIZE)t;
        const int log_scale = av2_get_tx_scale(tx_size);
        for (int type = 0; type < PRIMARY_TX_TYPES; ++type) {
            for (int bdi = 0; bdi < 3; ++bdi) {
                const int qmax = qindex_range(bdi == 0   ? AVM_BITS_8
                                              : bdi == 1 ? AVM_BITS_10
                                                         : AVM_BITS_12) -
                                 1;
                const int qs[4] = {
                    0, 1 + Rand(qmax - 1), 1 + Rand(qmax - 1), qmax};
                for (int qi = 0; qi < 4; ++qi) {
                    for (int boost = 0; boost < 2; ++boost) {
                        for (int m = 0; m < kFillModes; ++m) {
                            RunOne(tx_size,
                                   (PRIMARY_TX_TYPE)type,
                                   bdi,
                                   qs[qi],
                                   Rand(3),
                                   log_scale,
                                   boost,
                                   (FillMode)m);
                            if (HasFatalFailure())
                                return;
                        }
                    }
                }
            }
        }
    }
}

// Every qindex of every bit depth.
TEST_P(AvmHighbdQuantizeFpTest, AllQindex) {
    static const TX_SIZE kSizes[5] = {
        TX_4X4, TX_8X8, TX_16X32, TX_32X32, TX_64X64};
    for (int s = 0; s < 5; ++s) {
        const TX_SIZE tx_size = kSizes[s];
        for (int bdi = 0; bdi < 3; ++bdi) {
            const int qr = qindex_range(bdi == 0   ? AVM_BITS_8
                                        : bdi == 1 ? AVM_BITS_10
                                                   : AVM_BITS_12);
            for (int q = 0; q < qr; ++q) {
                for (int boost = 0; boost < 2; ++boost) {
                    const FillMode m =
                        (FillMode)(kSmall + Rand(kFillModes - kSmall));
                    RunOne(tx_size,
                           DCT_DCT,
                           bdi,
                           q,
                           Rand(3),
                           av2_get_tx_scale(tx_size),
                           boost,
                           m);
                    if (HasFatalFailure())
                        return;
                }
            }
        }
    }
}

// Every log_scale with every size, not only the one the size implies.
TEST_P(AvmHighbdQuantizeFpTest, AllLogScales) {
    for (int t = 0; t < TX_SIZES_ALL; ++t) {
        for (int log_scale = 0; log_scale <= 2; ++log_scale) {
            for (int iter = 0; iter < 40; ++iter) {
                const int bdi = Rand(3);
                const int qr = qindex_range(bdi == 0   ? AVM_BITS_8
                                            : bdi == 1 ? AVM_BITS_10
                                                       : AVM_BITS_12);
                RunOne((TX_SIZE)t,
                       (PRIMARY_TX_TYPE)Rand(PRIMARY_TX_TYPES),
                       bdi,
                       Rand(4) == 0 ? Rand(8) : Rand(qr),
                       Rand(3),
                       log_scale,
                       Rand(2),
                       (FillMode)Rand(kFillModes));
                if (HasFatalFailure())
                    return;
            }
        }
    }
}

TEST_P(AvmHighbdQuantizeFpTest, DISABLED_Speed) {
    static const TX_SIZE kSizes[4] = {TX_8X8, TX_16X16, TX_32X32, TX_64X64};
    const int kQ[3] = {40, 110, 180};
    for (int s = 0; s < 4; ++s) {
        for (int qi = 0; qi < 3; ++qi) {
            const TX_SIZE tx_size = kSizes[s];
            const int n = av2_get_max_eob(tx_size);
            const SCAN_ORDER *sc = get_scan(tx_size, DCT_DCT);
            const int log_scale = av2_get_tx_scale(tx_size);
            const QUANTS *qt = quants_[1];
            const int32_t *dequant = deq_[1]->y_dequant_QTX[kQ[qi]];
            Fill(kSparse, n, AVM_BITS_10, dequant, log_scale, 0);
            for (int i = 0; i < n; ++i) {
                if (Rand(3) == 0)
                    coeff_[i] = RandSign((int64_t)Rand(4) * dequant[1] >>
                                         (3 + log_scale));
            }
            const int reps = (1 << 24) / n;
            uint16_t eob;
            double t[2];
            for (int f = 0; f < 2; ++f) {
                const HighbdQuantizeFpFunc fn =
                    f ? p_.tst_func : av2_highbd_quantize_fp_c;
                uint64_t s0, u0, s1, u1;
                svt_av2_get_time(&s0, &u0);
                for (int r = 0; r < reps; ++r) {
                    fn(coeff_,
                       n,
                       qt->y_zbin[kQ[qi]],
                       qt->y_round_fp[kQ[qi]],
                       qt->y_quant_fp[kQ[qi]],
                       qt->y_quant_shift[kQ[qi]],
                       tst_q_,
                       tst_dq_,
                       dequant,
                       &eob,
                       sc->scan,
                       sc->iscan,
                       (int16_t)log_scale,
                       r & 1);
                }
                svt_av2_get_time(&s1, &u1);
                t[f] = svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
            }
            printf("tx_size %2d q %3d: c %8.2f ms  simd %8.2f ms  x%.2f\n",
                   tx_size,
                   kQ[qi],
                   t[0],
                   t[1],
                   t[0] / t[1]);
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmHighbdQuantizeFpTest);

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmHighbdQuantizeFpTest,
                         ::testing::Values(QuantizeFpParam{
                             av2_highbd_quantize_fp_neon, SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
