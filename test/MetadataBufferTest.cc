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

#include <cstdint>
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
