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
 * @file AdaptiveScanTest.cc
 *
 * @brief Unit test for adaptive scan:
 *
 * @author Cidana-Wenyao
 *
 ******************************************************************************/
#include <stdlib.h>

#include "gtest/gtest.h"
#include "definitions.h"
#include "transforms.h"
#include "aom_dsp_rtcd.h"
#include "common_utils.h"
#include "util.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
using CopyMiMapGridFunc = void (*)(MbModeInfo **mi_grid_ptr, uint32_t mi_stride,
                                   uint8_t num_rows, uint8_t num_cols);

using CopyMiMapGridParam = std::tuple<int, CopyMiMapGridFunc>;

class CopyMiMapGridTest : public ::testing::TestWithParam<CopyMiMapGridParam> {
  public:
    CopyMiMapGridTest()
        : tx_size_(TEST_GET_PARAM(0)), test_func_(TEST_GET_PARAM(1)) {
    }

    void test_match() {
        SVTRandom rnd(0, (1 << 10) - 1);
        const int max_size = 100;
        MbModeInfo *mi_grid_ref[max_size * max_size];
        MbModeInfo *mi_grid_tst[max_size * max_size];

        const int txb_height = AOMMIN(32, SV1_tx_size_high[tx_size_]);
        const int txb_width = AOMMIN(32, SV1_tx_size_wide[tx_size_]);
        uint32_t stride = txb_width + rnd.random() % 10;

        memset(mi_grid_ref, 0xcd, sizeof(mi_grid_ref));
        memset(mi_grid_tst, 0xcd, sizeof(mi_grid_ref));

        mi_grid_ref[0] = mi_grid_tst[0] =
            (MbModeInfo *)((uint64_t)rnd.random());

        svt_copy_mi_map_grid_c(mi_grid_ref, stride, txb_height, txb_width);

        test_func_(mi_grid_tst, stride, txb_height, txb_width);

        EXPECT_TRUE(memcmp(mi_grid_ref, mi_grid_tst, sizeof(mi_grid_ref)) == 0);

        // special case non power of 2 cols
        for (int cols = 0; cols < 15; ++cols) {
            stride = cols + rnd.random() % 10;

            memset(mi_grid_ref, 0xcd, sizeof(mi_grid_ref));
            memset(mi_grid_tst, 0xcd, sizeof(mi_grid_ref));

            mi_grid_ref[0] = mi_grid_tst[0] =
                (MbModeInfo *)((uint64_t)rnd.random());

            svt_copy_mi_map_grid_c(mi_grid_ref, stride, cols, cols);

            test_func_(mi_grid_tst, stride, cols, cols);

            EXPECT_TRUE(memcmp(mi_grid_ref, mi_grid_tst, sizeof(mi_grid_ref)) ==
                        0);
        }
    }

  private:
    int tx_size_;
    CopyMiMapGridFunc test_func_;
};

TEST_P(CopyMiMapGridTest, test_match) {
    test_match();
}

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(
    AVX2, CopyMiMapGridTest,
    ::testing::Combine(::testing::Range(static_cast<int>(SV1_TX_4X4),
                                        static_cast<int>(SV1_TX_SIZES_ALL)),
                       ::testing::Values(svt_copy_mi_map_grid_avx2)));
#endif  // ARCH_X86_64

#ifdef ARCH_AARCH64
INSTANTIATE_TEST_SUITE_P(
    NEON, CopyMiMapGridTest,
    ::testing::Combine(::testing::Range(static_cast<int>(SV1_TX_4X4),
                                        static_cast<int>(SV1_TX_SIZES_ALL)),
                       ::testing::Values(svt_copy_mi_map_grid_neon)));
#endif  // ARCH_AARCH64
