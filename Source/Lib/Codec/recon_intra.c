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
 * recon_intra.c Ã¢â‚¬â€ AVM intra-prediction compat layer for SVT2.
 *
 */

#include <string.h>     /* memcpy */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#include "definitions.h"     /* TxSize, TX_*, PredictionMode, DC_PRED, MI_SIZE_LOG2 */
#include "coding_unit.h"     /* MacroBlockDPlane, Buf2D */
#include "avm_compat/av2/common/common_data.h"     
#include "avm_compat/av2/common/enums.h"
#include "avm_compat/avm_dsp/avm_dsp_common.h"   /* avm_memset16, AVMMIN */
#include "avm_compat/avm_ports/mem.h"             /* DECLARE_ALIGNED        */

#include "recon_intra.h"



static int has_top_right(const AV2_COMMON *cm, const MACROBLOCKD *xd,
                         BLOCK_SIZE bsize, int mi_row, int mi_col,
                         int top_available, int right_available, TX_SIZE txsz,
                         int plane, int row_off, int col_off, int ss_x,
                         int ss_y, int px_to_right_edge, int *px_top_right,
                         int is_bsize_altered_for_chroma) {

  if (!top_available || !right_available) return 0;
#if 0
  const int bw_unit = mi_size_wide[bsize];
  const int plane_bw_unit = AVMMAX(bw_unit >> ss_x, 1);
  const int top_right_count_unit = tx_size_wide_unit[txsz];
  const int px_tr_common = AVMMIN(SV1_tx_size_wide[txsz], px_to_right_edge);

  if (px_tr_common <= 0) return 0;

  // Do not allow more than 64 top reference samples for intra prediction
  if (plane != AVM_PLANE_Y && SV1_tx_size_wide[txsz] > 32) return 0;

  *px_top_right = px_tr_common;

  if (plane == AVM_PLANE_Y) {
    int txb_idx = xd->mi[0]->txb_idx;
    TX_PARTITION_TYPE partition = xd->mi[0]->tx_partition_type[0];
    if (partition == TX_PARTITION_HORZ5 || partition == TX_PARTITION_VERT5) {
      if (txb_idx >= 1) return 0;
    }
  }

  if (row_off > 0) {  // Just need to check if enough pixels on the right.
    const int plane_bw_unit_64 = mi_size_wide[BLOCK_64X64] >> ss_x;
    if (block_size_wide[bsize] > block_size_wide[BLOCK_64X64]) {
      // Special case: For 256 and 128 blocks, if the tx unit's top right center
      // is aligned with 64x64 boundary and we are not at the right most column,
      // then the tx unit may have pixels available at its top-right corner.
      const int tr_col = col_off + top_right_count_unit;
      const int plane_bh_unit_64 = mi_size_high[BLOCK_64X64] >> ss_y;
      if (tr_col != plane_bw_unit && tr_col % plane_bw_unit_64 == 0 &&
          row_off % plane_bh_unit_64 == 0) {
        const int plane_bw_unit_128 = mi_size_wide[BLOCK_128X128] >> ss_x;
        const int plane_bh_unit_128 = mi_size_high[BLOCK_128X128] >> ss_y;
        // Since 64x64 TUs are decoded in 128x128 units, the top-right reference
        // samples of the top-right transform block in the bottom-right 64x64
        // transform block within a 128x128 block, i.e., ((row_off %
        // plane_bh_unit_128) && !(tr_col % plane_bw_unit_128)), are unavailable
        return ((row_off % plane_bh_unit_128) && !(tr_col % plane_bw_unit_128))
                   ? 0
                   : 1;
      }
      const int col_off_64 = col_off % plane_bw_unit_64;
      return col_off_64 + top_right_count_unit < plane_bw_unit_64;
    }
    return col_off + top_right_count_unit < plane_bw_unit;
  } else {
    // All top-right pixels are in the block above, which is already available.
    if (col_off + top_right_count_unit < plane_bw_unit) return 1;

    // Handle the top-right intra tx block of the coding block
    const int sb_mi_size = mi_size_wide[cm->sb_size];
    const int mi_row_aligned =
        is_bsize_altered_for_chroma
            ? xd->mi[0]->chroma_ref_info.mi_row_chroma_base
            : mi_row;
    const int mi_col_aligned =
        is_bsize_altered_for_chroma
            ? xd->mi[0]->chroma_ref_info.mi_col_chroma_base
            : mi_col;
    const int tr_mask_row = (mi_row_aligned & (sb_mi_size - 1)) - 1;
    const int tr_mask_col =
        (mi_col_aligned & (sb_mi_size - 1)) + mi_size_wide[bsize];

    if (tr_mask_row < 0) {
      return 1;
    } else if (tr_mask_col >= sb_mi_size) {
      return 0;
    } else {  // Handle the general case: the top_right mi is in the same SB
      const int tr_offset = tr_mask_row * xd->is_mi_coded_stride + tr_mask_col;
      // As long as the first mi is available, we determine tr is available
      int has_tr =
          (xd->is_mi_coded[av2_get_sdp_idx(xd->tree_type)][tr_offset] == 1);

      // Calculate px_top_right: how many top-right pixels are available. If it
      // is less than SV1_tx_size_wide[txsz], px_top_right will be used to
      // determine the location of the last available pixel, which will be used
      // for padding.
      if (has_tr) {
        int mi_tr = 0;
        for (int i = 0; i < top_right_count_unit << ss_x; ++i) {
          if ((tr_mask_col + i) >= sb_mi_size ||
              xd->is_mi_coded[av2_get_sdp_idx(xd->tree_type)][tr_offset + i] !=
                  1) {
            break;
          } else {
            mi_tr++;
          }
        }

        *px_top_right = AVMMIN((mi_tr << MI_SIZE_LOG2) >> ss_x, px_tr_common);
      }

      return has_tr;
    }
  }
#endif    
}

static int has_bottom_left(const AV2_COMMON *cm, const MACROBLOCKD *xd,
                           BLOCK_SIZE bsize, int mi_row, int mi_col,
                           int bottom_available, int left_available,
                           TX_SIZE txsz, int plane, int row_off, int col_off,
                           int ss_x, int ss_y, int px_to_bottom_edge,
                           int *px_bottom_left,
                           int is_bsize_altered_for_chroma) {
  if (!bottom_available || !left_available) return 0;
#if 0
  const int px_bl_common = AVMMIN(SV1_tx_size_high[txsz], px_to_bottom_edge);

  if (px_bl_common <= 0) return 0;

  // Do not allow more than 64 left reference samples for intra prediction
  if (plane != AVM_PLANE_Y && SV1_tx_size_high[txsz] > 32) return 0;

  if (plane == AVM_PLANE_Y) {
    int txb_idx = xd->mi[0]->txb_idx;
    TX_PARTITION_TYPE partition = xd->mi[0]->tx_partition_type[0];
    if (partition == TX_PARTITION_HORZ5 || partition == TX_PARTITION_VERT5) {
      if (txb_idx >= 1) return 0;
    }
  }
  *px_bottom_left = px_bl_common;

  // Special case for 256x* and 128x* coding blocks. This is needed because
  // 256x* and 128x* coding blocks are divided into 64x* blocks, and each 64x*
  // block is coded in 128x* unit. For example, for a 256x256 coding block, the
  // coding order of 64x64 residual blocks are following
  // A B E F
  // C D G H
  // I J M N
  // K L O P
  if (block_size_wide[bsize] > block_size_wide[BLOCK_64X64] && col_off > 0) {
    const int plane_bw_unit_64 = mi_size_wide[BLOCK_64X64] >> ss_x;
    const int col_off_64 = col_off % plane_bw_unit_64;
    if (col_off_64 == 0) {
      // We are at the left edge of top-right or bottom-right 64x* block.
      const int plane_bh_unit_64 = mi_size_high[BLOCK_64X64] >> ss_y;
      const int row_off_64 = row_off % plane_bh_unit_64;
      const int plane_bh_unit =
          AVMMIN(mi_size_high[bsize] >> ss_y, plane_bh_unit_64);
      // Check if all bottom-left pixels are in the left 64x* block (which is
      // already coded).
      const int plane_bw_unit_128 = mi_size_wide[BLOCK_128X128] >> ss_x;
      const int col_off_128 = col_off % plane_bw_unit_128;
      if (col_off_128 == 0) {
        // Since 64x64 TUs are decoded in 128x128 units, the bottom-left
        // reference samples of the top-left 64x64 transform block within a
        // 128x128 block, i.e., (col_off_64 == 0 && row_off_128 +
        // tx_size_high_unit[txsz] < plane_bh_unit_128), become available
        const int plane_bh_unit_128 = mi_size_high[BLOCK_128X128] >> ss_y;
        const int row_off_128 = row_off % plane_bh_unit_128;
        return row_off_128 + tx_size_high_unit[txsz] < plane_bh_unit_128;
      } else
        return row_off_64 + tx_size_high_unit[txsz] < plane_bh_unit;
    }
  }

  if (col_off > 0) {
    // Bottom-left pixels are in the bottom-left block, which is not available.
    return 0;
  } else {
    const int bh_unit = mi_size_high[bsize];
    const int plane_bh_unit = AVMMAX(bh_unit >> ss_y, 1);
    const int bottom_left_count_unit = tx_size_high_unit[txsz];

    // All bottom-left pixels are in the left block, which is already available.
    if (row_off + bottom_left_count_unit < plane_bh_unit) return 1;

    // The general case: neither the leftmost column nor the bottom row. The
    // bottom-left mi is in the same SB
    const int sb_mi_size = mi_size_high[cm->sb_size];
    const int mi_row_aligned =
        is_bsize_altered_for_chroma
            ? xd->mi[0]->chroma_ref_info.mi_row_chroma_base
            : mi_row;
    const int mi_col_aligned =
        is_bsize_altered_for_chroma
            ? xd->mi[0]->chroma_ref_info.mi_col_chroma_base
            : mi_col;
    const int bl_mask_row =
        (mi_row_aligned & (sb_mi_size - 1)) + mi_size_high[bsize];
    const int bl_mask_col = (mi_col_aligned & (sb_mi_size - 1)) - 1;

    if (bl_mask_col < 0) {
      const int plane_sb_height = block_size_high[cm->sb_size] >> ss_y;
      const int plane_bottom_row =
          (((mi_row_aligned & (sb_mi_size - 1)) << MI_SIZE_LOG2) +
           block_size_high[bsize]) >>
          ss_y;
      *px_bottom_left =
          AVMMIN(plane_sb_height - plane_bottom_row, px_bl_common);

      return *px_bottom_left > 0;
    } else if (bl_mask_row >= sb_mi_size) {
      return 0;
    } else {
      const int bl_offset = bl_mask_row * xd->is_mi_coded_stride + bl_mask_col;
      // As long as there is one bottom-left mi available, we determine bl is
      // available
      int has_bl =
          (xd->is_mi_coded[av2_get_sdp_idx(xd->tree_type)][bl_offset] == 1);

      // Calculate px_bottom_left: how many bottom-left pixels are available. If
      // it is less than SV1_tx_size_high[txsz], px_bottom_left will be used to
      // determine the location of the last available pixel, which will be used
      // for padding.
      if (has_bl) {
        int mi_bl = 0;
        for (int i = 0; i < bottom_left_count_unit << ss_y; ++i) {
          if ((bl_mask_row + i) >= sb_mi_size ||
              xd->is_mi_coded[av2_get_sdp_idx(xd->tree_type)]
                             [bl_offset + i * xd->is_mi_coded_stride] != 1) {
            break;
          } else {
            mi_bl++;
          }
        }

        *px_bottom_left = AVMMIN((mi_bl << MI_SIZE_LOG2) >> ss_y, px_bl_common);
      }

      return has_bl;
    }
  }
#endif
}



enum {
  NEED_LEFT = 1 << 1,
  NEED_ABOVE = 1 << 2,
  NEED_ABOVERIGHT = 1 << 3,
  NEED_ABOVELEFT = 1 << 4,
  NEED_BOTTOMLEFT = 1 << 5,
};

#define INTRA_EDGE_FILT 3
#define INTRA_EDGE_TAPS 5
#define NUM_INTRA_NEIGHBOUR_PIXELS (MAX_TX_SIZE * 2 + 64)

static const uint8_t extend_modes[INTRA_MODES] = {
  NEED_ABOVE | NEED_LEFT | NEED_ABOVELEFT,  // DC
  NEED_ABOVE,                               // V
  NEED_LEFT,                                // H
  NEED_ABOVE | NEED_ABOVERIGHT,             // D45
  NEED_LEFT | NEED_ABOVE | NEED_ABOVELEFT,  // D135
  NEED_LEFT | NEED_ABOVE | NEED_ABOVELEFT,  // D113
  NEED_LEFT | NEED_ABOVE | NEED_ABOVELEFT,  // D157
  NEED_LEFT | NEED_BOTTOMLEFT,              // D203
  NEED_ABOVE | NEED_ABOVERIGHT,             // D67
  NEED_LEFT | NEED_ABOVE | NEED_ABOVELEFT | NEED_ABOVERIGHT |
      NEED_BOTTOMLEFT,                       // SMOOTH
  NEED_LEFT | NEED_ABOVE | NEED_BOTTOMLEFT,  // SMOOTH_V
  NEED_LEFT | NEED_ABOVE | NEED_ABOVERIGHT,  // SMOOTH_H
  NEED_LEFT | NEED_ABOVE | NEED_ABOVELEFT,   // PAETH
};

/* =========================================================================
 * dc_pred_high dispatch table
 * Indexed [has_left][has_top][tx_size].
 * Populated once by init_intra_predictors_internal() via
 * av2_init_intra_predictors().
 * ========================================================================= */
intra_high_pred_fn dc_pred_high[2][2][TX_SIZES_ALL];

/* -------------------------------------------------------------------------
 * init_intra_predictors_internal: fill the two active entries per cell.
 * Only TX_16X16 and TX_32X32 are wired up; all other entries stay NULL
 * (a NULL call would crash if ever reached Ã¢â‚¬â€ that's intentional to catch
 *  unsupported paths early).
 * ----------------------------------------------------------------------- */
static void init_intra_predictors_internal(void) {
    /* TX_16X16  chroma plane */
    dc_pred_high[0][0][TX_16X16] = avm_highbd_dc_128_predictor_16x16_c;
    dc_pred_high[0][1][TX_16X16] = avm_highbd_dc_top_predictor_16x16_c;
    dc_pred_high[1][0][TX_16X16] = avm_highbd_dc_left_predictor_16x16_c;
    dc_pred_high[1][1][TX_16X16] = avm_highbd_dc_predictor_16x16_c;

    /* TX_32X32  luma plane */
    dc_pred_high[0][0][TX_32X32] = avm_highbd_dc_128_predictor_32x32_c;
    dc_pred_high[0][1][TX_32X32] = avm_highbd_dc_top_predictor_32x32_c;
    dc_pred_high[1][0][TX_32X32] = avm_highbd_dc_left_predictor_32x32_c;
    dc_pred_high[1][1][TX_32X32] = avm_highbd_dc_predictor_32x32_c;
    /* TX_64X64 — luma large block */
    dc_pred_high[0][0][TX_64X64] = avm_highbd_dc_128_predictor_64x64_c;
    dc_pred_high[0][1][TX_64X64] = avm_highbd_dc_top_predictor_64x64_c;
    dc_pred_high[1][0][TX_64X64] = avm_highbd_dc_left_predictor_64x64_c;
    dc_pred_high[1][1][TX_64X64] = avm_highbd_dc_predictor_64x64_c;}

static int g_intra_predictors_initialized = 0;

void av2_init_intra_predictors(void) {
    if (!g_intra_predictors_initialized) {
        init_intra_predictors_internal();
        g_intra_predictors_initialized = 1;
    }
}

// get the context for y_mode_idx
// the context of y_mode_idx depends on the count of directional neighboring
// modes
int get_y_mode_idx_ctx(MACROBLOCKD* const xd) {
    const PREDICTION_MODE above_joint_mode =
        av2_get_joint_mode(xd->above_right_mbmi);
    const PREDICTION_MODE left_joint_mode =
        av2_get_joint_mode(xd->bottom_left_mbmi);
    const int is_above_angular =
        above_joint_mode >= NON_DIRECTIONAL_MODES_COUNT ? 1 : 0;
    const int is_left_angular =
        left_joint_mode >= NON_DIRECTIONAL_MODES_COUNT ? 1 : 0;
    return is_above_angular + is_left_angular;
}

void av2_build_intra_predictors_high_default(
    const MACROBLOCKD *xd, const uint16_t *ref, int ref_stride, uint16_t *dst,
    int dst_stride, PREDICTION_MODE mode, int p_angle, int angle_delta,
    TX_SIZE tx_size, int disable_edge_filter, int n_top_px, int n_topright_px,
    int n_left_px, int n_bottomleft_px, int plane, int apply_ibp,
    //const IbpWeightsType ibp_weights[][IBP_WEIGHT_SIZE][DIR_MODES_0_90],
    uint8_t mrl_index, uint16_t* top_neigh_array, uint16_t* left_neigh_array ) {
  (void)mrl_index;
  MB_MODE_INFO *const mbmi = xd->mi[0];
  int i;

  DECLARE_ALIGNED(16, uint16_t, left_data_1st[NUM_INTRA_NEIGHBOUR_PIXELS]);
  DECLARE_ALIGNED(16, uint16_t, above_data_1st[NUM_INTRA_NEIGHBOUR_PIXELS]);
  DECLARE_ALIGNED(16, uint16_t, second_pred_data[MAX_TX_SQUARE + 32]);
  uint16_t *const above_row_1st = above_data_1st + 32;
  uint16_t *const left_col_1st = left_data_1st + 32;
  uint16_t *const second_pred = second_pred_data + 16;

  const int txwpx = tx_size_wide[tx_size];
  const int txhpx = tx_size_high[tx_size];

#if 1
    const uint16_t *const above_ref_1st = top_neigh_array;  /* row above  */
    const uint16_t *const left_ref_1st  = left_neigh_array; /* left pixel */
#else
  const uint16_t *above_ref_1st = ref - ref_stride;
  const uint16_t *left_ref_1st = ref - 1;
#endif

  const int is_dr_mode = 0;//av2_is_directional_mode(mode);
  const int use_intra_dip = 0;// mbmi->use_intra_dip && plane == PLANE_TYPE_Y;
  int base = 128 << (xd->bd - 8);
  assert(!mrl_index);

  // The default values if ref pixels are not available:
  // base   base-1 base-1 .. base-1 base-1 base-1 base-1 base-1 base-1
  // base+1   A      B  ..     Y      Z
  // base+1   C      D  ..     W      X
  // base+1   E      F  ..     U      V
  // base+1   G      H  ..     S      T      T      T      T      T

  int need_left = extend_modes[mode] & NEED_LEFT;
  int need_above = extend_modes[mode] & NEED_ABOVE;
  int need_above_left = extend_modes[mode] & NEED_ABOVELEFT;

  if (is_dr_mode) {
    if (p_angle < 90)
      need_above = 1, need_left = 0, need_above_left = 1;
    else if (p_angle == 90)
      need_above = 1, need_left = 0, need_above_left = 0;
    else if (p_angle < 180)
      need_above = 1, need_left = 1, need_above_left = 1;
    else if (p_angle == 180)
      need_above = 0, need_left = 1, need_above_left = 0;
    else
      need_above = 0, need_left = 1, need_above_left = 1;
    if (apply_ibp) {
      need_above = need_left = need_above_left = 1;
    }
  }

  if (use_intra_dip) need_left = need_above = need_above_left = 1;

  assert(n_top_px >= 0);
  assert(n_topright_px >= -1);
  assert(n_left_px >= 0);
  assert(n_bottomleft_px >= -1);

  int multi_line_mrl = 0;
  if (/*mbmi->*/multi_line_mrl == 0 &&
      ((!need_above && n_left_px == 0) || (!need_left && n_top_px == 0))) {
    int val;
    if (need_left) {
      val = (n_top_px > 0) ? above_ref_1st[0] : base + 1;
    } else {
      val = (n_left_px > 0) ? left_ref_1st[0] : base - 1;
    }
    for (i = 0; i < txhpx; ++i) {
      avm_memset16(dst, val, txwpx);
      dst += dst_stride;
    }
    return;
  }

  // NEED_LEFT
  if (need_left) {
    int num_left_pixels_needed = txhpx + (n_bottomleft_px >= 0 ? txwpx : 3);
    if (use_intra_dip) {
      // DIP mode requires left edge + 1/4 tx height for overhang feature.
      num_left_pixels_needed = txhpx + (txhpx >> 2);
    }
    i = 0;
    if (n_left_px > 0) {
      for (; i < n_left_px; i++) {
        left_col_1st[i] = left_ref_1st[i * ref_stride];
      }
      if (n_bottomleft_px > 0) {
        assert(i == txhpx);
        for (; i < txhpx + n_bottomleft_px; i++) {
          left_col_1st[i] = left_ref_1st[i * ref_stride];
        }
      }
      if (i < num_left_pixels_needed) {
        avm_memset16(&left_col_1st[i], left_col_1st[i - 1],
                     num_left_pixels_needed - i);
      }
    } else if (n_top_px > 0) {
      avm_memset16(left_col_1st, above_ref_1st[0], num_left_pixels_needed);
    } else {
      avm_memset16(left_col_1st, base + 1, num_left_pixels_needed);
    }
  }

  // NEED_ABOVE
  if (need_above) {
    int num_top_pixels_needed = txwpx + (n_topright_px >= 0 ? txhpx : 0);
    if (use_intra_dip) {
      // DIP mode requires above line + 1/4 tx width for overhang feature.
      num_top_pixels_needed = txwpx + (txwpx >> 2);
    }
    if (n_top_px > 0) {
      memcpy(above_row_1st, above_ref_1st, n_top_px * sizeof(above_ref_1st[0]));
      i = n_top_px;
      if (n_topright_px > 0) {
        assert(n_top_px == txwpx);
        memcpy(above_row_1st + txwpx, above_ref_1st + txwpx,
               n_topright_px * sizeof(above_ref_1st[0]));
        i += n_topright_px;
      }
      if (i < num_top_pixels_needed) {
        avm_memset16(&above_row_1st[i], above_row_1st[i - 1],
                     num_top_pixels_needed - i);
      }
    } else if (n_left_px > 0) {
      avm_memset16(above_row_1st, left_ref_1st[0], num_top_pixels_needed);
    } else {
      avm_memset16(above_row_1st, base - 1, num_top_pixels_needed);
    }
  }

  if (need_above_left) {
    if (n_top_px > 0 && n_left_px > 0) {
      above_row_1st[-1] = above_ref_1st[-1];
      left_col_1st[-1] = left_ref_1st[-ref_stride];
    } else if (n_top_px > 0) {
      above_row_1st[-1] = left_col_1st[-1] = above_ref_1st[0];
    } else if (n_left_px > 0) {
      above_row_1st[-1] = left_col_1st[-1] = left_ref_1st[0];
    } else {
      above_row_1st[-1] = left_col_1st[-1] = base;
    }
  }

  if (use_intra_dip) {
//     av2_highbd_intra_dip_predictor(mbmi->intra_dip_mode, dst, dst_stride,
//                                    above_row_1st, left_col_1st, tx_size, xd->bd
// #if CONFIG_DIP_EXT_PRUNING
//                                    ,
//                                    mbmi->intra_dip_features
// #endif  // CONFIG_DIP_EXT_PRUNING
//     );
    return;
  }

  if (is_dr_mode) {
    // if (!disable_edge_filter) {
    //   int need_right = p_angle < 90;
    //   int need_bottom = p_angle > 180;
    //   int filt_type_above = get_filt_type(xd, plane);
    //   int filt_type_left = filt_type_above;
    //   int angle_above = p_angle - 90;
    //   int angle_left = p_angle - 180;
    //   if (apply_ibp) {
    //     need_right |= p_angle > 180;
    //     need_bottom |= p_angle < 90;
    //     const MB_MODE_INFO *ab =
    //         (plane == 0) ? xd->above_mbmi : xd->chroma_above_mbmi;
    //     const MB_MODE_INFO *le =
    //         (plane == 0) ? xd->left_mbmi : xd->chroma_left_mbmi;
    //     filt_type_above = ab ? is_smooth(ab, plane, xd->tree_type) : 0;
    //     filt_type_left = le ? is_smooth(le, plane, xd->tree_type) : 0;
    //     angle_above = p_angle > 180 ? (p_angle - 180 - 90) : angle_above;
    //     angle_left = p_angle < 90 ? p_angle : angle_left;
    //   }

    //   if (p_angle != 90 && p_angle != 180) {
    //     const int ab_le = need_above_left ? 1 : 0;
    //     if (need_above && need_left && (txwpx + txhpx >= 24)) {
    //       filter_intra_edge_corner_high(above_row_1st, left_col_1st);
    //     }
    //     if (need_above && n_top_px > 0) {
    //       const int strength = intra_edge_filter_strength(
    //           txwpx, txhpx, angle_above, filt_type_above);
    //       const int n_px = n_top_px + ab_le + (need_right ? txhpx : 0);
    //       av2_filter_intra_edge_high(above_row_1st - ab_le, n_px, strength);
    //     }
    //     if (need_left && n_left_px > 0) {
    //       const int strength = intra_edge_filter_strength(
    //           txhpx, txwpx, angle_left, filt_type_left);
    //       const int n_px = n_left_px + ab_le + (need_bottom ? txwpx : 0);
    //       av2_filter_intra_edge_high(left_col_1st - ab_le, n_px, strength);
    //     }
    //   }
    // }
    // if (plane == AVM_PLANE_Y) {
    //   highbd_dr_predictor_idif(dst, dst_stride, tx_size, above_row_1st,
    //                            left_col_1st, p_angle, xd->bd,
    //                            0 /* mrl_index */);
    // } else {
    //   highbd_dr_predictor(dst, dst_stride, tx_size, above_row_1st, left_col_1st,
    //                       p_angle, xd->bd, 0 /* mrl_index */);
    // }
    // if (apply_ibp && (angle_delta % 2 == 0) && plane == PLANE_TYPE_Y) {
    //   if (p_angle > 0 && p_angle < 90) {
    //     int mode_index = angle_to_mode_index[p_angle];
    //     if (is_ibp_enabled[mode_index]) {
    //       if (plane == AVM_PLANE_Y) {
    //         highbd_second_dr_predictor_idif(second_pred, txwpx, tx_size,
    //                                         above_row_1st, left_col_1st,
    //                                         p_angle, xd->bd);
    //       } else {
    //         highbd_second_dr_predictor(second_pred, txwpx, tx_size,
    //                                    above_row_1st, left_col_1st, p_angle,
    //                                    xd->bd);
    //       }
    //       av2_highbd_ibp_dr_prediction_z1_c(ibp_weights, mode_index, dst,
    //                                         dst_stride, second_pred, txwpx,
    //                                         txwpx, txhpx);
    //     }
    //   }
    //   if (p_angle > 180 && p_angle < 270) {
    //     int mode_index = angle_to_mode_index[270 - p_angle];
    //     if (is_ibp_enabled[mode_index]) {
    //       if (plane == AVM_PLANE_Y) {
    //         highbd_second_dr_predictor_idif(second_pred, txwpx, tx_size,
    //                                         above_row_1st, left_col_1st,
    //                                         p_angle, xd->bd);
    //       } else {
    //         highbd_second_dr_predictor(second_pred, txwpx, tx_size,
    //                                    above_row_1st, left_col_1st, p_angle,
    //                                    xd->bd);
    //       }
    //       av2_highbd_ibp_dr_prediction_z3_c(ibp_weights, mode_index, dst,
    //                                         dst_stride, second_pred, txwpx,
    //                                         txwpx, txhpx);
    //     }
    //   }
    // }
    return;
  }
  // predict
  if (mode == DC_PRED) {
    // if (plane != AVM_PLANE_Y && mbmi->uv_mode == UV_CFL_PRED &&
    //     (txwpx > 32 || txhpx > 32)) {
    //   highbd_dc_predictor_subsampled(dst, dst_stride, n_top_px > 0,
    //                                  n_left_px > 0, txwpx, txhpx, above_row_1st,
    //                                  left_col_1st, xd->bd);
    // } else
      dc_pred_high[n_left_px > 0][n_top_px > 0][tx_size](
          dst, dst_stride, above_row_1st, left_col_1st, xd->bd);

    // if (apply_ibp && ((plane == 0) || (mbmi->uv_mode != UV_CFL_PRED)) &&
    //     ((n_left_px > 0) || (n_top_px > 0))) {
    //   ibp_dc_pred_high[n_left_px > 0][n_top_px > 0][tx_size](
    //       dst, dst_stride, above_row_1st, left_col_1st, xd->bd);
    //}
  } else {
    // pred_high[mode][tx_size](dst, dst_stride, above_row_1st, left_col_1st,
    //                          xd->bd);
  }
}

static void av2_build_intra_predictors_high_default_OLD( 
    const MACROBLOCKD *xd, const uint16_t *ref, int ref_stride, uint16_t *dst,
    int dst_stride, PREDICTION_MODE mode, int p_angle, int angle_delta,
    TX_SIZE tx_size, int disable_edge_filter, int n_top_px, int n_topright_px,
    int n_left_px, int n_bottomleft_px, int plane, int apply_ibp,
    //const IbpWeightsType ibp_weights[][IBP_WEIGHT_SIZE][DIR_MODES_0_90],
    uint8_t mrl_index, uint16_t* top_neigh_array, uint16_t* left_neigh_array) 
{

    int i;

    /* Aligned neighbour scratch buffers.
     * +32 offset gives space for the above-left pixel at index [-1]. */
    DECLARE_ALIGNED(16, uint16_t, left_data[NUM_INTRA_NEIGHBOUR_PIXELS]);
    DECLARE_ALIGNED(16, uint16_t, above_data[NUM_INTRA_NEIGHBOUR_PIXELS]);
    uint16_t *const above_row = above_data + 32;
    uint16_t *const left_col  = left_data  + 32;

    const int txwpx = tx_size_wide[tx_size];
    const int txhpx = tx_size_high[tx_size];

    /* Neighbour pointers in the reconstructed buffer. */
#if 1
    const uint16_t *const above_ref = top_neigh_array;  /* row above  */
    const uint16_t *const left_ref  = left_neigh_array; /* left pixel */
#else
    const uint16_t *const above_ref = ref - ref_stride;  /* row above  */
    const uint16_t *const left_ref  = ref - 1;           /* left pixel */
#endif
    /* Default fill values (used when neighbours are unavailable). */
    const int base = 128 << (xd->bd - 8);

    /* Initialise with defaults; real pixels overwrite below. */
    avm_memset16(left_data,  base + 1, (size_t)NUM_INTRA_NEIGHBOUR_PIXELS);
    avm_memset16(above_data, base - 1, (size_t)NUM_INTRA_NEIGHBOUR_PIXELS);

    /* ------------------------------------------------------------------
     * DC_PRED always needs left, above, and above-left neighbours.
     * need_left = 1,  need_above = 1,  need_above_left = 1.
     * multi_line_mrl = 0  Ã¢â€ â€™  no early-exit check needed.
     * ------------------------------------------------------------------ */

    /* --- NEED_LEFT --- */
    {
        /* How many left-column pixels we must provide (incl. possible
         * bottom-left overhang if n_bottomleft_px >= 0). */
        const int num_left = txhpx + (n_bottomleft_px >= 0 ? txwpx : 3);
        i = 0;
        if (n_left_px > 0) {
            for (; i < n_left_px; i++)
                left_col[i] = left_ref[i * ref_stride];
            if (n_bottomleft_px > 0) {
                assert(i == txhpx);
                for (; i < txhpx + n_bottomleft_px; i++)
                    left_col[i] = left_ref[i * ref_stride];
            }
            if (i < num_left)
                avm_memset16(&left_col[i], left_col[i - 1],
                             (size_t)(num_left - i));
        } else if (n_top_px > 0) {
            /* No left neighbour: use the first above pixel as fill. */
            avm_memset16(left_col, above_ref[0], (size_t)num_left);
        } else {
            /* No neighbours at all: fall back to default. */
            avm_memset16(left_col, (uint16_t)(base + 1), (size_t)num_left);
        }
    }

    /* --- NEED_ABOVE --- */
    {
        const int num_top = txwpx + (n_topright_px >= 0 ? txhpx : 0);
        if (n_top_px > 0) {
            memcpy(above_row, above_ref,
                   (size_t)n_top_px * sizeof(*above_ref));
            i = n_top_px;
            if (n_topright_px > 0) {
                assert(n_top_px == txwpx);
                memcpy(above_row + txwpx, above_ref + txwpx,
                       (size_t)n_topright_px * sizeof(*above_ref));
                i += n_topright_px;
            }
            if (i < num_top)
                avm_memset16(&above_row[i], above_row[i - 1],
                             (size_t)(num_top - i));
        } else if (n_left_px > 0) {
            avm_memset16(above_row, left_ref[0], (size_t)num_top);
        } else {
            avm_memset16(above_row, (uint16_t)(base - 1), (size_t)num_top);
        }
    }

    /* --- NEED_ABOVE_LEFT --- */
    if (n_top_px > 0 && n_left_px > 0) {
        above_row[-1] = above_ref[-1];
        left_col[-1]  = left_ref[-ref_stride];
    } else if (n_top_px > 0) {
        above_row[-1] = left_col[-1] = above_ref[0];
    } else if (n_left_px > 0) {
        above_row[-1] = left_col[-1] = left_ref[0];
    } else {
        above_row[-1] = left_col[-1] = (uint16_t)base;
    }

    dc_pred_high[n_left_px > 0][n_top_px > 0][tx_size](
        dst, dst_stride, above_row, left_col, xd->bd);
}

#define ARITHMETIC_LEFT_SHIFT(x, shift) \
  (((x) >= 0) ? ((x) << (shift)) : (-((-(x)) << (shift))))

void av2_predict_intra_block(const AV2_COMMON *cm, const MACROBLOCKD *xd,
                             int wpx, int hpx, TX_SIZE tx_size,
                             PREDICTION_MODE mode, int angle_delta,
                             int use_palette, const uint16_t *ref,
                             int ref_stride, uint16_t *dst, int dst_stride,
                             int col_off, int row_off, int plane, uint16_t* top_neigh_array, uint16_t* left_neigh_array) {


  const MB_MODE_INFO *const mbmi = xd->mi[0];
  const int txwpx = tx_size_wide[tx_size];
  const int txhpx = tx_size_high[tx_size];
  const int x = col_off << MI_SIZE_LOG2;
  const int y = row_off << MI_SIZE_LOG2;
  
  
  if (use_palette) {
    // int r, c;
    // const uint8_t *const map = xd->plane[plane != 0].color_index_map +
    //                            xd->color_index_map_offset[plane != 0];
    // const uint16_t *const palette =
    //     mbmi->palette_mode_info.palette_colors + plane * PALETTE_MAX_SIZE;
    // for (r = 0; r < txhpx; ++r) {
    //   for (c = 0; c < txwpx; ++c) {
    //     dst[r * dst_stride + c] = palette[map[(r + y) * wpx + c + x]];
    //   }
    // }
    // return;
  }

  const struct macroblockd_plane *const pd = &xd->plane[plane];
  const int txw = tx_size_wide_unit[tx_size];
  const int txh = tx_size_high_unit[tx_size];
  const int ss_x = pd->subsampling_x;
  const int ss_y = pd->subsampling_y;
  int have_top = 0, have_left = 0;

  set_have_top_and_left(&have_top, &have_left, xd, row_off, col_off, plane);

  const int mi_row = plane ? xd->mi[0]->chroma_ref_info.mi_row_chroma_base
                           : -xd->mb_to_top_edge >> MI_SUBPEL_SIZE_LOG2;

  const int mi_col = plane ? xd->mi[0]->chroma_ref_info.mi_col_chroma_base
                           : -xd->mb_to_left_edge >> MI_SUBPEL_SIZE_LOG2;

  BLOCK_SIZE bsize = mbmi->sb_type[plane > 0];
  const BLOCK_SIZE init_bsize = bsize;
  // force 4x4 chroma component block size.
  if (ss_x || ss_y) {
    bsize = mbmi->chroma_ref_info.bsize_base;
  }
  const int mi_wide = mi_size_wide[bsize];
  const int mi_high = mi_size_high[bsize];

  // Distance between the right edge of this prediction block to
  // the tile right edge
  const int xr =
      ARITHMETIC_LEFT_SHIFT(xd->tile.mi_col_end - mi_col - mi_wide, 2 - ss_x) +
      wpx - x - txwpx;
  // Distance between the bottom edge of this prediction block to
  // the tile bottom edge
  const int yd =
      ARITHMETIC_LEFT_SHIFT(xd->tile.mi_row_end - mi_row - mi_high, 2 - ss_y) +
      hpx - y - txhpx;
  const int right_available =
      mi_col + ((col_off + txw) << ss_x) < xd->tile.mi_col_end;
  const int bottom_available =
      (yd > 0) && (mi_row + ((row_off + txh) << ss_y) < xd->tile.mi_row_end);

  const bool is_ibp_allowed_blk_sz = tx_size != TX_4X4;
  const int apply_ibp = 0;//cm->seq_params.enable_ibp && is_ibp_allowed_blk_sz;
  const int is_dr_mode = 0;//av2_is_directional_mode(mode);
  const int use_intra_dip = 0;// mbmi->use_intra_dip && plane == PLANE_TYPE_Y;
  int need_top_right =
      !use_intra_dip ? extend_modes[mode] & NEED_ABOVERIGHT : 1;
  int need_bottom_left =
      !use_intra_dip ? extend_modes[mode] & NEED_BOTTOMLEFT : 1;

  const uint8_t mrl_index = 0;//
    //   (plane == PLANE_TYPE_Y && SV1_is_inter_block(mbmi, xd->tree_type) == 0)
    //       ? mbmi->mrl_index
    //       : 0;
  int p_angle = 0;
  //const int txb_idx = get_tx_partition_idx(mbmi, plane);
  //xd->mi[0]->is_wide_angle[plane > 0][txb_idx] = 0;
  //xd->mi[0]->mapped_intra_mode[plane > 0][txb_idx] = DC_PRED;
  if (is_dr_mode) {
    // p_angle = mode_to_angle_map[mode] + angle_delta;
    // const int mrl_index_to_delta[4] = { 0, 1, -1, 0 };
    // assert(mrl_index < 4);
    // p_angle += mrl_index_to_delta[mrl_index];
    // assert(p_angle > 0 && p_angle < 270);
    // if (!SV1_is_inter_block(mbmi, xd->tree_type)) {
    //   p_angle =
    //       wide_angle_mapping(xd->mi[0], angle_delta, tx_size, mode, plane);
    // }
    // need_top_right =
    //     apply_ibp ? (p_angle < 90) || (p_angle > 180) : p_angle < 90;
    // need_bottom_left =
    //     apply_ibp ? (p_angle < 90) || (p_angle > 180) : p_angle > 180;
  }

  // Possible states for have_top_right(TR) and have_bottom_left(BL)
  // -1 : TR and BL are not needed
  //  0 : TR and BL are needed but not available
  // > 0 : TR and BL are needed and pixels are available
  int px_top_right = 0;
  const int have_top_right = -1; //DC
    //   need_top_right
    //       ? has_top_right(cm, xd, bsize, mi_row, mi_col, have_top,
    //                       right_available, tx_size, plane, row_off, col_off,
    //                       ss_x, ss_y, xr, &px_top_right, bsize != init_bsize)
    //       : -1;

  int px_bottom_left = 0;
  const int have_bottom_left = -1;//DC
    //   need_bottom_left
    //       ? has_bottom_left(cm, xd, bsize, mi_row, mi_col, bottom_available,
    //                         have_left, tx_size, plane, row_off, col_off, ss_x,
    //                         ss_y, yd, &px_bottom_left, bsize != init_bsize)
    //       : -1;

  const int disable_edge_filter = 1;// !cm->seq_params.enable_intra_edge_filter;

  const int is_sb_boundary =
      (mi_row % cm->mib_size == 0 && row_off == 0) ? 1 : 0;

  if (mrl_index) {
    // const int n_topright_px = have_top_right ? px_top_right : 0;
    // const int n_bottomleft_px = have_bottom_left ? px_bottom_left : 0;
    // av2_build_intra_predictors_high(
    //     xd, ref, ref_stride, dst, dst_stride, mode, p_angle, angle_delta,
    //     tx_size, disable_edge_filter, have_top ? AVMMIN(txwpx, xr + txwpx) : 0,
    //     n_topright_px, have_left ? AVMMIN(txhpx, yd + txhpx) : 0,
    //     n_bottomleft_px, plane, is_sb_boundary, cm->seq_params.enable_ibp,
    //     cm->ibp_directional_weights, mrl_index);
  } else {
    const int n_topright_px =
        have_top_right > 0 ? px_top_right : have_top_right;
    const int n_bottomleft_px =
        have_bottom_left > 0 ? px_bottom_left : have_bottom_left;
    av2_build_intra_predictors_high_default(
        xd, ref, ref_stride, dst, dst_stride, mode, p_angle, angle_delta,
        tx_size, disable_edge_filter, have_top ? AVMMIN(txwpx, xr + txwpx) : 0,
        n_topright_px, have_left ? AVMMIN(txhpx, yd + txhpx) : 0,
        n_bottomleft_px, plane, apply_ibp, //0,
        0 /* mrl_index */, top_neigh_array, left_neigh_array);
         
  }
}

void av2_predict_intra_block_facade(AV2_COMMON *cm, const MACROBLOCKD *xd, int plane,
                                    int blk_col, int blk_row, TxSize tx_size,
                                    uint16_t *top_neigh_array, uint16_t *left_neigh_array)
{
    MB_MODE_INFO *const mbmi = xd->mi[0];
    const struct macroblockd_plane * pd = &xd->plane[plane];
    const int dst_stride = pd->dst.stride;  
    uint16_t *dst = (uint16_t *)pd->dst.buf;                    
    const PREDICTION_MODE mode =
      (plane == AVM_PLANE_Y) ? mbmi->mode : get_uv_mode(mbmi->uv_mode);
    const int use_palette = 0;//mbmi->palette_mode_info.palette_size[plane != 0] > 0;
    const int angle_delta = 0;//mbmi->angle_delta[plane != AVM_PLANE_Y] * ANGLE_STEP;

    //if (plane != AVM_PLANE_Y) mbmi->txb_idx = 0;

    av2_predict_intra_block(cm, xd, pd->width, pd->height, tx_size, mode,
                          angle_delta, use_palette, NULL, 1, dst,
                          dst_stride, blk_col, blk_row, plane, top_neigh_array, left_neigh_array);

}
