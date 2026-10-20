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
 * @file AvmCrc32cHashTest.cc
 *
 * @brief Unit test for the hardware CRC-32C hashes against the C reference:
 * - av2_get_crc32c_value / av2_get_crc32c_rev_value (intrabc hash tables)
 * - av2_tx_cache_hash (transform search result cache)
 *
 ******************************************************************************/

#include <stdint.h>
#include <string.h>

#include "gtest/gtest.h"
#include "aom_dsp_rtcd.h"
#include "common_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/encoder/hash.h"
#include "random.h"

using svt_av2_test_tool::SVTRandom;
namespace {

using Crc32cFunc = uint32_t (*)(void *crc_calculator, uint8_t *p, size_t len);
using TxCacheHashFunc = uint64_t (*)(const int16_t *residual, int stride,
                                     int tx_w, int tx_h, int qindex,
                                     int txb_skip_ctx, int dc_sign_ctx);

struct Crc32cHashParam {
    Crc32cFunc crc32c;
    Crc32cFunc crc32c_rev;
    TxCacheHashFunc tx_cache_hash;
    SvtCpuFlags required;
};

class AvmCrc32cHashTest : public ::testing::TestWithParam<Crc32cHashParam> {
  public:
    AvmCrc32cHashTest() : rnd_(0, 0xFFFF), p_(GetParam()) {
    }

    void SetUp() override {
        const SvtCpuFlags caps = svt_aom_get_cpu_flags_to_use();
        if ((caps & p_.required) != p_.required) {
            GTEST_SKIP() << "CPU lacks the instruction set of this kernel";
        }
        av2_crc32c_calculator_init(&calc_);
    }

  protected:
    SVTRandom rnd_;
    Crc32cHashParam p_;
    CRC32C calc_;
};

TEST_P(AvmCrc32cHashTest, Crc32cMatchesC) {
    // Every length up to 300 bytes at every start alignment within 8 bytes.
    uint8_t buf[320 + 8];
    for (int iter = 0; iter < 4; ++iter) {
        for (size_t i = 0; i < sizeof(buf); ++i)
            buf[i] = iter == 1 ? 0xFF : (uint8_t)rnd_.random();
        for (int offset = 0; offset < 8; ++offset) {
            for (size_t len = 0; len <= 300; ++len) {
                uint8_t *p = buf + offset;
                ASSERT_EQ(av2_get_crc32c_value_c(&calc_, p, len),
                          p_.crc32c(&calc_, p, len))
                    << "offset " << offset << " len " << len;
                ASSERT_EQ(av2_get_crc32c_rev_value_c(&calc_, p, len),
                          p_.crc32c_rev(&calc_, p, len))
                    << "offset " << offset << " len " << len;
            }
        }
    }
}

TEST_P(AvmCrc32cHashTest, TxCacheHashMatchesC) {
    static const int kSizes[] = {4, 8, 16, 32, 64};
    int16_t residual[64 * 80];
    for (int iter = 0; iter < 20; ++iter) {
        for (size_t i = 0; i < sizeof(residual) / sizeof(residual[0]); ++i)
            residual[i] = iter == 0 ? -32768 : (int16_t)rnd_.random();
        for (int w : kSizes) {
            for (int h : kSizes) {
                for (int stride : {w, w + 4, 80}) {
                    if (stride < w)
                        continue;
                    const int qindex = rnd_.random() % 256;
                    const int skip_ctx = rnd_.random() % 13;
                    const int dc_ctx = rnd_.random() % 3;
                    ASSERT_EQ(
                        av2_tx_cache_hash_c(
                            residual, stride, w, h, qindex, skip_ctx, dc_ctx),
                        p_.tx_cache_hash(
                            residual, stride, w, h, qindex, skip_ctx, dc_ctx))
                        << w << "x" << h << " stride " << stride;
                }
            }
        }
    }
}

GTEST_ALLOW_UNINSTANTIATED_PARAMETERIZED_TEST(AvmCrc32cHashTest);

#ifdef ARCH_X86_64
INSTANTIATE_TEST_SUITE_P(SSE4_2, AvmCrc32cHashTest,
                         ::testing::Values(Crc32cHashParam{
                             av2_get_crc32c_value_sse4_2,
                             av2_get_crc32c_rev_value_sse4_2,
                             av2_tx_cache_hash_sse4_2,
                             SVT_CPU_FLAGS_SSE4_2}));
#endif  // ARCH_X86_64

#if ARCH_AARCH64 && HAVE_ARM_CRC32
INSTANTIATE_TEST_SUITE_P(ARM_CRC32, AvmCrc32cHashTest,
                         ::testing::Values(Crc32cHashParam{
                             av2_get_crc32c_value_arm_crc32,
                             av2_get_crc32c_rev_value_arm_crc32,
                             av2_tx_cache_hash_arm_crc32,
                             SVT_CPU_FLAGS_ARM_CRC32}));
#endif  // ARCH_AARCH64 && HAVE_ARM_CRC32

}  // namespace
