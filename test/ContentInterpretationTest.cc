/*
 * Copyright (c) 2026, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at https://www.aomedia.org/license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

/******************************************************************************
 * @file ContentInterpretationTest.cc
 *
 * @brief Unit tests of the content interpretation OBU (color description and
 * chroma sample position): svt_avm_encode_ci(). The expected bytes are the ones
 * that the AV2 v1.0.0 reference encoder writes for the same values.
 ******************************************************************************/

#include <cstdint>
#include <cstring>
#include <vector>

#include "gtest/gtest.h"
#include "avm_bitstream.h"
#include "bitstream_unit.h"
#include "ec_object.h"
#include "sequence_control_set.h"

namespace {

struct CiCase {
    const char* name;
    int cp, tc, mc;
    SvtColorRange range;
    SvtChromaSamplePosition csp;
    SvtColorFormat format;
    std::vector<uint8_t> obu;
};

std::vector<uint8_t> encode_ci(const CiCase& c) {
    // Too large for the stack
    std::vector<uint64_t> scs_mem(sizeof(SequenceControlSet) / 8 + 1, 0);
    SequenceControlSet* scs =
        reinterpret_cast<SequenceControlSet*>(scs_mem.data());
    SvtAv2EncConfiguration& cfg = scs->static_config;
    cfg.color_primaries = static_cast<SvtColorPrimaries>(c.cp);
    cfg.transfer_characteristics =
        static_cast<SvtTransferCharacteristics>(c.tc);
    cfg.matrix_coefficients = static_cast<SvtMatrixCoefficients>(c.mc);
    cfg.color_range = c.range;
    cfg.chroma_sample_position = c.csp;
    cfg.encoder_color_format = c.format;

    uint8_t buffer[64] = {0};
    OutputBitstreamUnit unit;
    memset(&unit, 0, sizeof(unit));
    unit.buffer_begin_av1 = buffer;
    unit.buffer_av1 = buffer;
    Bitstream bitstream;
    memset(&bitstream, 0, sizeof(bitstream));
    bitstream.output_bitstream_ptr = &unit;
    EXPECT_EQ(svt_avm_encode_ci(&bitstream, scs), SVT_ErrorNone);
    return std::vector<uint8_t>(buffer, unit.buffer_av1);
}

constexpr SvtColorRange kStudio = SVT_CR_STUDIO_RANGE;
constexpr SvtColorRange kFull = SVT_CR_FULL_RANGE;

TEST(ContentInterpretationTest, GoldenBytes) {
    const CiCase cases[] = {
        // Nothing to signal: no OBU
        {"default", 2, 2, 2, kStudio, SVT_CSP_UNKNOWN, SVT_YUV420, {}},
        {"reserved_csp", 2, 2, 2, kStudio, SVT_CSP_RESERVED, SVT_YUV420, {}},
        {"csp_444", 2, 2, 2, kStudio, SVT_CSP_VERTICAL, SVT_YUV444, {}},
        {"hlg_left",
         9,
         18,
         9,
         kStudio,
         SVT_CSP_VERTICAL,
         SVT_YUV420,
         {0x03, 0x60, 0x30, 0x6d}},
        {"pq_topleft",
         9,
         16,
         9,
         kStudio,
         SVT_CSP_COLOCATED,
         SVT_YUV420,
         {0x04, 0x60, 0x30, 0x46, 0xd0}},
        {"bt709",
         1,
         1,
         1,
         kStudio,
         SVT_CSP_UNKNOWN,
         SVT_YUV420,
         {0x03, 0x60, 0x20, 0x24}},
        {"bt709_full",
         1,
         1,
         1,
         kFull,
         SVT_CSP_UNKNOWN,
         SVT_YUV420,
         {0x03, 0x60, 0x20, 0x34}},
        {"srgb_444",
         1,
         13,
         0,
         kFull,
         SVT_CSP_UNKNOWN,
         SVT_YUV444,
         {0x03, 0x60, 0x20, 0x8a}},
        {"sycc",
         1,
         13,
         5,
         kFull,
         SVT_CSP_UNKNOWN,
         SVT_YUV420,
         {0x03, 0x60, 0x20, 0x9a}},
        {"bt601_explicit",
         6,
         6,
         6,
         kStudio,
         SVT_CSP_VERTICAL,
         SVT_YUV420,
         {0x06, 0x60, 0x30, 0x00, 0xc0, 0xc0, 0xcd}},
        {"primaries_only",
         9,
         2,
         2,
         kStudio,
         SVT_CSP_UNKNOWN,
         SVT_YUV420,
         {0x06, 0x60, 0x20, 0x01, 0x20, 0x40, 0x44}},
        {"full_range_only",
         2,
         2,
         2,
         kFull,
         SVT_CSP_UNKNOWN,
         SVT_YUV420,
         {0x06, 0x60, 0x20, 0x00, 0x40, 0x40, 0x54}},
        {"left_only",
         2,
         2,
         2,
         kStudio,
         SVT_CSP_VERTICAL,
         SVT_YUV420,
         {0x03, 0x60, 0x10, 0xd0}},
        {"left_422",
         2,
         2,
         2,
         kStudio,
         SVT_CSP_VERTICAL,
         SVT_YUV422,
         {0x03, 0x60, 0x10, 0xd0}},
        // With 4:2:2 only the horizontal position exists
        {"topleft_422",
         2,
         2,
         2,
         kStudio,
         SVT_CSP_COLOCATED,
         SVT_YUV422,
         {0x03, 0x60, 0x10, 0xd0}},
    };
    for (const CiCase& c : cases)
        EXPECT_EQ(encode_ci(c), c.obu) << c.name;
}

}  // namespace
