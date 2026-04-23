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
 * SVT2 compat — av2/common/tile_common.c
 * Minimal port of avm-a/av2/common/tile_common.c.
 *
 * Only the 1-tile (log2_cols = log2_rows = 0) uniform-spacing path is
 * active; multi-tile and level/tier-constrained paths are AVM_FUTURE stubs.
 */

/* av2_common_int.h brings in CommonTileParams, TileInfoSyntax,
 * AVMMIN/AVMMAX, ALIGN_POWER_OF_TWO, AV2_MAX_TILE_COLS/ROWS,
 * MI_SIZE_LOG2 (via enums.h). */
/* definitions.h must come first — it defines EbBitDepth (EB_EIGHT_BIT etc.)
 * which quant_common.h references through av2_common_int.h -> blockd.h. */
#include "definitions.h"
#include "av2_common_int.h"
#include "tile_common.h"

void svt_av2_tile_set_row(TileInfo* tile, const AV2_COMMON* cm, int row);
void svt_av2_tile_set_col(TileInfo* tile, const AV2_COMMON* cm, int col);

/* ---------------------------------------------------------------------- */
void svt_av2_tile_init(TileInfo* tile, const AV2_COMMON* cm, int row, int col) {
    svt_av2_tile_set_row(tile, cm, row);
    svt_av2_tile_set_col(tile, cm, col);
}

void svt_av2_get_tile_limits(struct CommonTileParams* tiles, int mi_rows, int mi_cols, int mib_size_log2) {
    tiles->mib_size_log2 = mib_size_log2;
    tiles->mi_rows       = mi_rows;
    tiles->mi_cols       = mi_cols;

    const int aligned_cols = ALIGN_POWER_OF_TWO(mi_cols, mib_size_log2);
    const int aligned_rows = ALIGN_POWER_OF_TWO(mi_rows, mib_size_log2);
    tiles->sb_cols         = aligned_cols >> mib_size_log2;
    tiles->sb_rows         = aligned_rows >> mib_size_log2;

    /* Simplified: max tile width = whole frame (no level/tier constraint).
     * AVM_FUTURE: call get_max_tile_width/get_max_tile_area for full support. */
    tiles->max_width_sb  = tiles->sb_cols;
    tiles->max_height_sb = tiles->sb_rows;

    tiles->min_log2_cols = tile_log2(tiles->max_width_sb, tiles->sb_cols);
    tiles->max_log2_cols = tile_log2(1, AVMMIN(tiles->sb_cols, AV2_MAX_TILE_COLS));
    tiles->max_log2_rows = tile_log2(1, AVMMIN(tiles->sb_rows, AV2_MAX_TILE_ROWS));
    tiles->min_log2 = AVMMAX(tile_log2(tiles->sb_cols * tiles->sb_rows, tiles->max_width_sb * tiles->max_height_sb),
                             tiles->min_log2_cols);
    /* AVM_FUTURE: level/tier constraints would tighten min_log2 further. */
    tiles->min_log2_rows = AVMMAX(tiles->min_log2 - tiles->max_log2_cols, 0);
}

/* Mirrors avm-a/av2/common/tile_common.c:svt_av2_get_seq_tile_limits.
 * Simplified signature: no seq_mib_size_log2 / seq_level_idx / seq_tier. */
void svt_av2_get_seq_tile_limits(struct TileInfoSyntax* tiles, int frame_height, int frame_width, int mib_size_log2) {
    const int cm_mi_rows = ALIGN_POWER_OF_TWO(frame_height, 3) >> MI_SIZE_LOG2;
    const int cm_mi_cols = ALIGN_POWER_OF_TWO(frame_width, 3) >> MI_SIZE_LOG2;
    svt_av2_get_tile_limits(&tiles->tile_info, cm_mi_rows, cm_mi_cols, mib_size_log2);
}

void svt_av2_calculate_tile_cols(struct CommonTileParams* tiles) {
    if (tiles->uniform_spacing) {
        const int tile_cols = 1 << tiles->log2_cols;
        const int size_sb   = (tiles->sb_cols + tile_cols - 1) >> tiles->log2_cols;
        int       start     = 0;
        for (int i = 0; i < tile_cols && start < tiles->sb_cols; i++) {
            tiles->col_start_sb[i] = start;
            start += size_sb;
        }
        tiles->cols                      = tile_cols;
        tiles->col_start_sb[tiles->cols] = tiles->sb_cols;
        tiles->width                     = AVMMIN(size_sb << tiles->mib_size_log2, tiles->mi_cols);
        tiles->min_inner_width           = (tiles->cols > 1) ? tiles->width : 0;
        /* Update row log2 bounds based on achieved col count. */
        tiles->min_log2_rows = AVMMAX(tiles->min_log2 - tiles->log2_cols, 0);
        tiles->max_height_sb = tiles->sb_rows >> tiles->min_log2_rows;
    }
    /* AVM_FUTURE: non-uniform (explicit widths) path. */
}

void svt_av2_calculate_tile_rows(struct CommonTileParams* tiles) {
    if (tiles->uniform_spacing) {
        const int tile_rows = 1 << tiles->log2_rows;
        const int size_sb   = (tiles->sb_rows + tile_rows - 1) >> tiles->log2_rows;
        int       start     = 0;
        for (int i = 0; i < tile_rows && start < tiles->sb_rows; i++) {
            tiles->row_start_sb[i] = start;
            start += size_sb;
        }
        tiles->rows                      = tile_rows;
        tiles->row_start_sb[tiles->rows] = tiles->sb_rows;
        tiles->height                    = AVMMIN(size_sb << tiles->mib_size_log2, tiles->mi_rows);
    }
    /* AVM_FUTURE: non-uniform path. */
}

void svt_av2_tile_set_row(TileInfo* tile, const AV2_COMMON* cm, int row) {
    assert(row < cm->tiles.rows);
    int mi_row_start   = cm->tiles.row_start_sb[row] << cm->mib_size_log2;
    int mi_row_end     = cm->tiles.row_start_sb[row + 1] << cm->mib_size_log2;
    tile->tile_row     = row;
    tile->mi_row_start = mi_row_start;
    tile->mi_row_end   = AVMMIN(mi_row_end, cm->mi_params.mi_rows);
    assert(tile->mi_row_end > tile->mi_row_start);
}

void svt_av2_tile_set_col(TileInfo* tile, const AV2_COMMON* cm, int col) {
    assert(col < cm->tiles.cols);
    int mi_col_start   = cm->tiles.col_start_sb[col] << cm->mib_size_log2;
    int mi_col_end     = cm->tiles.col_start_sb[col + 1] << cm->mib_size_log2;
    tile->tile_col     = col;
    tile->mi_col_start = mi_col_start;
    tile->mi_col_end   = AVMMIN(mi_col_end, cm->mi_params.mi_cols);
    assert(tile->mi_col_end > tile->mi_col_start);
}
