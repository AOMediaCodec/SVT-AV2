/*
 * Copyright(c) 2026 Alliance for Open Media. All rights reserved.
 *
 * This source code is subject to the terms of the BSD 2 Clause License and the
 * Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License was
 * not distributed with this source code in the LICENSE file, you can obtain it
 * at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/patent-license.
 */

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "bitstream_unit.h"
#include "ec_object.h"
#include "entropy_coding.h"
#include "gtest/gtest.h"
#include "svt_av2_metadata.h"

TEST(MetadataBufferTest, GrowsBeforeWritingLargePayload) {
    constexpr uint32_t initial_size = 48;
    Bitstream bitstream{};
    ASSERT_EQ(SVT_ErrorNone, svt_aom_bitstream_ctor(&bitstream, initial_size));

    std::vector<uint8_t> payload(4096, 0x5a);
    SvtMetadataT entry{
        SVT_AV2_METADATA_TYPE_ITUT_T35, payload.data(), payload.size()};
    SvtMetadataT* entries[] = {&entry};
    SvtMetadataArrayT metadata{1, entries};

    EXPECT_EQ(SVT_ErrorNone,
              svt_aom_write_metadata_av1(
                  &bitstream, &metadata, SVT_AV2_METADATA_TYPE_ITUT_T35));

    auto* output =
        static_cast<OutputBitstreamUnit*>(bitstream.output_bitstream_ptr);
    EXPECT_GT(output->size, initial_size);
    EXPECT_GT(output->buffer_av1 - output->buffer_begin_av1,
              static_cast<ptrdiff_t>(payload.size()));

    bitstream.dctor(&bitstream);
}

namespace {
uint16_t to_be16(uint16_t x) {
    return static_cast<uint16_t>((x << 8) | (x >> 8));
}

uint32_t to_be32(uint32_t x) {
    return (x >> 24) | ((x >> 8) & 0xff00u) | ((x << 8) & 0xff0000u) |
           (x << 24);
}
}  // namespace

TEST(MetadataBufferTest, ParseMasteringDisplayValid) {
    const auto round16 = [](double v) {
        return to_be16(static_cast<uint16_t>(std::round(v * (1 << 16))));
    };

    SvtAv2MasteringDisplayInfo mdi{};
    EXPECT_EQ(1,
              svt_av2_parse_mastering_display(
                  &mdi,
                  "G(0.2650,0.6900)B(0.1500,0.0600)R(0.6800,0.3200)WP(0.3127,0."
                  "3290)L(1000.0,1)"));
    EXPECT_EQ(round16(0.2650), mdi.g.x);
    EXPECT_EQ(round16(0.6900), mdi.g.y);
    EXPECT_EQ(round16(0.1500), mdi.b.x);
    EXPECT_EQ(round16(0.0600), mdi.b.y);
    EXPECT_EQ(round16(0.6800), mdi.r.x);
    EXPECT_EQ(round16(0.3200), mdi.r.y);
    EXPECT_EQ(round16(0.3127), mdi.white_point.x);
    EXPECT_EQ(round16(0.3290), mdi.white_point.y);
    EXPECT_EQ(to_be32(static_cast<uint32_t>(std::round(1000.0 * (1 << 8)))),
              mdi.max_luma);
    EXPECT_EQ(to_be32(static_cast<uint32_t>(std::round(1.0 * (1 << 14)))),
              mdi.min_luma);

    SvtAv2MasteringDisplayInfo mdi_lower{};
    EXPECT_EQ(
        1,
        svt_av2_parse_mastering_display(&mdi_lower,
                                        "g(0.265,0.69)b(0.15,0.06)r(0.68,0.32)"
                                        "wp(0.3127,0.329)l(1000.0,0.0001)"));
    EXPECT_EQ(mdi.g.x, mdi_lower.g.x);
    EXPECT_EQ(mdi.g.y, mdi_lower.g.y);
    EXPECT_EQ(mdi.b.x, mdi_lower.b.x);
    EXPECT_EQ(mdi.b.y, mdi_lower.b.y);
    EXPECT_EQ(mdi.r.x, mdi_lower.r.x);
    EXPECT_EQ(mdi.r.y, mdi_lower.r.y);
    EXPECT_EQ(mdi.white_point.x, mdi_lower.white_point.x);
    EXPECT_EQ(mdi.white_point.y, mdi_lower.white_point.y);
    EXPECT_EQ(to_be32(static_cast<uint32_t>(std::round(1000.0 * (1 << 8)))),
              mdi_lower.max_luma);
    EXPECT_EQ(to_be32(static_cast<uint32_t>(std::round(0.0001 * (1 << 14)))),
              mdi_lower.min_luma);
}

TEST(MetadataBufferTest, ParseMasteringDisplayInvalidInputs) {
    SvtAv2MasteringDisplayInfo mdi{};
    EXPECT_EQ(0, svt_av2_parse_mastering_display(nullptr, "G(0.1,0.2)"));
    EXPECT_EQ(0, svt_av2_parse_mastering_display(&mdi, nullptr));

    const char* const invalid_inputs[] = {
        "",
        "X",
        "G(0.1,0.2) B(0.3,0.4)",
        "W",
        "WX(0.3,0.3)",
        "WP",
        "WP(0.3)",
        "G(0.1,0.2",
        "G(,0.2)",
        "G(0.1,)",
        "G(nan,0.2)",
        "G(inf,0.2)",
        "G(0.1,0.2)trailing",
    };

    for (const char* input : invalid_inputs) {
        SvtAv2MasteringDisplayInfo sentinel{};
        std::memset(&sentinel, 0xAB, sizeof(sentinel));
        mdi = sentinel;
        EXPECT_EQ(0, svt_av2_parse_mastering_display(&mdi, input))
            << "input=" << input;
        EXPECT_EQ(0, std::memcmp(&mdi, &sentinel, sizeof(mdi)))
            << "input=" << input;
    }
}

TEST(MetadataBufferTest, ParseMasteringDisplayClipsOutOfRange) {
    SvtAv2MasteringDisplayInfo mdi{};
    EXPECT_EQ(
        1,
        svt_av2_parse_mastering_display(
            &mdi, "G(-0.5,1.5)B(-1.0,2.0)R(0.0,1.0)WP(-0.1,1.2)L(-10.0,1e12)"));
    EXPECT_EQ(0, mdi.g.x);
    EXPECT_EQ(0xFFFFu, mdi.g.y);
    EXPECT_EQ(0, mdi.b.x);
    EXPECT_EQ(0xFFFFu, mdi.b.y);
    EXPECT_EQ(0, mdi.r.x);
    EXPECT_EQ(0xFFFFu, mdi.r.y);
    EXPECT_EQ(0, mdi.white_point.x);
    EXPECT_EQ(0xFFFFu, mdi.white_point.y);
    EXPECT_EQ(0u, mdi.max_luma);
    EXPECT_EQ(0xFFFFFFFFu, mdi.min_luma);
}

TEST(MetadataBufferTest, ParseContentLightLevelClipsNegative) {
    SvtContentLightLevel cll{};
    EXPECT_EQ(1, svt_av2_parse_content_light_level(&cll, "-10,70000"));
    EXPECT_EQ(0u, cll.max_cll);
    EXPECT_EQ(0xFFFFu, cll.max_fall);
}
