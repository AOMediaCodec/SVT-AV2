/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

#include <array>
#include <cstdint>
#include <cstring>
#include <tuple>

#include "gtest/gtest.h"

#include "acm_random.h"
#include "av2/common/cdef_block.h"
#include "common_dsp_rtcd.h"
#include "config/avm_config.h"
#include "definitions.h"
#include "util.h"

using libaom_test::ACMRandom;

namespace {

using CdefFilterBlockFunctions = std::array<cdef_filter_block_func, 4>;
typedef std::tuple<CdefFilterBlockFunctions, CdefFilterBlockFunctions,
                   BLOCK_SIZE, int, int>
    cdef_dir_param_t;

class CDEFBlockTest : public ::testing::TestWithParam<cdef_dir_param_t> {
  public:
    ~CDEFBlockTest() override = default;

    void SetUp() override {
        cdef = TEST_GET_PARAM(0);
        ref_cdef = TEST_GET_PARAM(1);
        bsize = TEST_GET_PARAM(2);
        boundary = TEST_GET_PARAM(3);
        depth = TEST_GET_PARAM(4);
    }

  protected:
    BLOCK_SIZE bsize;
    int boundary;
    int depth;
    CdefFilterBlockFunctions cdef;
    CdefFilterBlockFunctions ref_cdef;
};
GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(CDEFBlockTest);

void test_cdef(BLOCK_SIZE bsize, int iterations, CdefFilterBlockFunctions cdef,
               CdefFilterBlockFunctions ref_cdef, int boundary, int depth) {
    assert(depth >= 8);
    const int size = 8;
    const int ysize = size + 2 * CDEF_VBORDER;
    ACMRandom rnd(12345);
    DECLARE_ALIGNED(16, uint16_t, s[ysize * CDEF_BSTRIDE]);
    DECLARE_ALIGNED(16, static uint16_t, d[size * size]);
    DECLARE_ALIGNED(16, static uint16_t, ref_d[size * size]);
    std::memset(ref_d, 0, sizeof(ref_d));
    std::memset(d, 0, sizeof(d));

    int error = 0, pristrength = 0, secstrength, dir;
    int pridamping, secdamping, bits, level, count,
        errdepth = 0, errpristrength = 0, errsecstrength = 0, errboundary = 0,
        errpridamping = 0, errsecdamping = 0;
    unsigned int pos = 0;

    const int block_width =
        ((bsize == BLOCK_8X8) || (bsize == BLOCK_8X4)) ? 8 : 4;
    const int block_height =
        ((bsize == BLOCK_8X8) || (bsize == BLOCK_4X8)) ? 8 : 4;

    const unsigned int max_pos = size * size >> static_cast<int>(depth == 8);
    for (pridamping = 3 + depth - 8;
         pridamping < 7 - 3 * !!boundary + depth - 8;
         ++pridamping) {
        for (secdamping = 3 + depth - 8;
             secdamping < 7 - 3 * !!boundary + depth - 8;
             ++secdamping) {
            for (count = 0; count < iterations; ++count) {
                for (level = 0; level < (1 << depth) && !error;
                     level += (2 + 6 * !!boundary) << (depth - 8)) {
                    for (bits = 1; bits <= depth && !error;
                         bits += 1 + 3 * !!boundary) {
                        for (unsigned int i = 0; i < sizeof(s) / sizeof(*s);
                             ++i) {
                            s[i] = clamp(
                                (rnd.Rand16() & ((1 << bits) - 1)) + level,
                                0,
                                (1 << depth) - 1);
                        }
                        if (boundary) {
                            if (boundary & 1) {  // Left
                                for (int i = 0; i < ysize; ++i) {
                                    for (int j = 0; j < CDEF_HBORDER; ++j) {
                                        s[i * CDEF_BSTRIDE + j] =
                                            CDEF_VERY_LARGE;
                                    }
                                }
                            }
                            if (boundary & 2) {  // Right
                                for (int i = 0; i < ysize; ++i) {
                                    for (int j = CDEF_HBORDER + size;
                                         j < CDEF_BSTRIDE;
                                         ++j) {
                                        s[i * CDEF_BSTRIDE + j] =
                                            CDEF_VERY_LARGE;
                                    }
                                }
                            }
                            if (boundary & 4) {  // Above
                                for (int i = 0; i < CDEF_VBORDER; ++i) {
                                    for (int j = 0; j < CDEF_BSTRIDE; ++j) {
                                        s[i * CDEF_BSTRIDE + j] =
                                            CDEF_VERY_LARGE;
                                    }
                                }
                            }
                            if (boundary & 8) {  // Below
                                for (int i = CDEF_VBORDER + size; i < ysize;
                                     ++i) {
                                    for (int j = 0; j < CDEF_BSTRIDE; ++j) {
                                        s[i * CDEF_BSTRIDE + j] =
                                            CDEF_VERY_LARGE;
                                    }
                                }
                            }
                        }
                        for (dir = 0; dir < 8; ++dir) {
                            for (pristrength = 0;
                                 pristrength <= 19 << (depth - 8) && !error;
                                 pristrength += (1 + 4 * !!boundary)
                                                << (depth - 8)) {
                                if (pristrength == 16) {
                                    pristrength = 19;
                                }
                                for (secstrength = 0;
                                     secstrength <= 4 << (depth - 8) && !error;
                                     secstrength += 1 << (depth - 8)) {
                                    if (secstrength == 3 << (depth - 8)) {
                                        continue;
                                    }

                                    const int strength_index =
                                        (secstrength == 0) |
                                        ((pristrength == 0) << 1);

                                    if (cdef[strength_index] == nullptr) {
                                        continue;
                                    }

                                    ref_cdef[strength_index](
                                        ref_d,
                                        size,
                                        s + CDEF_HBORDER +
                                            CDEF_VBORDER * CDEF_BSTRIDE,
                                        pristrength,
                                        secstrength,
                                        dir,
                                        pridamping,
                                        secdamping,
                                        depth - 8,
                                        block_width,
                                        block_height);
                                    // If cdef and ref_cdef are the same, we're
                                    // just testing speed
                                    if (cdef[0] != ref_cdef[0]) {
                                        cdef[strength_index](
                                            d,
                                            size,
                                            s + CDEF_HBORDER +
                                                CDEF_VBORDER * CDEF_BSTRIDE,
                                            pristrength,
                                            secstrength,
                                            dir,
                                            pridamping,
                                            secdamping,
                                            depth - 8,
                                            block_width,
                                            block_height);
                                    }
                                    if (ref_cdef[0] != cdef[0]) {
                                        for (pos = 0; pos < max_pos && !error;
                                             ++pos) {
                                            error = ref_d[pos] != d[pos];
                                            errdepth = depth;
                                            errpristrength = pristrength;
                                            errsecstrength = secstrength;
                                            errboundary = boundary;
                                            errpridamping = pridamping;
                                            errsecdamping = secdamping;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    --pos;
    EXPECT_EQ(0, error) << "Error: CDEFBlockTest, SIMD and C mismatch."
                        << std::endl
                        << "First error at " << pos % size << "," << pos / size
                        << " (" << static_cast<int16_t>(ref_d[pos]) << " : "
                        << static_cast<int16_t>(d[pos]) << ") " << std::endl
                        << "pristrength: " << errpristrength << std::endl
                        << "pridamping: " << errpridamping << std::endl
                        << "secstrength: " << errsecstrength << std::endl
                        << "secdamping: " << errsecdamping << std::endl
                        << "depth: " << errdepth << std::endl
                        << "size: " << bsize << std::endl
                        << "boundary: " << errboundary << std::endl
                        << std::endl;
}

TEST_P(CDEFBlockTest, TestSIMDNoMismatch) {
    test_cdef(bsize, 1, cdef, ref_cdef, boundary, depth);
}

#if HAVE_SSE2 || HAVE_SSSE3 || HAVE_SSE4_1 || HAVE_AVX2 || HAVE_NEON
static const CdefFilterBlockFunctions kCdefFilterHighbdFuncC[] = {
    {av2_cdef_filter_16_0_c,
     av2_cdef_filter_16_1_c,
     av2_cdef_filter_16_2_c,
     av2_cdef_filter_16_3_c}};
#endif

#if HAVE_SSE2
static const CdefFilterBlockFunctions kCdefFilterHighbdFuncSse2[] = {
    {av2_cdef_filter_16_0_sse2,
     av2_cdef_filter_16_1_sse2,
     av2_cdef_filter_16_2_sse2,
     av2_cdef_filter_16_3_sse2}};

INSTANTIATE_TEST_SUITE_P(
    SSE2, CDEFBlockTest,
    ::testing::Combine(::testing::ValuesIn(kCdefFilterHighbdFuncSse2),
                       ::testing::ValuesIn(kCdefFilterHighbdFuncC),
                       ::testing::Values(BLOCK_4X4, BLOCK_4X8, BLOCK_8X4,
                                         BLOCK_8X8),
                       ::testing::Range(0, 16), ::testing::Range(8, 13, 2)));
#endif

#if HAVE_SSSE3
static const CdefFilterBlockFunctions kCdefFilterHighbdFuncSsse3[] = {
    {av2_cdef_filter_16_0_ssse3,
     av2_cdef_filter_16_1_ssse3,
     av2_cdef_filter_16_2_ssse3,
     av2_cdef_filter_16_3_ssse3}};

INSTANTIATE_TEST_SUITE_P(
    SSSE3, CDEFBlockTest,
    ::testing::Combine(::testing::ValuesIn(kCdefFilterHighbdFuncSsse3),
                       ::testing::ValuesIn(kCdefFilterHighbdFuncC),
                       ::testing::Values(BLOCK_4X4, BLOCK_4X8, BLOCK_8X4,
                                         BLOCK_8X8),
                       ::testing::Range(0, 16), ::testing::Range(8, 13, 2)));
#endif

#if HAVE_SSE4_1
static const CdefFilterBlockFunctions kCdefFilterHighbdFuncSse4_1[] = {
    {av2_cdef_filter_16_0_sse4_1,
     av2_cdef_filter_16_1_sse4_1,
     av2_cdef_filter_16_2_sse4_1,
     av2_cdef_filter_16_3_sse4_1}};

INSTANTIATE_TEST_SUITE_P(
    SSE4_1, CDEFBlockTest,
    ::testing::Combine(::testing::ValuesIn(kCdefFilterHighbdFuncSse4_1),
                       ::testing::ValuesIn(kCdefFilterHighbdFuncC),
                       ::testing::Values(BLOCK_4X4, BLOCK_4X8, BLOCK_8X4,
                                         BLOCK_8X8),
                       ::testing::Range(0, 16), ::testing::Range(8, 13, 2)));
#endif

#if HAVE_AVX2
static const CdefFilterBlockFunctions kCdefFilterHighbdFuncAvx2[] = {
    {av2_cdef_filter_16_0_avx2,
     av2_cdef_filter_16_1_avx2,
     av2_cdef_filter_16_2_avx2,
     av2_cdef_filter_16_3_avx2}};

INSTANTIATE_TEST_SUITE_P(
    AVX2, CDEFBlockTest,
    ::testing::Combine(::testing::ValuesIn(kCdefFilterHighbdFuncAvx2),
                       ::testing::ValuesIn(kCdefFilterHighbdFuncC),
                       ::testing::Values(BLOCK_4X4, BLOCK_4X8, BLOCK_8X4,
                                         BLOCK_8X8),
                       ::testing::Range(0, 16), ::testing::Range(8, 13, 2)));
#endif

#if HAVE_NEON
static const CdefFilterBlockFunctions kCdefFilterHighbdFuncNeon[] = {
    {av2_cdef_filter_16_0_neon,
     av2_cdef_filter_16_1_neon,
     av2_cdef_filter_16_2_neon,
     av2_cdef_filter_16_3_neon}};

INSTANTIATE_TEST_SUITE_P(
    NEON, CDEFBlockTest,
    ::testing::Combine(::testing::ValuesIn(kCdefFilterHighbdFuncNeon),
                       ::testing::ValuesIn(kCdefFilterHighbdFuncC),
                       ::testing::Values(BLOCK_4X4, BLOCK_4X8, BLOCK_8X4,
                                         BLOCK_8X8),
                       ::testing::Range(0, 16), ::testing::Range(8, 13, 2)));
#endif

#if HAVE_SVE
static const CdefFilterBlockFunctions kCdefFilterHighbdFuncSve[] = {
    {av2_cdef_filter_16_0_sve,
     av2_cdef_filter_16_1_sve,
     av2_cdef_filter_16_2_sve,
     nullptr}};

INSTANTIATE_TEST_SUITE_P(
    SVE, CDEFBlockTest,
    ::testing::Combine(::testing::ValuesIn(kCdefFilterHighbdFuncSve),
                       ::testing::ValuesIn(kCdefFilterHighbdFuncC),
                       ::testing::Values(BLOCK_4X4, BLOCK_4X8, BLOCK_8X4,
                                         BLOCK_8X8),
                       ::testing::Range(0, 16), ::testing::Range(8, 13, 2)));
#endif

}  // namespace
