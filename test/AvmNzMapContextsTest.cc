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
 * @file AvmNzMapContextsTest.cc
 *
 * @brief Unit test for av2_get_nz_map_contexts against the C reference:
 * - av2_get_nz_map_contexts_neon
 *
 * Contexts are compared at every scan position below eob, the positions the
 * callers read.
 *
 ******************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gtest/gtest.h"
#include "common_dsp_rtcd.h"
#include "av2/common/blockd.h"
#include "av2/common/entropy.h"
#include "av2/common/scan.h"
#include "av2/common/txb_common.h"
#include "random.h"
#include "svt_time.h"
#include "util.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using NzMapContextsFunc = void (*)(const uint8_t *const levels,
                                   const int16_t *const scan,
                                   const uint16_t eob, const TX_SIZE tx_size,
                                   const TX_CLASS tx_class,
                                   int8_t *const coeff_contexts,
                                   const int plane);

struct NzMapParam {
    NzMapContextsFunc tst_func;
    SvtCpuFlags required;
};

static const int kGuard = 64;
static const int8_t kSentinel = 0x5a;

class AvmNzMapContextsTest : public ::testing::TestWithParam<NzMapParam> {
  public:
    AvmNzMapContextsTest() : rnd_(0, 1 << 30), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
    }

  protected:
    int Rand(int n) {
        return (int)(rnd_.random() % (uint32_t)n);
    }

    // A level, mostly 0..3 (where the context clips change), sometimes up
    // to the 127 cap of the levels buffer.
    tran_low_t RandomCoeff() {
        const int r = Rand(16);
        int v;
        if (r < 6)
            v = 0;
        else if (r < 12)
            v = 1 + Rand(3);
        else if (r < 15)
            v = 4 + Rand(8);
        else
            v = Rand(300);
        return Rand(2) ? -v : v;
    }

    // dense: every position gets a random level, otherwise only scan
    // positions below eob are nonzero, as in a real block.
    void RunOne(TX_SIZE tx_size, PRIMARY_TX_TYPE tx_type, int plane, int eob,
                bool dense) {
        const int w = get_txb_wide(tx_size);
        const int h = get_txb_high(tx_size);
        const int n = w * h;
        const int16_t *scan = get_scan(tx_size, tx_type)->scan;
        const TX_CLASS tx_class = tx_type_to_class[tx_type];

        memset(coeff_, 0, sizeof(coeff_));
        if (dense) {
            for (int i = 0; i < n; ++i)
                coeff_[i] = RandomCoeff();
        } else {
            for (int i = 0; i < eob; ++i)
                coeff_[scan[i]] = RandomCoeff();
            if (coeff_[scan[eob - 1]] == 0)
                coeff_[scan[eob - 1]] = 1;
        }
        memset(levels_buf_, 0xA5, sizeof(levels_buf_));
        uint8_t *const levels = set_levels(levels_buf_, w);
        av2_txb_init_levels_c(coeff_, w, h, levels);

        memset(ref_ctx_, kSentinel, sizeof(ref_ctx_));
        memset(tst_ctx_, kSentinel, sizeof(tst_ctx_));
        av2_get_nz_map_contexts_c(
            levels, scan, (uint16_t)eob, tx_size, tx_class, ref_ctx_, plane);
        p_.tst_func(
            levels, scan, (uint16_t)eob, tx_size, tx_class, tst_ctx_, plane);
        for (int i = 0; i < eob; ++i) {
            const int pos = scan[i];
            ASSERT_EQ(ref_ctx_[pos], tst_ctx_[pos])
                << "tx_size " << tx_size << " tx_type " << (int)tx_type
                << " plane " << plane << " eob " << eob << " scan_idx " << i
                << " pos " << pos << " dense " << dense;
        }
        // Nothing is written outside the block.
        for (int i = n; i < n + kGuard; ++i) {
            ASSERT_EQ(tst_ctx_[i], kSentinel)
                << "tx_size " << tx_size << " write past the block at " << i;
        }
    }

    SVTRandom rnd_;
    NzMapParam p_;
    tran_low_t coeff_[MAX_TX_SQUARE];
    uint8_t levels_buf_[TX_PAD_2D];
    DECLARE_ALIGNED(16, int8_t, ref_ctx_[MAX_TX_SQUARE + kGuard]);
    DECLARE_ALIGNED(16, int8_t, tst_ctx_[MAX_TX_SQUARE + kGuard]);
};

// Every size, scan (class) and plane; small eobs exhaustively, the rest at
// random and the full block.
TEST_P(AvmNzMapContextsTest, MatchesC) {
    for (int t = 0; t < TX_SIZES_ALL; ++t) {
        const TX_SIZE tx_size = (TX_SIZE)t;
        const int n = get_txb_wide(tx_size) * get_txb_high(tx_size);
        for (int type = 0; type < PRIMARY_TX_TYPES; ++type) {
            for (int plane = 0; plane < 3; ++plane) {
                for (int eob = 1; eob <= AVMMIN(n, 20); ++eob) {
                    RunOne(tx_size, (PRIMARY_TX_TYPE)type, plane, eob, false);
                    if (HasFatalFailure())
                        return;
                }
                for (int iter = 0; iter < 12; ++iter) {
                    const int eob = iter == 0 ? n : 1 + Rand(n);
                    RunOne(
                        tx_size, (PRIMARY_TX_TYPE)type, plane, eob, iter & 1);
                    if (HasFatalFailure())
                        return;
                }
            }
        }
    }
}

// Every eob of a few sizes, with levels everywhere in the block.
TEST_P(AvmNzMapContextsTest, AllEobsDense) {
    static const TX_SIZE kSizes[6] = {
        TX_4X4, TX_8X4, TX_4X16, TX_16X8, TX_32X32, TX_64X16};
    for (int s = 0; s < 6; ++s) {
        const TX_SIZE tx_size = kSizes[s];
        const int n = get_txb_wide(tx_size) * get_txb_high(tx_size);
        for (int eob = 1; eob <= n; ++eob) {
            RunOne(tx_size,
                   (PRIMARY_TX_TYPE)Rand(PRIMARY_TX_TYPES),
                   Rand(3),
                   eob,
                   true);
            if (HasFatalFailure())
                return;
        }
    }
}

TEST_P(AvmNzMapContextsTest, DISABLED_Speed) {
    static const TX_SIZE kSizes[4] = {TX_4X4, TX_8X8, TX_16X16, TX_32X32};
    static const int kEobDiv[3] = {16, 4, 1};
    for (int s = 0; s < 4; ++s) {
        for (int e = 0; e < 3; ++e) {
            const TX_SIZE tx_size = kSizes[s];
            const int w = get_txb_wide(tx_size), h = get_txb_high(tx_size);
            const int n = w * h;
            const int eob = AVMMAX(n / kEobDiv[e], 2);
            const int16_t *scan = get_scan(tx_size, DCT_DCT)->scan;
            memset(coeff_, 0, sizeof(coeff_));
            for (int i = 0; i < eob; ++i)
                coeff_[scan[i]] = RandomCoeff();
            uint8_t *const levels = set_levels(levels_buf_, w);
            av2_txb_init_levels_c(coeff_, w, h, levels);
            const int reps = (1 << 23) / AVMMAX(eob, 16);
            double t[2];
            for (int f = 0; f < 2; ++f) {
                const NzMapContextsFunc fn =
                    f ? p_.tst_func : av2_get_nz_map_contexts_c;
                uint64_t s0, u0, s1, u1;
                svt_av2_get_time(&s0, &u0);
                for (int r = 0; r < reps; ++r) {
                    fn(levels,
                       scan,
                       (uint16_t)eob,
                       tx_size,
                       TX_CLASS_2D,
                       tst_ctx_,
                       r % 3 == 2);
                }
                svt_av2_get_time(&s1, &u1);
                t[f] = svt_av2_compute_overall_elapsed_time_ms(s0, u0, s1, u1);
            }
            printf("tx_size %2d eob %4d: c %8.2f ms  simd %8.2f ms  x%.2f\n",
                   tx_size,
                   eob,
                   t[0],
                   t[1],
                   t[0] / t[1]);
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmNzMapContextsTest);

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(NEON, AvmNzMapContextsTest,
                         ::testing::Values(NzMapParam{
                             av2_get_nz_map_contexts_neon,
                             SVT_CPU_FLAGS_NEON}));
#endif  // ARCH_AARCH64

}  // namespace
