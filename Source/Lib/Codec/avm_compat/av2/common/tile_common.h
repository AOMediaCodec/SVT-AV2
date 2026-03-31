/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause
 * Clear License was not distributed with this source code in the LICENSE file,
 * you can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.
 * If the Alliance for Open Media Patent License 1.0 was not distributed with
 * this source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

/*
 * SVT2 compat stub for av2/common/tile_common.h
 * Ported from avm-a/av2/common/tile_common.h — minimal subset needed by
 * the AVM OBU writer (avm_bitstream.c / tile_common.c).
 * Simplified: no level/tier tile-width constraints, 1-tile path only active.
 */

#ifndef AVM_AV2_COMMON_TILE_COMMON_H_
#define AVM_AV2_COMMON_TILE_COMMON_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "../../config/avm_config.h"

/* Forward declarations — full struct bodies are in av2_common_int.h. */
struct CommonTileParams;
struct TileInfoSyntax;

/* tile_log2: smallest k >= 0 such that (blk_size << k) >= target.
 * Guarded so it coexists with the identical definition in block_structures.h
 * when both headers end up in the same translation unit. */
#ifndef TILE_LOG2_DEFINED
#define TILE_LOG2_DEFINED
static INLINE int tile_log2(int blk_size, int target) {
    int k;
    for (k = 0; (blk_size << k) < target; k++) {}
    return k;
}
#endif /* TILE_LOG2_DEFINED */

/* Populate tile-grid bounds (sb_cols/rows, log2 limits) from MI dimensions. */
void av2_get_tile_limits(struct CommonTileParams *tiles,
                         int mi_rows, int mi_cols, int mib_size_log2);

/* Convenience wrapper: converts frame pixel dimensions to MI units then
 * calls av2_get_tile_limits on tiles->tile_info.
 * Mirrors avm-a/av2/common/tile_common.h:av2_get_seq_tile_limits
 * (simplified: no seq_mib_size_log2 / level / tier args). */
void av2_get_seq_tile_limits(struct TileInfoSyntax *tiles,
                              int frame_height, int frame_width,
                              int mib_size_log2);

/* Fill col_start_sb[] / tiles->cols from the current log2_cols setting. */
void av2_calculate_tile_cols(struct CommonTileParams *tiles);

/* Fill row_start_sb[] / tiles->rows from the current log2_rows setting. */
void av2_calculate_tile_rows(struct CommonTileParams *tiles);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* AVM_AV2_COMMON_TILE_COMMON_H_ */
