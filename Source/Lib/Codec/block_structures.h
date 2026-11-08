/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef block_structures_h
#define block_structures_h

#include "definitions.h"
#include "segmentation_params.h"
#include "av1_structs.h"
#include "mv.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_TILE_WIDTH (4096) // Max Tile width in pixels
#define MAX_TILE_AREA (4096 * 2304) // Maximum tile area in pixels

typedef struct SV1_TileInfo {
    int32_t mi_row_start, mi_row_end;
    int32_t mi_col_start, mi_col_end;
    int32_t tg_horz_boundary;
    int32_t tile_row;
    int32_t tile_col;
    int32_t tile_rs_index; //tile index in raster order
} SV1_TileInfo;

typedef struct MbModeInfo {
    BLOCK_SIZE bsize;
    uint8_t    segment_id;
} MbModeInfo;

void svt_aom_tile_set_col(SV1_TileInfo* tile, const TilesInfo* tiles_info, int32_t mi_cols, int col);
void svt_aom_tile_set_row(SV1_TileInfo* tile, TilesInfo* tiles_info, int32_t mi_rows, int row);

#ifdef __cplusplus
}
#endif
#endif // block_structures_h
