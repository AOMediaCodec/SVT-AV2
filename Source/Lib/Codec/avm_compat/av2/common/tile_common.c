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

#include "definitions.h"
#include "av2_common_int.h"
#include "tile_common.h"

//void av2_tile_set_row(TileInfo* tile, const AV2_COMMON* cm, int row);
//void av2_tile_set_col(TileInfo* tile, const AV2_COMMON* cm, int col);

/* ---------------------------------------------------------------------- */
void av2_tile_init(struct TileInfo* tile, const struct AV2Common* cm, int row, int col) {
    av2_tile_set_row(tile, cm, row);
    av2_tile_set_col(tile, cm, col);
}

static const int av2_tile_width_scaling_factor[2][SEQ_LEVEL_MAX] = {
    {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 8, 8, 8, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 8, 8, 8, 8, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
static const int av2_tile_area_scaling_factor[2][SEQ_LEVEL_MAX] = {
    {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 8, 8, 8, 8, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 16, 16, 16, 16, 32, 32, 32, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0}};

AV2_LEVEL av2_single_tile_level(AV2_LEVEL level, int tier, int width, int height, int mib_size_log2) {
    const int sb_size_log2 = mib_size_log2 + MI_SIZE_LOG2;
    const int sb_cols      = (width + (1 << sb_size_log2) - 1) >> sb_size_log2;
    const int sb_rows      = (height + (1 << sb_size_log2) - 1) >> sb_size_log2;
    for (int l = level; l < SEQ_LEVELS; l++) {
        const int width_factor = av2_tile_width_scaling_factor[tier > 0][l];
        const int area_factor  = av2_tile_area_scaling_factor[tier > 0][l];
        if (width_factor && sb_cols <= (width_factor * MAX_TILE_WIDTH) >> (sb_size_log2 + 2) &&
            sb_cols * sb_rows <= (area_factor * MAX_TILE_AREA) >> (2 * sb_size_log2 + 2)) {
            return (AV2_LEVEL)l;
        }
    }
    return SEQ_LEVEL_MAX;
}

// av2_get_tile_limits: SVT-simplified (drops the level/tier tile-size limits). See libavm for full.
void av2_get_tile_limits(struct CommonTileParams* tiles, int mi_rows, int mi_cols, int mib_size_log2) {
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

// av2_get_seq_tile_limits: SVT-simplified (drops the level/tier args). See libavm for full.
void av2_get_seq_tile_limits(struct TileInfoSyntax* tiles, int frame_height, int frame_width, int mib_size_log2) {
    const int cm_mi_rows = ALIGN_POWER_OF_TWO(frame_height, 3) >> MI_SIZE_LOG2;
    const int cm_mi_cols = ALIGN_POWER_OF_TWO(frame_width, 3) >> MI_SIZE_LOG2;
    av2_get_tile_limits(&tiles->tile_info, cm_mi_rows, cm_mi_cols, mib_size_log2);
}

// av2_calculate_tile_cols: SVT-simplified (uniform spacing only). See libavm for full.
void av2_calculate_tile_cols(struct CommonTileParams* tiles) {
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

// av2_calculate_tile_rows: SVT-simplified (uniform spacing only). See libavm for full.
void av2_calculate_tile_rows(struct CommonTileParams* tiles) {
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

void av2_tile_set_row(TileInfo* tile, const AV2_COMMON* cm, int row) {
    assert(row < cm->tiles.rows);
    int mi_row_start   = cm->tiles.row_start_sb[row] << cm->mib_size_log2;
    int mi_row_end     = cm->tiles.row_start_sb[row + 1] << cm->mib_size_log2;
    tile->tile_row     = row;
    tile->mi_row_start = mi_row_start;
    tile->mi_row_end   = AVMMIN(mi_row_end, cm->mi_params.mi_rows);
    assert(tile->mi_row_end > tile->mi_row_start);
}

void av2_tile_set_col(TileInfo* tile, const AV2_COMMON* cm, int col) {
    assert(col < cm->tiles.cols);
    int mi_col_start   = cm->tiles.col_start_sb[col] << cm->mib_size_log2;
    int mi_col_end     = cm->tiles.col_start_sb[col + 1] << cm->mib_size_log2;
    tile->tile_col     = col;
    tile->mi_col_start = mi_col_start;
    tile->mi_col_end   = AVMMIN(mi_col_end, cm->mi_params.mi_cols);
    assert(tile->mi_col_end > tile->mi_col_start);
}

AV2PixelRect av2_get_tile_rect(const TileInfo* tile_info, const AV2_COMMON* cm, int is_uv) {
    AV2PixelRect r;
    r.left            = tile_info->mi_col_start * MI_SIZE;
    r.right           = tile_info->mi_col_end * MI_SIZE;
    r.top             = tile_info->mi_row_start * MI_SIZE;
    r.bottom          = tile_info->mi_row_end * MI_SIZE;
    const int frame_w = cm->mi_params.mi_cols * MI_SIZE;
    const int frame_h = cm->mi_params.mi_rows * MI_SIZE;
    r.right           = AVMMIN(r.right, frame_w);
    r.bottom          = AVMMIN(r.bottom, frame_h);
    const int ss_x    = is_uv && cm->seq_params.subsampling_x;
    const int ss_y    = is_uv && cm->seq_params.subsampling_y;
    r.left            = ROUND_POWER_OF_TWO(r.left, ss_x);
    r.right           = ROUND_POWER_OF_TWO(r.right, ss_x);
    r.top             = ROUND_POWER_OF_TWO(r.top, ss_y);
    r.bottom          = ROUND_POWER_OF_TWO(r.bottom, ss_y);
    return r;
}

int get_tile_row_from_mi_row(const CommonTileParams* tiles, int mi_row) {
    int row = 0;
    for (row = 0; row < tiles->rows; ++row) {
        if (mi_row >= (tiles->row_start_sb[row] << tiles->mib_size_log2) &&
            mi_row < (tiles->row_start_sb[row + 1] << tiles->mib_size_log2)) {
            break;
        }
    }
    return row;
}

int get_tile_col_from_mi_col(const CommonTileParams* tiles, int mi_col) {
    int col = 0;
    for (col = 0; col < tiles->cols; ++col) {
        if (mi_col >= (tiles->col_start_sb[col] << tiles->mib_size_log2) &&
            mi_col < (tiles->col_start_sb[col + 1] << tiles->mib_size_log2)) {
            break;
        }
    }
    return col;
}

int is_vert_tile_boundary(CommonTileParams* const tiles, int mi_col) {
    for (int col = 0; col < tiles->cols; ++col) {
        const int mi_col_start = tiles->col_start_sb[col] << tiles->mib_size_log2;
        if (mi_col == mi_col_start) {
            return 1;
        } else if (mi_col < mi_col_start) {
            return 0;
        }
    }
    return 0;
}

int is_horz_tile_boundary(CommonTileParams* const tiles, int mi_row) {
    for (int row = 0; row < tiles->rows; ++row) {
        const int mi_row_start = tiles->row_start_sb[row] << tiles->mib_size_log2;
        if (mi_row == mi_row_start) {
            return 1;
        } else if (mi_row < mi_row_start) {
            return 0;
        }
    }
    return 0;
}
