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

extern const uint8_t        intra_mode_context[SV1_INTRA_MODES];

// Transform block width in unit
extern const int32_t svt_tx_size_wide_unit[SV1_TX_SIZES_ALL];
// Transform block height in unit
extern const int32_t svt_tx_size_high_unit[SV1_TX_SIZES_ALL];

extern const TxSize  svt_sub_tx_size_map[SV1_TX_SIZES_ALL];
extern const TX_SIZE blk_size_to_tx_size[BLOCK_SIZES_ALL];
extern const int32_t SV1_tx_size_wide[SV1_TX_SIZES_ALL];
// Transform block height in pixels
extern const int32_t SV1_tx_size_high[SV1_TX_SIZES_ALL];
// Transform block width in log2
extern const int32_t SV1_tx_size_wide_log2[SV1_TX_SIZES_ALL];
// Transform block height in log2
extern const int32_t SV1_tx_size_high_log2[SV1_TX_SIZES_ALL];

extern const int32_t av1_ext_tx_used[SV1_EXT_TX_SET_TYPES][TX_TYPES];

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

// AV2 does not clamp the chroma TX size the way AV1 does: no av1_get_adjusted_tx_size here.
static INLINE TxSize svt_av2_get_max_uv_txsize(BLOCK_SIZE bsize, int32_t subsampling_x, int32_t subsampling_y) {
    const BLOCK_SIZE plane_bsize = get_plane_block_size(bsize, subsampling_x, subsampling_y);
    return plane_bsize < BLOCK_SIZES_ALL ? (TxSize)max_txsize_rect_lookup[plane_bsize] : SV1_TX_INVALID;
}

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
