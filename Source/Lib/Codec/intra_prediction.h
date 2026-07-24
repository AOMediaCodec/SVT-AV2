/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2019, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#ifndef intra_prediction_h
#define intra_prediction_h

#include "svt_av2.h"
#include "object.h"
#include "block_structures.h"
#include "common_utils.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*IntraPredFnC)(uint8_t* dst, ptrdiff_t stride, int32_t w, int32_t h, const uint8_t* above,
                             const uint8_t* left);
typedef void (*IntraHighBdPredFnC)(uint16_t* dst, ptrdiff_t stride, int32_t w, int32_t h, const uint16_t* above,
                                   const uint16_t* left, int32_t bd);

typedef void (*IntraPredFn)(uint8_t* dst, ptrdiff_t stride, const uint8_t* above, const uint8_t* left);

typedef void (*IntraHighPredFn)(uint16_t* dst, ptrdiff_t stride, const uint16_t* above, const uint16_t* left,
                                int32_t bd);
/* for dc_prediction*/
#define DC_SHIFT2 16
#define DC_MULTIPLIER_1X2 0x5556
#define DC_MULTIPLIER_1X4 0x3334
/////####.... For recursive intra prediction.....#####///

/* for smooth_prediction*/
#define MAX_BLOCK_DIM 64
extern const int32_t sm_weight_log2_scale;
extern const uint8_t sm_weight_arrays[2 * MAX_BLOCK_DIM];

int32_t svt_aom_use_intra_edge_upsample(int32_t bs0, int32_t bs1, int32_t delta, int32_t type);

BlockSize svt_aom_scale_chroma_bsize(BlockSize bsize, int32_t subsampling_x, int32_t subsampling_y);

int32_t svt_aom_intra_edge_filter_strength(int32_t bs0, int32_t bs1, int32_t delta, int32_t type);

enum {
    NEED_LEFT       = 1 << 1,
    NEED_ABOVE      = 1 << 2,
    NEED_ABOVERIGHT = 1 << 3,
    NEED_ABOVELEFT  = 1 << 4,
    NEED_BOTTOMLEFT = 1 << 5,
};

static const int32_t SV1_mode_to_angle_map[] = {
    0,
    90,
    180,
    45,
    135,
    113,
    157,
    203,
    67,
    0,
    0,
    0,
    0,
};

extern uint8_t base_mask[33][32];
extern uint8_t even_odd_mask_x[8][16];

int                  svt_aom_is_smooth(const BlockModeInfo* mbmi, int plane);
extern const uint8_t extend_modes[SV1_INTRA_MODES];

/* TODO: Need to harmonize with fun from EbAdaptiveMotionVectorPrediction.c */
int32_t svt_aom_intra_has_top_right(BlockSize sb_size, BlockSize bsize, int32_t mi_row, int32_t mi_col,
                                    int32_t top_available, int32_t right_available, PartitionType partition,
                                    TxSize txsz, int32_t row_off, int32_t col_off, int32_t ss_x, int32_t ss_y);

int32_t svt_aom_intra_has_bottom_left(BlockSize sb_size, BlockSize bsize, int32_t mi_row, int32_t mi_col,
                                      int32_t bottom_available, int32_t left_available, PartitionType partition,
                                      TxSize txsz, int32_t row_off, int32_t col_off, int32_t ss_x, int32_t ss_y);

extern IntraPredFn svt_aom_eb_pred[SV1_INTRA_MODES][SV1_TX_SIZES_ALL];
extern IntraPredFn svt_aom_dc_pred[2][2][SV1_TX_SIZES_ALL];

extern IntraHighPredFn svt_aom_pred_high[SV1_INTRA_MODES][SV1_TX_SIZES_ALL];
extern IntraHighPredFn svt_aom_dc_pred_high[2][2][SV1_TX_SIZES_ALL];

void svt_aom_dr_predictor(uint8_t* dst, ptrdiff_t stride, TxSize tx_size, const uint8_t* above, const uint8_t* left,
                          int32_t upsample_above, int32_t upsample_left, int32_t angle);

void filter_intra_edge_corner(uint8_t* p_above, uint8_t* p_left);

void svt_aom_highbd_dr_predictor(uint16_t* dst, ptrdiff_t stride, TxSize tx_size, const uint16_t* above,
                                 const uint16_t* left, int32_t upsample_above, int32_t upsample_left, int32_t angle,
                                 int32_t bd);

void filter_intra_edge_corner_high(uint16_t* p_above, uint16_t* p_left);

void svt_aom_filter_intra_edge(uint8_t mode, uint16_t max_frame_width, uint16_t max_frame_height, int32_t p_angle,
                               int32_t cu_origin_x, int32_t cu_origin_y, uint8_t* above_row, uint8_t* left_col);
SvtErrorType svt_aom_intra_prediction_open_loop_mb(int32_t p_angle, uint8_t ois_intra_mode, uint32_t srcOriginX,
                                                   uint32_t srcOriginY, TxSize tx_size, uint8_t* above_row,
                                                   uint8_t* left_col, uint8_t* dst, uint32_t dst_stride);

static INLINE int32_t av1_is_directional_mode(PredictionMode mode) {
    return mode >= SV1_V_PRED && mode <= SV1_D67_PRED;
}

static INLINE int get_palette_bsize_ctx(BlockSize bsize) {
    return svt_num_pels_log2_lookup[bsize] - svt_num_pels_log2_lookup[SV1_BLOCK_8X8];
}

static INLINE bool av1_use_angle_delta(BlockSize bsize) {
    return bsize >= SV1_BLOCK_8X8;
}

#ifdef __cplusplus
}
#endif
#endif // intra_prediction_h
