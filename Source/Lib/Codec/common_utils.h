/*
 * Copyright(c) 2019 Netflix, Inc.
 * Copyright (c) 2019, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
 */

#ifndef common_utils_h
#define common_utils_h

#include "definitions.h"
#include "block_structures.h"
#include "avm_compat/av2/common/common_data.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const PredictionMode g_uv2y[16];
extern const uint8_t        intra_mode_context[SV1_INTRA_MODES];

// Transform block width in unit
extern const int32_t svt_tx_size_wide_unit[SV1_TX_SIZES_ALL];
// Transform block height in unit
extern const int32_t svt_tx_size_high_unit[SV1_TX_SIZES_ALL];

extern const TxSize  svt_sub_tx_size_map[SV1_TX_SIZES_ALL];
extern const TxSize  SV1_txsize_sqr_map[SV1_TX_SIZES_ALL];
extern const TxSize  SV1_txsize_sqr_up_map[SV1_TX_SIZES_ALL];
extern const TX_SIZE blk_size_to_tx_size[BLOCK_SIZES_ALL];
extern const int32_t SV1_tx_size_wide[SV1_TX_SIZES_ALL];
// Transform block height in pixels
extern const int32_t SV1_tx_size_high[SV1_TX_SIZES_ALL];
// Transform block width in log2
extern const int32_t SV1_tx_size_wide_log2[SV1_TX_SIZES_ALL];
// Transform block height in log2
extern const int32_t SV1_tx_size_high_log2[SV1_TX_SIZES_ALL];

extern const int32_t av1_ext_tx_used[SV1_EXT_TX_SET_TYPES][TX_TYPES];

static INLINE SV1_TxSetType get_ext_tx_set_type(TxSize tx_size, int32_t is_inter, int32_t use_reduced_set) {
    const TxSize tx_size_sqr_up = SV1_txsize_sqr_up_map[tx_size];

    if (tx_size_sqr_up > SV1_TX_32X32) {
        return SV1_EXT_TX_SET_DCTONLY;
    }
    if (tx_size_sqr_up == SV1_TX_32X32) {
        return is_inter ? SV1_EXT_TX_SET_DCT_IDTX : SV1_EXT_TX_SET_DCTONLY;
    }
    if (use_reduced_set) {
        return is_inter ? SV1_EXT_TX_SET_DCT_IDTX : SV1_EXT_TX_SET_DTT4_IDTX;
    }
    const TxSize tx_size_sqr = SV1_txsize_sqr_map[tx_size];
    if (is_inter) {
        return (tx_size_sqr == SV1_TX_16X16 ? SV1_EXT_TX_SET_DTT9_IDTX_1DDCT : SV1_EXT_TX_SET_ALL16);
    } else {
        return (tx_size_sqr == SV1_TX_16X16 ? SV1_EXT_TX_SET_DTT4_IDTX : SV1_EXT_TX_SET_DTT4_IDTX_1DDCT);
    }
}

static INLINE uint8_t* SV1_set_levels(uint8_t* const levels_buf, const int32_t width) {
    return levels_buf + SV1_TX_PAD_TOP * (width + SV1_TX_PAD_HOR);
}

static INLINE TxSize av1_get_adjusted_tx_size(TxSize tx_size) {
    switch (tx_size) {
    case SV1_TX_64X64:
    case SV1_TX_64X32:
    case SV1_TX_32X64:
        return SV1_TX_32X32;
    case SV1_TX_64X16:
        return SV1_TX_32X16;
    case SV1_TX_16X64:
        return SV1_TX_16X32;
    default:
        return tx_size;
    }
}

static INLINE int SV1_get_txb_bwl(TxSize tx_size) {
    tx_size = av1_get_adjusted_tx_size(tx_size);
    return SV1_tx_size_wide_log2[tx_size];
}

static INLINE int SV1_get_txb_wide(TxSize tx_size) {
    tx_size = av1_get_adjusted_tx_size(tx_size);
    return SV1_tx_size_wide[tx_size];
}

static INLINE int SV1_get_txb_high(TxSize tx_size) {
    tx_size = av1_get_adjusted_tx_size(tx_size);
    return SV1_tx_size_high[tx_size];
}

static INLINE PredictionMode SV1_get_uv_mode(UvPredictionMode mode) {
    assert(mode < UV_INTRA_MODES);
    return g_uv2y[mode];
}

// AV2 does not clamp the chroma TX size the way AV1 does: no av1_get_adjusted_tx_size here.
static INLINE TxSize svt_av2_get_max_uv_txsize(BLOCK_SIZE bsize, int32_t subsampling_x, int32_t subsampling_y) {
    const BLOCK_SIZE plane_bsize = get_plane_block_size(bsize, subsampling_x, subsampling_y);
    return plane_bsize < BLOCK_SIZES_ALL ? (TxSize)max_txsize_rect_lookup[plane_bsize] : SV1_TX_INVALID;
}

static INLINE TxSize av1_get_max_uv_txsize(BLOCK_SIZE bsize, int32_t subsampling_x, int32_t subsampling_y) {
    const BLOCK_SIZE plane_bsize = get_plane_block_size(bsize, subsampling_x, subsampling_y);
    TxSize           uv_tx       = SV1_TX_INVALID;
    if (plane_bsize < BLOCK_SIZES_ALL) {
        uv_tx = (TxSize)max_txsize_rect_lookup[plane_bsize];
    }
    return av1_get_adjusted_tx_size(uv_tx);
}

// bsize is the luma bsize.
static INLINE TxSize av1_get_tx_size(BLOCK_SIZE bsize, int plane /*, const MacroBlockD *xd*/) {
    //const MbModeInfo *mbmi = xd->mi[0];
    // if (xd->lossless[mbmi->segment_id]) return SV1_TX_4X4;
    if (plane == 0) {
        return (TxSize)blk_size_to_tx_size[bsize];
    }
    // const MacroblockdPlane *pd = &xd->plane[plane];

    uint32_t ss_x = plane > 0 ? 1 : 0;
    uint32_t ss_y = plane > 0 ? 1 : 0;
    return av1_get_max_uv_txsize(bsize, ss_x, ss_y);
}

extern const PartitionType from_shape_to_part[SV1_EXT_PARTITION_TYPES];

/* clang-format off */

static INLINE bool is_chroma_reference(int mi_row, int mi_col, BLOCK_SIZE bsize, int ss_x, int ss_y) {
    const int bw = mi_size_wide[bsize];
    const int bh = mi_size_high[bsize];
    return ((mi_row & 0x01) || !(bh & 0x01) || !ss_y) &&
        ((mi_col & 0x01) || !(bw & 0x01) || !ss_x);
}

#ifdef __cplusplus
}
#endif
#endif //common_utils_h
