/*
 * Copyright(c) 2026 Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * 1.0 was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * https://www.aomedia.org/license/patent-license.
 */

#include <cstdint>

#include "gtest/gtest.h"
#include "mode_decision.h"
#include "pic_buffer_desc.h"

namespace {

PictureBufferDescInitData make_init(uint16_t width, uint16_t height,
                                    SvtBitDepth bit_depth,
                                    uint32_t buffer_enable_mask,
                                    uint16_t border = 0,
                                    bool split_mode = false) {
    PictureBufferDescInitData init = {};
    init.max_width = width;
    init.max_height = height;
    init.bit_depth = bit_depth;
    init.color_format = SVT_YUV420;
    init.buffer_enable_mask = buffer_enable_mask;
    init.border = border;
    init.split_mode = split_mode;
    return init;
}

TEST(PicBufferDescPoolTest, FixedPoolUsesAlignedNonOverlappingSlices) {
    const PictureBufferDescInitData init =
        make_init(128, 128, SVT_THIRTYTWO_BIT, PICTURE_BUFFER_DESC_FULL_MASK);
    SvtPicBufDescPool pool = {};
    ASSERT_EQ(SVT_ErrorNone, svt_aom_pic_buf_desc_pool_ctor(&pool, &init, 4));
    ASSERT_NE(nullptr, pool.backing);
    ASSERT_NE(nullptr, pool.descs);
    ASSERT_EQ(4u, pool.count);
    EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(pool.backing) % ALVALUE);

    for (uint32_t i = 0; i < pool.count; ++i) {
        const PictureBufferDesc& desc = pool.descs[i];
        EXPECT_EQ(nullptr, desc.dctor);
        EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(desc.buffer_alloc) % ALVALUE);
        EXPECT_NE(nullptr, desc.y_buffer);
        EXPECT_NE(nullptr, desc.u_buffer);
        EXPECT_NE(nullptr, desc.v_buffer);
        if (i + 1 < pool.count) {
            EXPECT_LE(desc.buffer_alloc + desc.buffer_alloc_sz,
                      pool.descs[i + 1].buffer_alloc);
        }
    }

    svt_aom_pic_buf_desc_pool_dctor(&pool);
    EXPECT_EQ(nullptr, pool.backing);
    EXPECT_EQ(nullptr, pool.descs);
    EXPECT_EQ(0u, pool.count);
    svt_aom_pic_buf_desc_pool_dctor(&pool);
}

TEST(PicBufferDescPoolTest, VariablePoolPreservesMasksAndBitDepths) {
    const PictureBufferDescInitData init[] = {
        make_init(64, 64, SVT_EIGHT_BIT, PICTURE_BUFFER_DESC_FULL_MASK),
        make_init(64, 64, SVT_TEN_BIT, PICTURE_BUFFER_DESC_CHROMA_MASK),
        make_init(64, 64, SVT_EIGHT_BIT, 0),
    };
    SvtPicBufDescPool pool = {};
    ASSERT_EQ(SVT_ErrorNone,
              svt_aom_pic_buf_desc_pool_ctor_var(&pool, init, 3));

    EXPECT_NE(nullptr, pool.descs[0].y_buffer);
    EXPECT_NE(nullptr, pool.descs[0].u_buffer);
    EXPECT_EQ(nullptr, pool.descs[1].y_buffer);
    EXPECT_NE(nullptr, pool.descs[1].u_buffer);
    EXPECT_TRUE(pool.descs[1].packed_flag);
    EXPECT_EQ(nullptr, pool.descs[2].buffer_alloc);
    EXPECT_EQ(0u, pool.descs[2].buffer_alloc_sz);

    svt_aom_pic_buf_desc_pool_dctor(&pool);
}

TEST(PicBufferDescPoolTest, SplitModeMatchesStandaloneLayout) {
    const PictureBufferDescInitData init[] = {
        make_init(64, 64, SVT_TEN_BIT, PICTURE_BUFFER_DESC_FULL_MASK, 32, true),
        make_init(
            64, 64, SVT_TEN_BIT, PICTURE_BUFFER_DESC_CHROMA_MASK, 32, true),
    };
    SvtPicBufDescPool pool = {};
    ASSERT_EQ(SVT_ErrorNone,
              svt_aom_pic_buf_desc_pool_ctor_var(&pool, init, 2));

    for (uint32_t i = 0; i < pool.count; ++i) {
        PictureBufferDesc standalone = {};
        ASSERT_EQ(SVT_ErrorNone,
                  svt_picture_buffer_desc_ctor(&standalone, (Ptr)&init[i]));
        const PictureBufferDesc& desc = pool.descs[i];
        EXPECT_EQ(standalone.buffer_alloc_sz, desc.buffer_alloc_sz);

        const auto expect_same_offset = [&](const uint8_t* pooled,
                                            const uint8_t* separate) {
            if (!separate) {
                EXPECT_EQ(nullptr, pooled);
            } else {
                ASSERT_NE(nullptr, pooled);
                EXPECT_EQ(separate - standalone.buffer_alloc,
                          pooled - desc.buffer_alloc);
                EXPECT_LT(pooled, desc.buffer_alloc + desc.buffer_alloc_sz);
            }
        };
        expect_same_offset(desc.y_buffer, standalone.y_buffer);
        expect_same_offset(desc.u_buffer, standalone.u_buffer);
        expect_same_offset(desc.v_buffer, standalone.v_buffer);
        expect_same_offset(desc.y_buffer_bit_inc, standalone.y_buffer_bit_inc);
        expect_same_offset(desc.u_buffer_bit_inc, standalone.u_buffer_bit_inc);
        expect_same_offset(desc.v_buffer_bit_inc, standalone.v_buffer_bit_inc);
        if (i + 1 < pool.count) {
            EXPECT_LE(desc.buffer_alloc + desc.buffer_alloc_sz,
                      pool.descs[i + 1].buffer_alloc);
        }

        standalone.dctor(&standalone);
    }
    svt_aom_pic_buf_desc_pool_dctor(&pool);
}

TEST(ModeDecisionCandidateBufferTest,
     ContiguousPredictionBuffersAreSimdAligned) {
    // The candidates share one sb_size x sb_size prediction buffer per plane,
    // set up as in the MD context constructor (ctx->cand_pred_buf16)
    constexpr uint32_t count = 3;
    for (const uint32_t sb_size : {64u, 128u}) {
        const size_t sb_square = static_cast<size_t>(sb_size) * sb_size;
        auto* shared = static_cast<uint16_t*>(
            svt_aom_memalign(ALVALUE, 3 * sb_square * sizeof(uint16_t)));
        ASSERT_NE(nullptr, shared);

        ModeDecisionCandidateBuffer buffers[count] = {};
        for (auto& cand_bf : buffers) {
            for (int plane = 0; plane < 3; ++plane) {
                cand_bf.pred_buf16[plane] = shared + plane * sb_square;
            }
        }
        for (const auto& cand_bf : buffers) {
            for (const uint16_t* plane : cand_bf.pred_buf16) {
                EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(plane) % 16);
            }
        }

        svt_aom_free(shared);
    }
}

TEST(PicBufferDescPoolTest, EmptyPoolDoesNotAllocate) {
    const PictureBufferDescInitData init = {};
    SvtPicBufDescPool pool = {};
    EXPECT_EQ(SVT_ErrorNone, svt_aom_pic_buf_desc_pool_ctor(&pool, &init, 0));
    EXPECT_EQ(nullptr, pool.backing);
    EXPECT_EQ(nullptr, pool.descs);
    EXPECT_EQ(0u, pool.count);
}

}  // namespace
