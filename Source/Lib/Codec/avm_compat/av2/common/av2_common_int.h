/*
 * Copyright (c) 2021, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 3-Clause Clear License
 * and the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear
 * License was not distributed with this source code in the LICENSE file, you
 * can obtain it at aomedia.org/license/software-license/bsd-3-c-c/.  If the
 * Alliance for Open Media Patent License 1.0 was not distributed with this
 * source code in the PATENTS file, you can obtain it at
 * aomedia.org/license/patent-license/.
 */

/*
 * SVT2 stub for av2/common/av2_common_int.h
 *
 * Contains only the subset of types from avm-a/av2/common/av2_common_int.h
 * that are needed by the AVM compatibility layer (avm_bitstream.c /
 * Av2SequenceHeader.h).
 */

#ifndef AVM_COMPAT_AV2_COMMON_INT_H_
#define AVM_COMPAT_AV2_COMMON_INT_H_

#include <stdint.h>
#include <stdbool.h>

/* -------------------------------------------------------------------------
 * DC-quant delta coding width  (avm-a/av2/common/av2_common_int.h line 66)
 * ----------------------------------------------------------------------- */
#define DELTA_DCQUANT_BITS 5
#define DELTA_DCQUANT_MAX (1 << (DELTA_DCQUANT_BITS - 2))
#define DELTA_DCQUANT_MIN (DELTA_DCQUANT_MAX - (1 << DELTA_DCQUANT_BITS) + 1)

/* -------------------------------------------------------------------------
 * Tile geometry limits
 * ----------------------------------------------------------------------- */
#define AV2_MAX_TILE_COLS 64
#define AV2_MAX_TILE_ROWS 64

/* -------------------------------------------------------------------------
 * DRL list reordering mode
 * ----------------------------------------------------------------------- */
typedef enum {
    DRL_REORDER_DISABLED   = 0,
    DRL_REORDER_CONSTRAINT = 1,
    DRL_REORDER_ALWAYS     = 2,
    DRL_REORDER_TYPES,
} DRL_REORDER_TYPE;

/* -------------------------------------------------------------------------
 * Whether CDEF is applied on blocks with skip_txfm=1
 * ----------------------------------------------------------------------- */
typedef enum {
    CDEF_ON_SKIP_TXFM_DISABLED  = 0,
    CDEF_ON_SKIP_TXFM_ALWAYS_ON = 1,
    CDEF_ON_SKIP_TXFM_ADAPTIVE  = 2,
} CDEF_ON_SKIP_TXFM_TYPE;

/* -------------------------------------------------------------------------
 * Optical-flow MV refinement granularity
 * ----------------------------------------------------------------------- */
typedef enum {
    AVM_OPFL_REFINE_NONE       = 0,
    AVM_OPFL_REFINE_SWITCHABLE = 1,
    AVM_OPFL_REFINE_ALL        = 2,
} avm_opfl_refine_type;

/* -------------------------------------------------------------------------
 * Per-sequence order-hint parameters
 * ----------------------------------------------------------------------- */
typedef struct {
    int order_hint_bits_minus_1;
    int enable_ref_frame_mvs;
    int reduced_ref_frame_mvs_mode;
} AV2_OrderHintInfo;

/* -------------------------------------------------------------------------
 * Picture conformance window (crop offsets in luma samples)
 * ----------------------------------------------------------------------- */
typedef struct CropWindow {
    bool conf_win_enabled_flag;
    int  conf_win_left_offset;
    int  conf_win_right_offset;
    int  conf_win_top_offset;
    int  conf_win_bottom_offset;
} CropWindow;

/* -------------------------------------------------------------------------
 * Decoder model timing info.
 * Only fields accessed when decoder_model_info_present_flag=1 are kept;
 * that flag is 0 in our default SPS so this struct is written but not read.
 * ----------------------------------------------------------------------- */
typedef struct {
    uint32_t num_units_in_decoding_tick;
} avm_dec_model_info_t;

/* -------------------------------------------------------------------------
 * Sequence-level tile geometry descriptor.
 * Only relevant when seq_tile_info_present_flag=1 (0 in our defaults).
 * ----------------------------------------------------------------------- */
typedef struct CommonTileParams {
    int mi_rows, mi_cols;
    int sb_rows, sb_cols;
    int mib_size_log2;
    int cols, rows;
    int max_width_sb, max_height_sb;
    int min_inner_width;
    int uniform_spacing;
    int log2_cols, log2_rows;
    int width, height;
    int min_log2_cols, min_log2_rows;
    int max_log2_cols, max_log2_rows;
    int min_log2;
    int scale_sb;
    int col_start_sb[AV2_MAX_TILE_COLS + 1];
    int row_start_sb[AV2_MAX_TILE_ROWS + 1];
} CommonTileParams;

typedef struct TileInfoSyntax {
    uint8_t          allow_tile_info_change;
    CommonTileParams tile_info;
} TileInfoSyntax;

#endif /* AVM_COMPAT_AV2_COMMON_INT_H_ */
