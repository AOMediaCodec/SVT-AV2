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
// clang-format off

#include "av2/common/tip.h"
#include "config/avm_scale_rtcd.h"
#include "config/avm_dsp_rtcd.h"
#include "config/av2_rtcd.h"
#include "av2/common/reconinter.h"
// #include "avm_mem/avm_mem.h"
#include "pic_buffer_desc.h"
#include "svt_malloc.h"
#include "avm_compat/avm_dsp/psnr.h"
#include "av2/encoder/rd.h"
#include "pcs.h"
#include "enc_inter_prediction.h"
#include "reference_object.h"
#include "av2/common/pred_common.h"
#include "avm_bitstream.h"
#include "aom_dsp_rtcd.h"

void av2_enc_calc_subpel_params(const MV *const src_mv,
                                InterPredParams *const inter_pred_params,
                                MACROBLOCKD *xd, int mi_x, int mi_y, int ref,
                                int use_optflow_refinement, uint16_t **mc_buf,
                                uint16_t **pre, SubpelParams *subpel_params,
                                int *src_stride);

void avm_extend_frame_borders_c(YV12_BUFFER_CONFIG *ybf, const int num_planes,
                                bool decoding);
void av2_enc_calc_subpel_params_lbd(const MV *const src_mv, InterPredParams *const inter_pred_params,
                                    MACROBLOCKD *xd, int mi_x, int mi_y, int ref, int use_optflow_refinement,
                                    const struct buf_2d_lbd *pre_lbd, const uint8_t **pre,
                                    SubpelParams *subpel_params, int *src_stride);

// Percentage threshold of number of blocks with available motion
// projection in a frame to allow TIP mode
#define TIP_ENABLE_COUNT_THRESHOLD 60

static void tip_temporal_scale_motion_field(AV2_COMMON *cm,
                                            const int ref_frames_offset) {
  const int mvs_rows =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_rows, TMVP_SHIFT_BITS);
  const int mvs_cols =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_cols, TMVP_SHIFT_BITS);
  for (int blk_row = 0; blk_row < mvs_rows; ++blk_row) {
    for (int blk_col = 0; blk_col < mvs_cols; ++blk_col) {
      TPL_MV_REF *tpl_mvs = cm->tpl_mvs_rows[blk_row] + blk_col;
      if (tpl_mvs->mfmv0.as_int != INVALID_MV) {
        int_mv this_refmv;
        get_mv_projection_clamp(&this_refmv.as_mv, tpl_mvs->mfmv0.as_mv,
                                ref_frames_offset, tpl_mvs->ref_frame_offset,
                                -REFMVS_LIMIT, REFMVS_LIMIT);
        tpl_mvs->mfmv0.as_int = this_refmv.as_int;
        tpl_mvs->ref_frame_offset = ref_frames_offset;
      } else {
        tpl_mvs->ref_frame_offset = ref_frames_offset;
      }
    }
  }
}

// Compute number of rows/columns/stride in TMVP unit (8x8)
static void compute_tmvp_mi_info(const AV2_COMMON *cm, int *mvs_rows,
                                 int *mvs_cols, int *mvs_stride,
                                 int *sb_tmvp_size) {
  *mvs_rows = ROUND_POWER_OF_TWO(cm->mi_params.mi_rows, TMVP_SHIFT_BITS);
  *mvs_cols = ROUND_POWER_OF_TWO(cm->mi_params.mi_cols, TMVP_SHIFT_BITS);
  *mvs_stride = *mvs_cols;

  const SequenceHeader *const seq_params = &cm->seq_params;
  const int mf_sb_size_log2 =
      get_mf_sb_size_log2(block_size_high[seq_params->sb_size],
                          cm->mib_size_log2, cm->tmvp_sample_step);

  const int mf_sb_size = (1 << mf_sb_size_log2);
  *sb_tmvp_size = (mf_sb_size >> TMVP_MI_SZ_LOG2);
}

static void tip_fill_motion_field_holes(AV2_COMMON *cm) {
  int mvs_rows = 0;
  int mvs_cols = 0;
  int mvs_stride = 0;
  int sb_tmvp_size = 0;
  assert(cm->tmvp_sample_step > 0);
  int sample = cm->tmvp_sample_step;

  compute_tmvp_mi_info(cm, &mvs_rows, &mvs_cols, &mvs_stride, &sb_tmvp_size);

  const int dirs[4][2] = { { -1, 0 }, { 0, -1 }, { 1, 0 }, { 0, 1 } };
  for (int sb_row = 0; sb_row < mvs_rows; sb_row += sb_tmvp_size) {
    const int start_row = sb_row;
    const int end_row = AVMMIN(sb_row + sb_tmvp_size, mvs_rows);
    for (int sb_col = 0; sb_col < mvs_cols; sb_col += sb_tmvp_size) {
      const int start_col = sb_col;
      const int end_col = AVMMIN(sb_col + sb_tmvp_size, mvs_cols);
      for (int row = start_row; row < end_row; row += sample) {
        for (int col = start_col; col < end_col; col += sample) {
          const TPL_MV_REF *cur_tpl_mvs = cm->tpl_mvs_rows[row] + col;
          if (cur_tpl_mvs->mfmv0.as_int != INVALID_MV) {
            for (int dir = 0; dir < 4; ++dir) {
              const int neighbor_row = row + dirs[dir][0] * sample;
              const int neighbor_col = col + dirs[dir][1] * sample;
              if (neighbor_row >= start_row && neighbor_row < end_row &&
                  neighbor_col >= start_col && neighbor_col < end_col &&
                  cm->tpl_mvs_rows[neighbor_row][neighbor_col].mfmv0.as_int ==
                      INVALID_MV) {
                cm->tpl_mvs_rows[neighbor_row][neighbor_col].mfmv0.as_int =
                    cur_tpl_mvs->mfmv0.as_int;
                cm->tpl_mvs_rows[neighbor_row][neighbor_col].ref_frame_offset =
                    cur_tpl_mvs->ref_frame_offset;
              }
            }
          }
        }
      }
    }
  }
}

static void tip_blk_average_filter_mv(AV2_COMMON *cm) {
  int mvs_rows = 0;
  int mvs_cols = 0;
  int mvs_stride = 0;
  int sb_tmvp_size = 0;
  assert(cm->tmvp_sample_step > 0);
  int sample = cm->tmvp_sample_step;

  compute_tmvp_mi_info(cm, &mvs_rows, &mvs_cols, &mvs_stride, &sb_tmvp_size);

#define DIV_SHIFT_BITS 16
  // Avoid the division operation. Maximum 5 MVs would be used for MV smoothing.
  // weight_div_mult[i] where i is the number of MVs are available.
  // The value of weight_div_mult[i] is to implement 1/i without division with
  // the shift of (weight_div_mult[i] >> 16)
  const int weight_div_mult[6] = { 0, 65536, 32768, 21845, 16384, 13107 };
  const int sb_stride = MAX_SB_TMVP_SIZE;
  int_mv tpl_mfs[MAX_SB_TMVP_SIZE * MAX_SB_TMVP_SIZE];
  for (int sb_row = 0; sb_row < mvs_rows; sb_row += sb_tmvp_size) {
    const int start_row = sb_row;
    const int end_row = AVMMIN(sb_row + sb_tmvp_size, mvs_rows);
    for (int sb_col = 0; sb_col < mvs_cols; sb_col += sb_tmvp_size) {
      const int start_col = sb_col;
      const int end_col = AVMMIN(sb_col + sb_tmvp_size, mvs_cols);
      for (int row = start_row; row < end_row; row += sample) {
        const int i0 = row - sample;
        const int i1 = row + sample;
        for (int col = start_col; col < end_col; col += sample) {
          const int j0 = col - sample;
          const int j1 = col + sample;
          int weights = 0;
          int sum_mv_row = 0;
          int sum_mv_col = 0;
          if (cm->tpl_mvs_rows[row][col].mfmv0.as_int != INVALID_MV) {
            weights++;
            sum_mv_row += cm->tpl_mvs_rows[row][col].mfmv0.as_mv.row;
            sum_mv_col += cm->tpl_mvs_rows[row][col].mfmv0.as_mv.col;
          }

          if (i0 >= start_row) {
            if (cm->tpl_mvs_rows[i0][col].mfmv0.as_int != INVALID_MV) {
              weights++;
              sum_mv_row += cm->tpl_mvs_rows[i0][col].mfmv0.as_mv.row;
              sum_mv_col += cm->tpl_mvs_rows[i0][col].mfmv0.as_mv.col;
            }
          }

          if (i1 < end_row) {
            if (cm->tpl_mvs_rows[i1][col].mfmv0.as_int != INVALID_MV) {
              weights++;
              sum_mv_row += cm->tpl_mvs_rows[i1][col].mfmv0.as_mv.row;
              sum_mv_col += cm->tpl_mvs_rows[i1][col].mfmv0.as_mv.col;
            }
          }

          if (j0 >= start_col) {
            if (cm->tpl_mvs_rows[row][j0].mfmv0.as_int != INVALID_MV) {
              weights++;
              sum_mv_row += cm->tpl_mvs_rows[row][j0].mfmv0.as_mv.row;
              sum_mv_col += cm->tpl_mvs_rows[row][j0].mfmv0.as_mv.col;
            }
          }

          if (j1 < end_col) {
            if (cm->tpl_mvs_rows[row][j1].mfmv0.as_int != INVALID_MV) {
              weights++;
              sum_mv_row += cm->tpl_mvs_rows[row][j1].mfmv0.as_mv.row;
              sum_mv_col += cm->tpl_mvs_rows[row][j1].mfmv0.as_mv.col;
            }
          }

          const int blk_pos_in_sb = (row - sb_row) * sb_stride + (col - sb_col);
          if (weights) {
            const int scale_factor = weight_div_mult[weights];
            const int64_t scale_mv_row = (int64_t)sum_mv_row * scale_factor;
            const int64_t scale_mv_col = (int64_t)sum_mv_col * scale_factor;
            tpl_mfs[blk_pos_in_sb].as_mv.row =
                (MV_COMP_DATA_TYPE)ROUND_POWER_OF_TWO_SIGNED_64(scale_mv_row,
                                                                DIV_SHIFT_BITS);
            tpl_mfs[blk_pos_in_sb].as_mv.col =
                (MV_COMP_DATA_TYPE)ROUND_POWER_OF_TWO_SIGNED_64(scale_mv_col,
                                                                DIV_SHIFT_BITS);
          } else {
            tpl_mfs[blk_pos_in_sb].as_int = INVALID_MV;
          }
        }
      }

      for (int row = start_row; row < end_row; row += sample) {
        for (int col = start_col; col < end_col; col += sample) {
          const int blk_pos_in_sb = (row - sb_row) * sb_stride + (col - sb_col);
          cm->tpl_mvs_rows[row][col].mfmv0.as_int =
              tpl_mfs[blk_pos_in_sb].as_int;
        }
      }
    }
  }
}

static void tip_config_tip_parameter(AV2_COMMON *cm) {
  TIP *tip_ref = &cm->tip_ref;
  const OrderHintInfo *const order_hint_info = &cm->seq_params.order_hint_info;
  const int cur_order_hint = cm->cur_frame->display_order_hint;

  MV_REFERENCE_FRAME nearest_rf[2] = { tip_ref->ref_frame[0],
                                       tip_ref->ref_frame[1] };

  RefCntBuffer *ref0_frame_buf = get_ref_frame_buf(cm, nearest_rf[0]);
  const int ref0_frame_order_hint = ref0_frame_buf->display_order_hint;
  const int cur_to_ref0_offset =
      get_relative_dist(order_hint_info, cur_order_hint, ref0_frame_order_hint);

  RefCntBuffer *ref1_frame_buf = get_ref_frame_buf(cm, nearest_rf[1]);
  const int ref1_frame_order_hint = ref1_frame_buf->display_order_hint;
  const int cur_to_ref1_offset =
      get_relative_dist(order_hint_info, cur_order_hint, ref1_frame_order_hint);

  int ref_frames_offset = 0;
  if (cm->has_both_sides_refs) {
    ref_frames_offset = get_relative_dist(
        order_hint_info, ref1_frame_order_hint, ref0_frame_order_hint);
  } else {
    ref_frames_offset = get_relative_dist(
        order_hint_info, ref0_frame_order_hint, ref1_frame_order_hint);
  }
  tip_ref->ref_frame_buffer[0] = ref0_frame_buf;
  tip_ref->ref_frame_buffer[1] = ref1_frame_buf;
  tip_ref->ref_scale_factor[0] = &cm->sf_identity;//get_ref_scale_factors_const(cm, nearest_rf[0]);
  tip_ref->ref_scale_factor[1] = &cm->sf_identity;//get_ref_scale_factors_const(cm, nearest_rf[1]);
  tip_ref->ref_frames_offset_sf[0] =
      tip_derive_scale_factor(cur_to_ref0_offset, ref_frames_offset);
  tip_ref->ref_frames_offset_sf[1] =
      tip_derive_scale_factor(cur_to_ref1_offset, ref_frames_offset);
  tip_ref->ref_frames_offset = AVMMIN(ref_frames_offset, MAX_FRAME_DISTANCE);
  tip_ref->ref_offset[0] = cur_to_ref0_offset;
  tip_ref->ref_offset[1] = cur_to_ref1_offset;
  tip_ref->ref_order_hint[0] = ref0_frame_order_hint;
  tip_ref->ref_order_hint[1] = ref1_frame_order_hint;
}

void av2_setup_tip_motion_field(AV2_COMMON *cm) {
  if (cm->features.tip_frame_mode) {
    tip_config_tip_parameter(cm);
    tip_temporal_scale_motion_field(cm, cm->tip_ref.ref_frames_offset);
    if (cm->features.allow_tip_hole_fill) {
      tip_fill_motion_field_holes(cm);
      tip_blk_average_filter_mv(cm);
    }
    av2_fill_tpl_mvs_sample_gap(cm);

    cm->features.use_optflow_tip =
        cm->features.tip_frame_mode && cm->has_both_sides_refs;
  }
}

static void enc_check_enable_tip_mode(AV2_COMMON *cm) {
  const TPL_MV_REF *tpl_mvs_base = cm->tpl_mvs;
  const int mvs_rows =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_rows, TMVP_SHIFT_BITS);
  const int mvs_cols =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_cols, TMVP_SHIFT_BITS);
  const int mvs_stride = mvs_cols;

  assert(cm->tmvp_sample_step > 0);
  const int sample = cm->tmvp_sample_step;

  int count = 0;
  for (int blk_row = 0; blk_row < mvs_rows; blk_row += sample) {
    for (int blk_col = 0; blk_col < mvs_cols; blk_col += sample) {
      const int tpl_offset = blk_row * mvs_stride + blk_col;
      const TPL_MV_REF *tpl_mvs = tpl_mvs_base + tpl_offset;
      if (tpl_mvs->mfmv0.as_int != INVALID_MV) {
        ++count;
      }
    }
  }

  count *= sample * sample;

  // Percentage of number of blocks with available motion field
  const int percent = (count * 100) / (mvs_rows * mvs_cols);
  if (percent < TIP_ENABLE_COUNT_THRESHOLD) {
    cm->features.tip_frame_mode = TIP_FRAME_DISABLED;
  } else {
    cm->features.tip_frame_mode = TIP_FRAME_AS_REF;
  }
}

static void enc_decide_tip_mode(AV2_COMMON *cm) {
  TIP *tip_ref = &cm->tip_ref;
  if (cm->current_frame.frame_type == KEY_FRAME ||
      cm->current_frame.frame_type == INTRA_ONLY_FRAME ||
      cm->current_frame.frame_type == S_FRAME) {
    cm->features.tip_frame_mode = TIP_FRAME_DISABLED;
    tip_ref->ref_frame[0] = NONE_FRAME;
    tip_ref->ref_frame[1] = NONE_FRAME;
    return;
  }

  MV_REFERENCE_FRAME nearest_rf[2] = { tip_ref->ref_frame[0],
                                       tip_ref->ref_frame[1] };

  const int tip_mode_allowed = nearest_rf[0] != NONE_FRAME &&
                               nearest_rf[1] != NONE_FRAME &&
                               is_ref_motion_field_eligible_by_frame_size(
                                   cm, get_ref_frame_buf(cm, nearest_rf[0])) &&
                               is_ref_motion_field_eligible_by_frame_size(
                                   cm, get_ref_frame_buf(cm, nearest_rf[1]));

  if (tip_mode_allowed && (is_ref_motion_field_eligible_by_frame_type(
                               get_ref_frame_buf(cm, nearest_rf[0])) ||
                           is_ref_motion_field_eligible_by_frame_type(
                               get_ref_frame_buf(cm, nearest_rf[1])))) {
    enc_check_enable_tip_mode(cm);

    if (cm->features.tip_frame_mode) {
      cm->features.allow_tip_hole_fill = cm->seq_params.enable_tip_hole_fill;
    }
  } else {
    cm->features.tip_frame_mode = TIP_FRAME_DISABLED;
    cm->features.allow_tip_hole_fill = false;
    tip_ref->ref_frame[0] = NONE_FRAME;
    tip_ref->ref_frame[1] = NONE_FRAME;
  }
}

void av2_enc_setup_tip_motion_field(AV2_COMMON *cm) {
  enc_decide_tip_mode(cm);
  av2_setup_tip_motion_field(cm);
}

MAKE_BFP_SAD_WRAPPER_COMMON(avm_highbd_sad8x8)
MAKE_BFP_SAD_WRAPPER_COMMON(avm_highbd_sad16x8)
MAKE_BFP_SAD_WRAPPER_COMMON(avm_highbd_sad8x16)
MAKE_BFP_SAD_WRAPPER_COMMON(avm_highbd_sad16x16)

unsigned int get_highbd_sad(const uint16_t *src_ptr, int source_stride,
                            const uint16_t *ref_ptr, int ref_stride, int bd,
                            int bw, int bh) {
  if (bd == 8) {
    if (bw == 8 && bh == 8)
      return avm_highbd_sad8x8_8(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 16 && bh == 8)
      return avm_highbd_sad16x8_8(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 8 && bh == 16)
      return avm_highbd_sad8x16_8(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 16 && bh == 16)
      return avm_highbd_sad16x16_8(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 12 && bh == 12)
      return avm_highbd_sad12x12(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 20 && bh == 12)
      return avm_highbd_sad20x12(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 12 && bh == 20)
      return avm_highbd_sad12x20(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 20 && bh == 20)
      return avm_highbd_sad20x20(src_ptr, source_stride, ref_ptr, ref_stride);
    else {
      assert(0);
      return 0;
    }
  } else if (bd == 10) {
    if (bw == 8 && bh == 8)
      return avm_highbd_sad8x8_10(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 16 && bh == 8)
      return avm_highbd_sad16x8_10(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 8 && bh == 16)
      return avm_highbd_sad8x16_10(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 16 && bh == 16)
      return avm_highbd_sad16x16_10(src_ptr, source_stride, ref_ptr,
                                    ref_stride);
    else {
      assert(0);
      return 0;
    }
  } else if (bd == 12) {
    if (bw == 8 && bh == 8)
      return avm_highbd_sad8x8_12(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 16 && bh == 8)
      return avm_highbd_sad16x8_12(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 8 && bh == 16)
      return avm_highbd_sad8x16_12(src_ptr, source_stride, ref_ptr, ref_stride);
    else if (bw == 16 && bh == 16)
      return avm_highbd_sad16x16_12(src_ptr, source_stride, ref_ptr,
                                    ref_stride);
    else {
      assert(0);
      return 0;
    }
  } else {
    assert(0);
    return 0;
  }
}
// Build an 8x8 block in the TIP frame
static AVM_INLINE void tip_build_inter_predictors_8x8(
    const AV2_COMMON *cm, MACROBLOCKD *xd, int plane, BLOCK_SIZE unit_bsize,
    const MV mv[2], int mi_x, int mi_y, uint16_t **mc_buf,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsFunc calc_subpel_params_func,
    uint16_t *dst, int dst_stride, uint16_t *dst0_16_refinemv,
    uint16_t *dst1_16_refinemv, ReferenceArea ref_area[2],
    MB_MODE_INFO *mbmi) {
  // MV refinement is disabled; retain the scratch-buffer interface.
  // TODO(any): currently this only works for y plane
  assert(plane == 0);

  int bw = block_size_wide[unit_bsize];
  int bh = block_size_high[unit_bsize];

  const int bd = cm->seq_params.bit_depth;

  const int ss_x = plane ? cm->seq_params.subsampling_x : 0;
  const int ss_y = plane ? cm->seq_params.subsampling_y : 0;
  const int comp_pixel_x = (mi_x >> ss_x);
  const int comp_pixel_y = (mi_y >> ss_y);
  const int comp_bw = bw >> ss_x;
  const int comp_bh = bh >> ss_y;

  int_mv mv_refined[2 * 4];
  memset(mv_refined, 0, 2 * 4 * sizeof(int_mv));

  CONV_BUF_TYPE *org_buf = xd->tmp_conv_dst;
  xd->tmp_conv_dst = tmp_conv_dst;

  mbmi->mv[0].as_mv = mv[0];
  mbmi->mv[1].as_mv = mv[1];
  mbmi->ref_frame[0] = TIP_FRAME;
  mbmi->ref_frame[1] = NONE_FRAME;
  mbmi->interp_fltr = cm->tip_interp_filter;
  mbmi->use_intrabc[xd->tree_type == CHROMA_PART] = 0;
  mbmi->use_intrabc[0] = 0;
  mbmi->motion_mode = SIMPLE_TRANSLATION;
  mbmi->sb_type[PLANE_TYPE_Y] = unit_bsize;
  mbmi->interinter_comp.type = COMPOUND_AVERAGE;
  mbmi->max_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
  mbmi->pb_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
  mbmi->morph_pred = 0;
  mbmi->refinemv_flag = 0;

  uint16_t *refinemv_ref0 = NULL;
  uint16_t *refinemv_ref1 = NULL;

  MV best_mv_ref[2] = { { mbmi->mv[0].as_mv.row, mbmi->mv[0].as_mv.col },
                        { mbmi->mv[1].as_mv.row, mbmi->mv[1].as_mv.col } };

  int apply_refinemv = (is_refinemv_allowed_tip_blocks(cm, mbmi) && plane == 0);
  assert(IMPLIES(bw > 16, !apply_refinemv));

  if (apply_refinemv) {
    uint16_t *dst_ref0 = NULL, *dst_ref1 = NULL;
    dst_ref0 = &dst0_16_refinemv[0];
    dst_ref1 = &dst1_16_refinemv[0];
    mbmi->refinemv_flag = 1;

    apply_mv_refinement(cm, xd, plane, mbmi, bw, bh, mi_x, mi_y, mc_buf, mv,
                        calc_subpel_params_func, comp_pixel_x, comp_pixel_y,
                        dst_ref0, dst_ref1, &refinemv_ref0, &refinemv_ref1,
                        best_mv_ref, bw, bh, ref_area);
    REFINEMV_SUBMB_INFO *refinemv_subinfo = &xd->refinemv_subinfo[0];
    fill_subblock_refine_mv(refinemv_subinfo, bw, bh, best_mv_ref[0],
                            best_mv_ref[1]);
  }

  if (plane == 0) {
    mv_refined[0].as_mv = convert_mv_to_1_16th_pel(&best_mv_ref[0]);
    mv_refined[1].as_mv = convert_mv_to_1_16th_pel(&best_mv_ref[1]);
  }

  // Arrays to hold optical flow offsets.
  int vxy_bufs[4 * 4] = { 0 };
  int *vx0 = vxy_bufs;
  int *vx1 = vxy_bufs + (4 * 1);
  int *vy0 = vxy_bufs + (4 * 2);
  int *vy1 = vxy_bufs + (4 * 3);

  // Pointers to gradient and dst buffers
  int16_t *gx0 = xd->opfl_gxy_bufs,
          *gy0 = xd->opfl_gxy_bufs + (MAX_SB_SQUARE * 1),
          *gx1 = xd->opfl_gxy_bufs + (MAX_SB_SQUARE * 2),
          *gy1 = xd->opfl_gxy_bufs + (MAX_SB_SQUARE * 3);
  uint16_t *dst0 = NULL, *dst1 = NULL;

  dst0 = xd->opfl_dst_bufs;
  dst1 = xd->opfl_dst_bufs + MAX_SB_SQUARE;
  int do_pred = 1;
  int opfl_dst_stride = bw;
  if (refinemv_ref0 != NULL && refinemv_ref1 != NULL) {
    dst0 = refinemv_ref0;
    dst1 = refinemv_ref1;
    opfl_dst_stride = REFINEMV_SUBBLOCK_WIDTH +
                      2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES);
    do_pred = 0;
  }

  int do_opfl =
      is_optflow_refinement_enabled(cm, xd, mbmi, plane, 1 /* tip_ref_frame */);
  assert(IMPLIES(bw > 8, !do_opfl));

  const unsigned int sad_thres =
      cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT ? 15 : 6;

  const int use_4x4 = 0;
  if (do_opfl) {
    if (do_pred) {
      assert(opfl_dst_stride == bw);
      InterPredParams params0, params1;
      av2_opfl_build_inter_predictor(cm, xd, plane, mbmi, bw, bh, mi_x, mi_y,
                                     mc_buf, &params0, calc_subpel_params_func,
                                     0, dst0, &best_mv_ref[0], bw, bh);
      av2_opfl_build_inter_predictor(cm, xd, plane, mbmi, bw, bh, mi_x, mi_y,
                                     mc_buf, &params1, calc_subpel_params_func,
                                     1, dst1, &best_mv_ref[1], bw, bh);
    }
    const unsigned int sad = get_highbd_sad(dst0, opfl_dst_stride, dst1,
                                            opfl_dst_stride, bd, bw, bh);
    if (sad < sad_thres) {
      do_opfl = 0;
    }
  }

  if (do_opfl) {
    // Initialize refined mv
    const MV mv0 = best_mv_ref[0];
    const MV mv1 = best_mv_ref[1];

    for (int mvi = 0; mvi < 4; mvi++) {
      mv_refined[mvi * 2].as_mv = mv0;
      mv_refined[mvi * 2 + 1].as_mv = mv1;
    }
    // Refine MV using optical flow. The final output MV will be in 1/16
    // precision.
    av2_get_optflow_based_mv(cm, xd, plane, mbmi, mv_refined, bw, bh, mi_x,
                             mi_y, 0 /* build_for_decode */, mc_buf,
                             calc_subpel_params_func, gx0, gy0, gx1, gy1, vx0,
                             vy0, vx1, vy1, dst0, dst1, opfl_dst_stride, 0,
                             use_4x4, best_mv_ref, bw, bh);
    xd->opfl_vxy_bufs[0] = *vx0;
    xd->opfl_vxy_bufs[N_OF_OFFSETS * 1] = *vx1;
    xd->opfl_vxy_bufs[N_OF_OFFSETS * 2] = *vy0;
    xd->opfl_vxy_bufs[N_OF_OFFSETS * 3] = *vy1;
  }

  if (plane == 0) {
    xd->mv_refined[0] = mv_refined[0];
    xd->mv_refined[1] = mv_refined[1];
  }

  BacpBlockData bacp_block_data[2 * N_OF_OFFSETS];
  const struct scale_factors *const sf0 = cm->tip_ref.ref_scale_factor[0];
  const struct scale_factors *const sf1 = cm->tip_ref.ref_scale_factor[1];
  uint8_t use_bacp = cm->features.enable_imp_msk_bld && !av2_is_scaled(sf0) &&
                     !av2_is_scaled(sf1);

  for (int ref = 0; ref < 2; ++ref) {
    const struct scale_factors *const sf = cm->tip_ref.ref_scale_factor[ref];
    struct buf_2d *const pred_buf = &xd->plane[plane].pre[ref];

    InterPredParams inter_pred_params;
    av2_init_inter_params(&inter_pred_params, comp_bw, comp_bh, comp_pixel_y,
                          comp_pixel_x, ss_x, ss_y, bd, 0, sf, pred_buf,
                          cm->tip_interp_filter);

    if (apply_refinemv || do_opfl) {
      inter_pred_params.use_ref_padding = 1;
      inter_pred_params.ref_area = &ref_area[ref];
    }

    inter_pred_params.comp_mode = UNIFORM_COMP;

    inter_pred_params.border_data.enable_bacp = use_bacp;
    inter_pred_params.border_data.bacp_block_data =
        &bacp_block_data[0];  // Always point to the first ref
    inter_pred_params.sb_type = mbmi->sb_type[PLANE_TYPE_Y];
    inter_pred_params.mask_comp = mbmi->interinter_comp;

    inter_pred_params.conv_params =
        get_conv_params_no_round(ref, plane, tmp_conv_dst, MAX_SB_SIZE, 1, bd);

    if (do_opfl) {
      av2_opfl_rebuild_inter_predictor(
          dst, dst_stride, plane, mv_refined, &inter_pred_params, xd, mi_x,
          mi_y, 0 /* build_for_decode */, cm, bw, ref, mc_buf,
          calc_subpel_params_func, use_4x4, mbmi, bh, mv, 0);
    } else {
      const MV mv_1_16th_pel = convert_mv_to_1_16th_pel(&best_mv_ref[ref]);
      av2_build_one_inter_predictor(dst, dst_stride, &mv_1_16th_pel,
                                    &inter_pred_params, xd, mi_x, mi_y, ref,
                                    mc_buf, calc_subpel_params_func);
    }
  }

  xd->tmp_conv_dst = org_buf;
}

// The 8-bit twin of the function above: from the 8-bit views of the two references (pre_lbd)
static AVM_INLINE void tip_build_inter_predictors_8x8_lbd(
    const AV2_COMMON *cm, MACROBLOCKD *xd, int plane, BLOCK_SIZE unit_bsize,
    const MV mv[2], int mi_x, int mi_y,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsLbdFunc calc_subpel_params_func,
    uint8_t *dst, int dst_stride, uint8_t *dst0_16_refinemv,
    uint8_t *dst1_16_refinemv, ReferenceArea ref_area[2],
    MB_MODE_INFO *mbmi, const struct buf_2d_lbd pre_lbd[2]) {
  // MV refinement is disabled; retain the scratch-buffer interface.
  // TODO(any): currently this only works for y plane
  assert(plane == 0);

  int bw = block_size_wide[unit_bsize];
  int bh = block_size_high[unit_bsize];

  const int bd = cm->seq_params.bit_depth;

  const int ss_x = plane ? cm->seq_params.subsampling_x : 0;
  const int ss_y = plane ? cm->seq_params.subsampling_y : 0;
  const int comp_pixel_x = (mi_x >> ss_x);
  const int comp_pixel_y = (mi_y >> ss_y);
  const int comp_bw = bw >> ss_x;
  const int comp_bh = bh >> ss_y;

  int_mv mv_refined[2 * 4];
  memset(mv_refined, 0, 2 * 4 * sizeof(int_mv));

  CONV_BUF_TYPE *org_buf = xd->tmp_conv_dst;
  xd->tmp_conv_dst = tmp_conv_dst;

  mbmi->mv[0].as_mv = mv[0];
  mbmi->mv[1].as_mv = mv[1];
  mbmi->ref_frame[0] = TIP_FRAME;
  mbmi->ref_frame[1] = NONE_FRAME;
  mbmi->interp_fltr = cm->tip_interp_filter;
  mbmi->use_intrabc[xd->tree_type == CHROMA_PART] = 0;
  mbmi->use_intrabc[0] = 0;
  mbmi->motion_mode = SIMPLE_TRANSLATION;
  mbmi->sb_type[PLANE_TYPE_Y] = unit_bsize;
  mbmi->interinter_comp.type = COMPOUND_AVERAGE;
  mbmi->max_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
  mbmi->pb_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
  mbmi->morph_pred = 0;
  mbmi->refinemv_flag = 0;

  uint8_t *refinemv_ref0 = NULL;
  uint8_t *refinemv_ref1 = NULL;

  MV best_mv_ref[2] = { { mbmi->mv[0].as_mv.row, mbmi->mv[0].as_mv.col },
                        { mbmi->mv[1].as_mv.row, mbmi->mv[1].as_mv.col } };

  int apply_refinemv = (is_refinemv_allowed_tip_blocks(cm, mbmi) && plane == 0);
  assert(IMPLIES(bw > 16, !apply_refinemv));

  if (apply_refinemv) {
    uint8_t *dst_ref0 = NULL, *dst_ref1 = NULL;
    dst_ref0 = &dst0_16_refinemv[0];
    dst_ref1 = &dst1_16_refinemv[0];
    mbmi->refinemv_flag = 1;

    apply_mv_refinement_lbd(cm, xd, plane, mbmi, bw, bh, mi_x, mi_y, mv,
                        calc_subpel_params_func, comp_pixel_x, comp_pixel_y,
                        dst_ref0, dst_ref1, &refinemv_ref0, &refinemv_ref1,
                        best_mv_ref, bw, bh, ref_area, pre_lbd);
    REFINEMV_SUBMB_INFO *refinemv_subinfo = &xd->refinemv_subinfo[0];
    fill_subblock_refine_mv(refinemv_subinfo, bw, bh, best_mv_ref[0],
                            best_mv_ref[1]);
  }

  if (plane == 0) {
    mv_refined[0].as_mv = convert_mv_to_1_16th_pel(&best_mv_ref[0]);
    mv_refined[1].as_mv = convert_mv_to_1_16th_pel(&best_mv_ref[1]);
  }

  // Arrays to hold optical flow offsets.
  int vxy_bufs[4 * 4] = { 0 };
  int *vx0 = vxy_bufs;
  int *vx1 = vxy_bufs + (4 * 1);
  int *vy0 = vxy_bufs + (4 * 2);
  int *vy1 = vxy_bufs + (4 * 3);

  // Pointers to gradient and dst buffers
  int16_t *gx0 = xd->opfl_gxy_bufs,
          *gy0 = xd->opfl_gxy_bufs + (MAX_SB_SQUARE * 1),
          *gx1 = xd->opfl_gxy_bufs + (MAX_SB_SQUARE * 2),
          *gy1 = xd->opfl_gxy_bufs + (MAX_SB_SQUARE * 3);
  uint8_t *dst0 = NULL, *dst1 = NULL;

  // The 8-bit P0 and P1 use the storage of the 16-bit ones
  dst0 = (uint8_t *)xd->opfl_dst_bufs;
  dst1 = dst0 + MAX_SB_SQUARE;
  int do_pred = 1;
  int opfl_dst_stride = bw;
  if (refinemv_ref0 != NULL && refinemv_ref1 != NULL) {
    dst0 = refinemv_ref0;
    dst1 = refinemv_ref1;
    opfl_dst_stride = REFINEMV_SUBBLOCK_WIDTH +
                      2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES);
    do_pred = 0;
  }

  int do_opfl =
      is_optflow_refinement_enabled(cm, xd, mbmi, plane, 1 /* tip_ref_frame */);
  assert(IMPLIES(bw > 8, !do_opfl));

  const unsigned int sad_thres =
      cm->features.tip_frame_mode == TIP_FRAME_AS_OUTPUT ? 15 : 6;

  const int use_4x4 = 0;
  if (do_opfl) {
    if (do_pred) {
      assert(opfl_dst_stride == bw);
      InterPredParams params0, params1;
      av2_opfl_build_inter_predictor_lbd(cm, xd, plane, mbmi, bw, bh, mi_x, mi_y,
                                     &params0, calc_subpel_params_func,
                                     0, dst0, &best_mv_ref[0], bw, bh, &pre_lbd[0]);
      av2_opfl_build_inter_predictor_lbd(cm, xd, plane, mbmi, bw, bh, mi_x, mi_y,
                                     &params1, calc_subpel_params_func,
                                     1, dst1, &best_mv_ref[1], bw, bh, &pre_lbd[1]);
    }
    // The optical flow runs on 8x8 units only (above): the 8x8 SAD, as at bd = 8
    assert(bw == 8 && bh == 8);
    const unsigned int sad = svt_aom_sad8x8(dst0, opfl_dst_stride, dst1,
                                            opfl_dst_stride);
    if (sad < sad_thres) {
      do_opfl = 0;
    }
  }

  if (do_opfl) {
    // Initialize refined mv
    const MV mv0 = best_mv_ref[0];
    const MV mv1 = best_mv_ref[1];

    for (int mvi = 0; mvi < 4; mvi++) {
      mv_refined[mvi * 2].as_mv = mv0;
      mv_refined[mvi * 2 + 1].as_mv = mv1;
    }
    // Refine MV using optical flow. The final output MV will be in 1/16
    // precision.
    av2_get_optflow_based_mv_lbd(cm, xd, plane, mbmi, mv_refined, bw, bh, mi_x,
                             mi_y, 0 /* build_for_decode */,
                             calc_subpel_params_func, gx0, gy0, gx1, gy1, vx0,
                             vy0, vx1, vy1, dst0, dst1, opfl_dst_stride, 0,
                             use_4x4, best_mv_ref, bw, bh, pre_lbd);
    xd->opfl_vxy_bufs[0] = *vx0;
    xd->opfl_vxy_bufs[N_OF_OFFSETS * 1] = *vx1;
    xd->opfl_vxy_bufs[N_OF_OFFSETS * 2] = *vy0;
    xd->opfl_vxy_bufs[N_OF_OFFSETS * 3] = *vy1;
  }

  if (plane == 0) {
    xd->mv_refined[0] = mv_refined[0];
    xd->mv_refined[1] = mv_refined[1];
  }

  BacpBlockData bacp_block_data[2 * N_OF_OFFSETS];
  const struct scale_factors *const sf0 = cm->tip_ref.ref_scale_factor[0];
  const struct scale_factors *const sf1 = cm->tip_ref.ref_scale_factor[1];
  uint8_t use_bacp = cm->features.enable_imp_msk_bld && !av2_is_scaled(sf0) &&
                     !av2_is_scaled(sf1);

  for (int ref = 0; ref < 2; ++ref) {
    const struct scale_factors *const sf = cm->tip_ref.ref_scale_factor[ref];
    struct buf_2d *const pred_buf = &xd->plane[plane].pre[ref];

    InterPredParams inter_pred_params;
    av2_init_inter_params(&inter_pred_params, comp_bw, comp_bh, comp_pixel_y,
                          comp_pixel_x, ss_x, ss_y, bd, 0, sf, pred_buf,
                          cm->tip_interp_filter);

    if (apply_refinemv || do_opfl) {
      inter_pred_params.use_ref_padding = 1;
      inter_pred_params.ref_area = &ref_area[ref];
    }

    inter_pred_params.comp_mode = UNIFORM_COMP;

    inter_pred_params.border_data.enable_bacp = use_bacp;
    inter_pred_params.border_data.bacp_block_data =
        &bacp_block_data[0];  // Always point to the first ref
    inter_pred_params.sb_type = mbmi->sb_type[PLANE_TYPE_Y];
    inter_pred_params.mask_comp = mbmi->interinter_comp;

    inter_pred_params.conv_params =
        get_conv_params_no_round(ref, plane, tmp_conv_dst, MAX_SB_SIZE, 1, bd);

    if (do_opfl) {
      av2_opfl_rebuild_inter_predictor_lbd(
          dst, dst_stride, plane, mv_refined, &inter_pred_params, xd, mi_x,
          mi_y, 0 /* build_for_decode */, cm, bw, ref,
          calc_subpel_params_func, use_4x4, mbmi, bh, mv, 0, &pre_lbd[ref]);
    } else {
      const MV mv_1_16th_pel = convert_mv_to_1_16th_pel(&best_mv_ref[ref]);
      av2_build_one_inter_predictor_lbd(dst, dst_stride, &mv_1_16th_pel,
                                    &inter_pred_params, xd, mi_x, mi_y, ref,
                                    &pre_lbd[ref], calc_subpel_params_func);
    }
  }

  xd->tmp_conv_dst = org_buf;
}

static AVM_INLINE void tip_build_inter_predictors_8x8_and_bigger(
    const AV2_COMMON *cm, MACROBLOCKD *xd, int plane, TIP_PLANE *tip_plane,
    const MV mv[2], int bw, int bh, int mi_x, int mi_y, uint16_t **mc_buf,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsFunc calc_subpel_params_func,
    MB_MODE_INFO *tip_mbmi) {
  TIP_PLANE *const tip = &tip_plane[plane];
  struct buf_2d *const dst_buf = &tip->dst;
  uint16_t *const dst = dst_buf->buf;

  BLOCK_SIZE unit_bsize = get_tip_bsize_from_bw_bh(bw, bh);
  int unit_bw = block_size_wide[unit_bsize];
  int unit_bh = block_size_high[unit_bsize];
  xd->tree_type = SHARED_PART;
  const int width = (cm->mi_params.mi_cols << MI_SIZE_LOG2);
  const int height = (cm->mi_params.mi_rows << MI_SIZE_LOG2);
  xd->mb_to_top_edge = -GET_MV_SUBPEL(mi_y);
  xd->mb_to_bottom_edge = GET_MV_SUBPEL(height - bh - mi_y);
  xd->mb_to_left_edge = -GET_MV_SUBPEL(mi_x);
  xd->mb_to_right_edge = GET_MV_SUBPEL(width - bw - mi_x);
  const int ss_x = plane ? cm->seq_params.subsampling_x : 0;
  const int ss_y = plane ? cm->seq_params.subsampling_y : 0;
  const int comp_pixel_x = (mi_x >> ss_x);
  const int comp_pixel_y = (mi_y >> ss_y);
  const int comp_bw = bw >> ss_x;
  const int comp_bh = bh >> ss_y;

  const int has_both_sides_refs = cm->has_both_sides_refs;
  const int tip_wtd_index = cm->tip_global_wtd_index;
  const int8_t tip_weight = tip_weighting_factors[tip_wtd_index];
  const int is_compound = tip_weight != TIP_SINGLE_WTD;

  uint16_t
      dst0_16_refinemv[2 *
                       (REFINEMV_SUBBLOCK_WIDTH +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES)) *
                       (REFINEMV_SUBBLOCK_HEIGHT +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES))];
  uint16_t
      dst1_16_refinemv[2 *
                       (REFINEMV_SUBBLOCK_WIDTH +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES)) *
                       (REFINEMV_SUBBLOCK_HEIGHT +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES))];

  const int apply_refinemv =
      (cm->seq_params.enable_refinemv && cm->seq_params.enable_tip_refinemv &&
       plane == 0 && has_both_sides_refs && is_compound &&
       tip_weight == TIP_EQUAL_WTD);

  ReferenceArea ref_area[2];
  const int do_opfl = cm->features.opfl_refine_type != REFINE_NONE &&
                      cm->seq_params.enable_tip_refinemv &&
                      cm->features.use_optflow_tip && plane == 0;
  int is_tip_mv_refine_disabled_for_unit_size_16x16 =
      is_tip_mv_refinement_disabled_for_unit_size_16x16(
          unit_bh, cm->seq_params.enable_tip_refinemv,
          cm->features.tip_frame_mode);
  const int do_ref_area_pad = cm->seq_params.enable_tip_refinemv &&
                              cm->has_both_sides_refs &&
                              !is_tip_mv_refine_disabled_for_unit_size_16x16;
  if (do_ref_area_pad) {
    MB_MODE_INFO *mbmi = &tip_mbmi[0];
    mbmi->mv[0].as_mv = mv[0];
    mbmi->mv[1].as_mv = mv[1];
    mbmi->ref_frame[0] = TIP_FRAME;
    mbmi->ref_frame[1] = NONE_FRAME;
    mbmi->interp_fltr = EIGHTTAP_REGULAR;
    mbmi->use_intrabc[xd->tree_type == CHROMA_PART] = 0;
    mbmi->use_intrabc[0] = 0;
    mbmi->morph_pred = 0;
    mbmi->motion_mode = SIMPLE_TRANSLATION;
    mbmi->sb_type[PLANE_TYPE_Y] = unit_bsize;
    mbmi->interinter_comp.type = COMPOUND_AVERAGE;
    mbmi->max_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
    mbmi->pb_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
    const int mi_row = -xd->mb_to_top_edge >> MI_SUBPEL_SIZE_LOG2;
    const int mi_col = -xd->mb_to_left_edge >> MI_SUBPEL_SIZE_LOG2;
    mbmi->chroma_ref_info.mi_row_chroma_base = mi_row;
    mbmi->chroma_ref_info.mi_col_chroma_base = mi_col;
    av2_get_reference_area_with_padding(cm, xd, plane, mbmi, mv, comp_bw,
                                        comp_bh, mi_x, mi_y, ref_area, comp_bw,
                                        comp_bh);
  }

  int dst_stride = dst_buf->stride;
  if (plane == 0 && !is_tip_mv_refine_disabled_for_unit_size_16x16 &&
      is_any_mv_refinement_allowed_in_tip(cm) && is_compound &&
      tip_weight == TIP_EQUAL_WTD && (do_opfl || apply_refinemv)) {
    if (bw != unit_bw || bh != unit_bh) {
      for (int h = 0; h < bh; h += unit_bh) {
        for (int w = 0; w < bw; w += unit_bw) {
          dst_buf->buf = dst + h * dst_stride + w;
          tip_build_inter_predictors_8x8_and_bigger(
              cm, xd, plane, tip_plane, mv, unit_bw, unit_bh, mi_x + w,
              mi_y + h, mc_buf, tmp_conv_dst, calc_subpel_params_func,
              tip_mbmi);
        }
      }
      dst_buf->buf = dst;
      return;
    }
    tip_build_inter_predictors_8x8(
        cm, xd, plane, unit_bsize, mv, mi_x, mi_y, mc_buf, tmp_conv_dst,
        calc_subpel_params_func, dst, dst_stride, dst0_16_refinemv,
        dst1_16_refinemv, ref_area, &tip_mbmi[1]);
    return;
  }

  const int bd = cm->seq_params.bit_depth;

  if (plane == 0) {
    xd->mv_refined[0].as_mv = convert_mv_to_1_16th_pel(&mv[0]);
    xd->mv_refined[1].as_mv = convert_mv_to_1_16th_pel(&mv[1]);
  }

  BacpBlockData bacp_block_data[2 * N_OF_OFFSETS];
  const struct scale_factors *const sf0 = cm->tip_ref.ref_scale_factor[0];
  const struct scale_factors *const sf1 = cm->tip_ref.ref_scale_factor[1];
  uint8_t use_bacp = is_compound && tip_weight == TIP_EQUAL_WTD &&
                     cm->features.enable_imp_msk_bld && !av2_is_scaled(sf0) &&
                     !av2_is_scaled(sf1);

  for (int ref = 0; ref < 1 + is_compound; ++ref) {
    const struct scale_factors *const sf = cm->tip_ref.ref_scale_factor[ref];
    struct buf_2d *const pred_buf = &xd->plane[plane].pre[ref];

    InterPredParams inter_pred_params;
    av2_init_inter_params(&inter_pred_params, comp_bw, comp_bh, comp_pixel_y,
                          comp_pixel_x, ss_x, ss_y, bd, 0, sf, pred_buf,
                          cm->tip_interp_filter);

    if (is_compound) {
      inter_pred_params.comp_mode = UNIFORM_COMP;
    }

    inter_pred_params.border_data.enable_bacp = use_bacp;
    inter_pred_params.border_data.bacp_block_data =
        &bacp_block_data[0];  // Always point to the first ref
    inter_pred_params.sb_type = unit_bsize;
    if (is_compound) {
      inter_pred_params.mask_comp.type = COMPOUND_AVERAGE;
    }

    inter_pred_params.conv_params = get_conv_params_no_round(
        ref, plane, tmp_conv_dst, MAX_SB_SIZE, is_compound, bd);

    set_tip_interp_weight_factor(cm, ref, &inter_pred_params);

    if (do_ref_area_pad) {
      inter_pred_params.use_ref_padding = 1;
      inter_pred_params.ref_area = &ref_area[ref];
    }

    const MV mv_1_16th_pel =
        plane ? xd->mv_refined[ref].as_mv : convert_mv_to_1_16th_pel(&mv[ref]);

    av2_build_one_inter_predictor(dst, dst_buf->stride, &mv_1_16th_pel,
                                  &inter_pred_params, xd, mi_x, mi_y, ref,
                                  mc_buf, calc_subpel_params_func);
  }
}

// The 8-bit twin of the function above: into the 8-bit view of the TIP frame, from the 8-bit views of
// the two references (pre_lbd)
static AVM_INLINE void tip_build_inter_predictors_8x8_and_bigger_lbd(
    const AV2_COMMON *cm, MACROBLOCKD *xd, int plane, TIP_PLANE *tip_plane,
    const MV mv[2], int bw, int bh, int mi_x, int mi_y,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsLbdFunc calc_subpel_params_func,
    MB_MODE_INFO *tip_mbmi, const struct buf_2d_lbd pre_lbd[2]) {
  TIP_PLANE *const tip = &tip_plane[plane];
  struct buf_2d *const dst_buf = &tip->dst;
  uint8_t *const dst = dst_buf->buf8;

  BLOCK_SIZE unit_bsize = get_tip_bsize_from_bw_bh(bw, bh);
  int unit_bw = block_size_wide[unit_bsize];
  int unit_bh = block_size_high[unit_bsize];
  xd->tree_type = SHARED_PART;
  const int width = (cm->mi_params.mi_cols << MI_SIZE_LOG2);
  const int height = (cm->mi_params.mi_rows << MI_SIZE_LOG2);
  xd->mb_to_top_edge = -GET_MV_SUBPEL(mi_y);
  xd->mb_to_bottom_edge = GET_MV_SUBPEL(height - bh - mi_y);
  xd->mb_to_left_edge = -GET_MV_SUBPEL(mi_x);
  xd->mb_to_right_edge = GET_MV_SUBPEL(width - bw - mi_x);
  const int ss_x = plane ? cm->seq_params.subsampling_x : 0;
  const int ss_y = plane ? cm->seq_params.subsampling_y : 0;
  const int comp_pixel_x = (mi_x >> ss_x);
  const int comp_pixel_y = (mi_y >> ss_y);
  const int comp_bw = bw >> ss_x;
  const int comp_bh = bh >> ss_y;

  const int has_both_sides_refs = cm->has_both_sides_refs;
  const int tip_wtd_index = cm->tip_global_wtd_index;
  const int8_t tip_weight = tip_weighting_factors[tip_wtd_index];
  const int is_compound = tip_weight != TIP_SINGLE_WTD;

  uint8_t
      dst0_16_refinemv[2 *
                       (REFINEMV_SUBBLOCK_WIDTH +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES)) *
                       (REFINEMV_SUBBLOCK_HEIGHT +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES))];
  uint8_t
      dst1_16_refinemv[2 *
                       (REFINEMV_SUBBLOCK_WIDTH +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES)) *
                       (REFINEMV_SUBBLOCK_HEIGHT +
                        2 * (SUBBLK_REF_EXT_LINES + SMVR_SEARCH_EXT_LINES))];

  const int apply_refinemv =
      (cm->seq_params.enable_refinemv && cm->seq_params.enable_tip_refinemv &&
       plane == 0 && has_both_sides_refs && is_compound &&
       tip_weight == TIP_EQUAL_WTD);

  ReferenceArea ref_area[2];
  const int do_opfl = cm->features.opfl_refine_type != REFINE_NONE &&
                      cm->seq_params.enable_tip_refinemv &&
                      cm->features.use_optflow_tip && plane == 0;
  int is_tip_mv_refine_disabled_for_unit_size_16x16 =
      is_tip_mv_refinement_disabled_for_unit_size_16x16(
          unit_bh, cm->seq_params.enable_tip_refinemv,
          cm->features.tip_frame_mode);
  const int do_ref_area_pad = cm->seq_params.enable_tip_refinemv &&
                              cm->has_both_sides_refs &&
                              !is_tip_mv_refine_disabled_for_unit_size_16x16;
  if (do_ref_area_pad) {
    MB_MODE_INFO *mbmi = &tip_mbmi[0];
    mbmi->mv[0].as_mv = mv[0];
    mbmi->mv[1].as_mv = mv[1];
    mbmi->ref_frame[0] = TIP_FRAME;
    mbmi->ref_frame[1] = NONE_FRAME;
    mbmi->interp_fltr = EIGHTTAP_REGULAR;
    mbmi->use_intrabc[xd->tree_type == CHROMA_PART] = 0;
    mbmi->use_intrabc[0] = 0;
    mbmi->morph_pred = 0;
    mbmi->motion_mode = SIMPLE_TRANSLATION;
    mbmi->sb_type[PLANE_TYPE_Y] = unit_bsize;
    mbmi->interinter_comp.type = COMPOUND_AVERAGE;
    mbmi->max_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
    mbmi->pb_mv_precision = MV_PRECISION_ONE_EIGHTH_PEL;
    const int mi_row = -xd->mb_to_top_edge >> MI_SUBPEL_SIZE_LOG2;
    const int mi_col = -xd->mb_to_left_edge >> MI_SUBPEL_SIZE_LOG2;
    mbmi->chroma_ref_info.mi_row_chroma_base = mi_row;
    mbmi->chroma_ref_info.mi_col_chroma_base = mi_col;
    av2_get_reference_area_with_padding(cm, xd, plane, mbmi, mv, comp_bw,
                                        comp_bh, mi_x, mi_y, ref_area, comp_bw,
                                        comp_bh);
  }

  int dst_stride = dst_buf->stride8;
  if (plane == 0 && !is_tip_mv_refine_disabled_for_unit_size_16x16 &&
      is_any_mv_refinement_allowed_in_tip(cm) && is_compound &&
      tip_weight == TIP_EQUAL_WTD && (do_opfl || apply_refinemv)) {
    if (bw != unit_bw || bh != unit_bh) {
      for (int h = 0; h < bh; h += unit_bh) {
        for (int w = 0; w < bw; w += unit_bw) {
          dst_buf->buf8 = dst + h * dst_stride + w;
          tip_build_inter_predictors_8x8_and_bigger_lbd(
              cm, xd, plane, tip_plane, mv, unit_bw, unit_bh, mi_x + w,
              mi_y + h, tmp_conv_dst, calc_subpel_params_func,
              tip_mbmi, pre_lbd);
        }
      }
      dst_buf->buf8 = dst;
      return;
    }
    tip_build_inter_predictors_8x8_lbd(
        cm, xd, plane, unit_bsize, mv, mi_x, mi_y, tmp_conv_dst,
        calc_subpel_params_func, dst, dst_stride, dst0_16_refinemv,
        dst1_16_refinemv, ref_area, &tip_mbmi[1], pre_lbd);
    return;
  }

  const int bd = cm->seq_params.bit_depth;

  if (plane == 0) {
    xd->mv_refined[0].as_mv = convert_mv_to_1_16th_pel(&mv[0]);
    xd->mv_refined[1].as_mv = convert_mv_to_1_16th_pel(&mv[1]);
  }

  BacpBlockData bacp_block_data[2 * N_OF_OFFSETS];
  const struct scale_factors *const sf0 = cm->tip_ref.ref_scale_factor[0];
  const struct scale_factors *const sf1 = cm->tip_ref.ref_scale_factor[1];
  uint8_t use_bacp = is_compound && tip_weight == TIP_EQUAL_WTD &&
                     cm->features.enable_imp_msk_bld && !av2_is_scaled(sf0) &&
                     !av2_is_scaled(sf1);

  for (int ref = 0; ref < 1 + is_compound; ++ref) {
    const struct scale_factors *const sf = cm->tip_ref.ref_scale_factor[ref];
    struct buf_2d *const pred_buf = &xd->plane[plane].pre[ref];

    InterPredParams inter_pred_params;
    av2_init_inter_params(&inter_pred_params, comp_bw, comp_bh, comp_pixel_y,
                          comp_pixel_x, ss_x, ss_y, bd, 0, sf, pred_buf,
                          cm->tip_interp_filter);

    if (is_compound) {
      inter_pred_params.comp_mode = UNIFORM_COMP;
    }

    inter_pred_params.border_data.enable_bacp = use_bacp;
    inter_pred_params.border_data.bacp_block_data =
        &bacp_block_data[0];  // Always point to the first ref
    inter_pred_params.sb_type = unit_bsize;
    if (is_compound) {
      inter_pred_params.mask_comp.type = COMPOUND_AVERAGE;
    }

    inter_pred_params.conv_params = get_conv_params_no_round(
        ref, plane, tmp_conv_dst, MAX_SB_SIZE, is_compound, bd);

    set_tip_interp_weight_factor(cm, ref, &inter_pred_params);

    if (do_ref_area_pad) {
      inter_pred_params.use_ref_padding = 1;
      inter_pred_params.ref_area = &ref_area[ref];
    }

    const MV mv_1_16th_pel =
        plane ? xd->mv_refined[ref].as_mv : convert_mv_to_1_16th_pel(&mv[ref]);

    av2_build_one_inter_predictor_lbd(dst, dst_buf->stride8, &mv_1_16th_pel,
                                  &inter_pred_params, xd, mi_x, mi_y, ref,
                                  &pre_lbd[ref], calc_subpel_params_func);
  }
}

static AVM_INLINE void tip_component_build_inter_predictors(
    const AV2_COMMON *cm, MACROBLOCKD *xd, int plane, TIP_PLANE *tip_plane,
    const MV mv[2], int bw, int bh, int mi_x, int mi_y, uint16_t **mc_buf,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsFunc calc_subpel_params_func,
    MB_MODE_INFO *tip_mbmi) {
  tip_build_inter_predictors_8x8_and_bigger(
      cm, xd, plane, tip_plane, mv, bw, bh, mi_x, mi_y, mc_buf, tmp_conv_dst,
      calc_subpel_params_func, tip_mbmi);
}

// The 8-bit twin of the function above
static AVM_INLINE void tip_component_build_inter_predictors_lbd(
    const AV2_COMMON *cm, MACROBLOCKD *xd, int plane, TIP_PLANE *tip_plane,
    const MV mv[2], int bw, int bh, int mi_x, int mi_y,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsLbdFunc calc_subpel_params_func,
    MB_MODE_INFO *tip_mbmi, const struct buf_2d_lbd pre_lbd[2]) {
  tip_build_inter_predictors_8x8_and_bigger_lbd(
      cm, xd, plane, tip_plane, mv, bw, bh, mi_x, mi_y, tmp_conv_dst,
      calc_subpel_params_func, tip_mbmi, pre_lbd);
}

static INLINE void tip_setup_pred_plane(struct buf_2d *dst, uint16_t *src,
                                        int width, int height, int crop_width,
                                        int crop_height, int stride,
                                        int tpl_row, int tpl_col,
                                        const struct scale_factors *scale,
                                        int subsampling_x, int subsampling_y) {
  const int x = tpl_col >> subsampling_x;
  const int y = tpl_row >> subsampling_y;
  dst->buf = src + scaled_buffer_offset(x, y, stride, scale);
  dst->buf0 = src;
  dst->width = width;
  dst->height = height;
  dst->crop_width = crop_width;
  dst->crop_height = crop_height;
  dst->stride = stride;
}

// The 8-bit twin of the function above: the 8-bit view of dst
static INLINE void tip_setup_pred_plane_lbd(struct buf_2d *dst, uint8_t *src,
                                        int width, int height, int crop_width,
                                        int crop_height, int stride,
                                        int tpl_row, int tpl_col,
                                        const struct scale_factors *scale,
                                        int subsampling_x, int subsampling_y) {
  const int x = tpl_col >> subsampling_x;
  const int y = tpl_row >> subsampling_y;
  dst->buf8 = src + scaled_buffer_offset(x, y, stride, scale);
  dst->buf8_0 = src;
  dst->width = width;
  dst->height = height;
  dst->crop_width = crop_width;
  dst->crop_height = crop_height;
  dst->stride8 = stride;
}

static AVM_INLINE void tip_component_setup_dst_planes(
    AV2_COMMON *const cm, TIP_PLANE *const tip_plane, const int plane,
    const int tpl_row, const int tpl_col) {
  const YV12_BUFFER_CONFIG *src = &cm->tip_ref.tip_frame->buf;
  TIP_PLANE *const pd = &tip_plane[plane];
  int is_uv = 0;
  int subsampling_x = 0;
  int subsampling_y = 0;
  if (plane > 0) {
    is_uv = 1;
    subsampling_x = cm->seq_params.subsampling_x;
    subsampling_y = cm->seq_params.subsampling_y;
  }
  tip_setup_pred_plane(&pd->dst, src->buffers[plane], src->widths[is_uv],
                       src->heights[is_uv], src->crop_widths[is_uv],
                       src->crop_heights[is_uv], src->strides[is_uv], tpl_row,
                       tpl_col, NULL, subsampling_x, subsampling_y);
}

// The 8-bit twin of the function above: the 8-bit planes of the TIP frame
static AVM_INLINE void tip_component_setup_dst_planes_lbd(
    AV2_COMMON *const cm, TIP_PLANE *const tip_plane, const int plane,
    const int tpl_row, const int tpl_col) {
  const YV12_BUFFER_CONFIG *src = &cm->tip_ref.tip_frame->buf;
  TIP_PLANE *const pd = &tip_plane[plane];
  int is_uv = 0;
  int subsampling_x = 0;
  int subsampling_y = 0;
  if (plane > 0) {
    is_uv = 1;
    subsampling_x = cm->seq_params.subsampling_x;
    subsampling_y = cm->seq_params.subsampling_y;
  }
  tip_setup_pred_plane_lbd(&pd->dst, src->buffers8[plane], src->widths[is_uv],
                       src->heights[is_uv], src->crop_widths[is_uv],
                       src->crop_heights[is_uv], src->strides[is_uv], tpl_row,
                       tpl_col, NULL, subsampling_x, subsampling_y);
}

void av2_tip_setup_tip_frame_row(AV2_COMMON *cm, MACROBLOCKD *xd, int blk_row,
                                 int blk_col_start, int blk_row_end,
                                 int blk_col_end, int mvs_stride,
                                 int unit_blk_size, int max_allow_blk_size,
                                 uint16_t **mc_buf, CONV_BUF_TYPE *tmp_conv_dst,
                                 CalcSubpelParamsFunc calc_subpel_params_func,
                                 int copy_refined_mvs) {


  const int num_planes = av2_num_planes(cm);
  av2_setup_block_planes(
      xd, cm->seq_params.subsampling_x, cm->seq_params.subsampling_y, num_planes);
  xd->bd = cm->seq_params.bit_depth;
  xd->mi_stride = cm->mi_params.mi_stride;

  const int tpl_row = blk_row << TMVP_MI_SZ_LOG2;
  const int tpl_col = blk_col_start << TMVP_MI_SZ_LOG2;
  xd->mi_row = tpl_row >> MI_SIZE_LOG2;
  xd->mi_col = tpl_col >> MI_SIZE_LOG2;

  const int frame_width = (cm->mi_params.mi_cols << MI_SIZE_LOG2);
  const int frame_height = (cm->mi_params.mi_rows << MI_SIZE_LOG2);
  xd->mb_to_top_edge = -GET_MV_SUBPEL(tpl_row);
  xd->mb_to_bottom_edge = GET_MV_SUBPEL(frame_height - unit_blk_size - tpl_row);
  xd->mb_to_left_edge = -GET_MV_SUBPEL(tpl_col);
  xd->mb_to_right_edge = GET_MV_SUBPEL(frame_width - unit_blk_size - tpl_col);
  xd->tree_type = SHARED_PART;
  xd->tmp_conv_dst = tmp_conv_dst;

  assert(xd->opfl_vxy_bufs != NULL);
  assert(xd->opfl_gxy_bufs != NULL);
  assert(xd->opfl_dst_bufs != NULL);
  assert(cm->tip_ref.tip_frame != NULL);
  assert(cm->tip_ref.ref_frame_buffer[0] != NULL);
  assert(cm->tip_ref.ref_frame_buffer[1] != NULL);


  TIP *tip_ref = &cm->tip_ref;
  const TPL_MV_REF *tpl_mvs_base = cm->tpl_mvs;
  int enable_tip_refinemv = cm->seq_params.enable_tip_refinemv;

  MV zero_mv[2];
  memset(zero_mv, 0, sizeof(zero_mv));

  MB_MODE_INFO tip_mbmi[2];
  av2_zero(tip_mbmi);

  const int step = (unit_blk_size >> TMVP_MI_SZ_LOG2);
  for (int blk_col = blk_col_start; blk_col < blk_col_end; blk_col += step) {
    const int tpl_offset = blk_row * mvs_stride;
    const TPL_MV_REF *tpl_mvs = tpl_mvs_base + tpl_offset;
    const int current_tpl_col = blk_col << TMVP_MI_SZ_LOG2;

    int blk_width = unit_blk_size;
    int blk_height = unit_blk_size;
    if (is_tip_mv_refinement_disabled_for_unit_size_16x16(
            unit_blk_size, enable_tip_refinemv, cm->features.tip_frame_mode)) {
      blk_width = get_tip_block_width_with_same_mv(
          cm, tpl_mvs, unit_blk_size, blk_col, blk_col_end, max_allow_blk_size);
    }

    tpl_mvs = tpl_mvs + blk_col;
    MV mv[2];
    if (tpl_mvs->mfmv0.as_int != 0 && tpl_mvs->mfmv0.as_int != INVALID_MV) {
      tip_get_mv_projection(&mv[0], tpl_mvs->mfmv0.as_mv,
                            tip_ref->ref_frames_offset_sf[0]);
      tip_get_mv_projection(&mv[1], tpl_mvs->mfmv0.as_mv,
                            tip_ref->ref_frames_offset_sf[1]);
      mv[0].row = (MV_COMP_DATA_TYPE)clamp(
          mv[0].row + cm->tip_global_motion.as_mv.row, MV_LOW + 1, MV_UPP - 1);
      mv[0].col = (MV_COMP_DATA_TYPE)clamp(
          mv[0].col + cm->tip_global_motion.as_mv.col, MV_LOW + 1, MV_UPP - 1);
      mv[1].row = (MV_COMP_DATA_TYPE)clamp(
          mv[1].row + cm->tip_global_motion.as_mv.row, MV_LOW + 1, MV_UPP - 1);
      mv[1].col = (MV_COMP_DATA_TYPE)clamp(
          mv[1].col + cm->tip_global_motion.as_mv.col, MV_LOW + 1, MV_UPP - 1);
    } else {
      mv[0] = cm->tip_global_motion.as_mv;
      mv[1] = cm->tip_global_motion.as_mv;
    }

    for (int plane = 0; plane < av2_num_planes(cm); plane++) {
      if (plane == 0 && copy_refined_mvs) {
        REFINEMV_SUBMB_INFO *refinemv_subinfo = &xd->refinemv_subinfo[0];
        fill_subblock_refine_mv(refinemv_subinfo, blk_width, blk_height, mv[0],
                                mv[1]);
        xd->opfl_vxy_bufs[0] = 0;
        xd->opfl_vxy_bufs[N_OF_OFFSETS * 1] = 0;
        xd->opfl_vxy_bufs[N_OF_OFFSETS * 2] = 0;
        xd->opfl_vxy_bufs[N_OF_OFFSETS * 3] = 0;
      }

      setup_pred_planes_for_tip(&cm->tip_ref, xd, plane, plane + 1,
                                current_tpl_col >> MI_SIZE_LOG2,
                                tpl_row >> MI_SIZE_LOG2);

      tip_component_setup_dst_planes(cm, xd->tip_plane, plane, tpl_row,
                                     current_tpl_col);
      tip_component_build_inter_predictors(
          cm, xd, plane, xd->tip_plane, mv, blk_width, blk_height, current_tpl_col,
          tpl_row, mc_buf, tmp_conv_dst, calc_subpel_params_func, tip_mbmi);

      if (plane == 0 && copy_refined_mvs) {
        MB_MODE_INFO mbmi;
        av2_zero(mbmi);
        mbmi.sb_type[PLANE_TYPE_Y] =
            get_tip_bsize_from_bw_bh(blk_width, blk_height);
        mbmi.ref_frame[0] = TIP_FRAME;
        mbmi.ref_frame[1] = NONE_FRAME;
        mbmi.mode = NEWMV;
        mbmi.skip_mode = 0;
        mbmi.motion_mode = SIMPLE_TRANSLATION;
        mbmi.interinter_comp.type = COMPOUND_AVERAGE;
        mbmi.cwp_idx = 0;
        mbmi.refinemv_flag = 0;

        // Save the MVs before refinement into the TMVP list.
        mbmi.mv[0].as_mv = cm->tip_global_motion.as_mv;
        mbmi.mv[1].as_mv = cm->tip_global_motion.as_mv;

        const int x_inside_boundary =
            AVMMIN(blk_width >> MI_SIZE_LOG2, (blk_col_end - blk_col)
                                                  << TMVP_SHIFT_BITS);
        const int y_inside_boundary =
            AVMMIN(step << TMVP_SHIFT_BITS, (blk_row_end - blk_row)
                                                << TMVP_SHIFT_BITS);
        if (cm->seq_params.order_hint_info.enable_ref_frame_mvs) {
          if (enable_refined_mvs_in_tmvp(cm, xd, &mbmi)) {
            av2_copy_frame_refined_mvs(cm, xd, &mbmi,
                                       blk_row << TMVP_SHIFT_BITS,
                                       blk_col << TMVP_SHIFT_BITS,
                                       x_inside_boundary, y_inside_boundary);
          } else {
            av2_copy_frame_mvs(cm, xd, &mbmi, blk_row << TMVP_SHIFT_BITS,
                               blk_col << TMVP_SHIFT_BITS, x_inside_boundary,
                               y_inside_boundary);
          }
        }
      }
    }
    blk_col += (blk_width >> TMVP_MI_SZ_LOG2) - step;
  }
}

// The 8-bit twin of the function above: the 8-bit TIP frame from the 8-bit views of the two references
void av2_tip_setup_tip_frame_row_lbd(AV2_COMMON *cm, MACROBLOCKD *xd, int blk_row,
                                 int blk_col_start, int blk_row_end,
                                 int blk_col_end, int mvs_stride,
                                 int unit_blk_size, int max_allow_blk_size,
                                 CONV_BUF_TYPE *tmp_conv_dst,
                                 CalcSubpelParamsLbdFunc calc_subpel_params_func,
                                 int copy_refined_mvs) {


  const int num_planes = av2_num_planes(cm);
  av2_setup_block_planes(
      xd, cm->seq_params.subsampling_x, cm->seq_params.subsampling_y, num_planes);
  xd->bd = cm->seq_params.bit_depth;
  xd->mi_stride = cm->mi_params.mi_stride;

  const int tpl_row = blk_row << TMVP_MI_SZ_LOG2;
  const int tpl_col = blk_col_start << TMVP_MI_SZ_LOG2;
  xd->mi_row = tpl_row >> MI_SIZE_LOG2;
  xd->mi_col = tpl_col >> MI_SIZE_LOG2;

  const int frame_width = (cm->mi_params.mi_cols << MI_SIZE_LOG2);
  const int frame_height = (cm->mi_params.mi_rows << MI_SIZE_LOG2);
  xd->mb_to_top_edge = -GET_MV_SUBPEL(tpl_row);
  xd->mb_to_bottom_edge = GET_MV_SUBPEL(frame_height - unit_blk_size - tpl_row);
  xd->mb_to_left_edge = -GET_MV_SUBPEL(tpl_col);
  xd->mb_to_right_edge = GET_MV_SUBPEL(frame_width - unit_blk_size - tpl_col);
  xd->tree_type = SHARED_PART;
  xd->tmp_conv_dst = tmp_conv_dst;

  assert(xd->opfl_vxy_bufs != NULL);
  assert(xd->opfl_gxy_bufs != NULL);
  assert(xd->opfl_dst_bufs != NULL);
  assert(cm->tip_ref.tip_frame != NULL);
  assert(cm->tip_ref.ref_frame_buffer[0] != NULL);
  assert(cm->tip_ref.ref_frame_buffer[1] != NULL);


  TIP *tip_ref = &cm->tip_ref;
  const TPL_MV_REF *tpl_mvs_base = cm->tpl_mvs;
  int enable_tip_refinemv = cm->seq_params.enable_tip_refinemv;

  MV zero_mv[2];
  memset(zero_mv, 0, sizeof(zero_mv));

  MB_MODE_INFO tip_mbmi[2];
  av2_zero(tip_mbmi);

  const int step = (unit_blk_size >> TMVP_MI_SZ_LOG2);
  for (int blk_col = blk_col_start; blk_col < blk_col_end; blk_col += step) {
    const int tpl_offset = blk_row * mvs_stride;
    const TPL_MV_REF *tpl_mvs = tpl_mvs_base + tpl_offset;
    const int current_tpl_col = blk_col << TMVP_MI_SZ_LOG2;

    int blk_width = unit_blk_size;
    int blk_height = unit_blk_size;
    if (is_tip_mv_refinement_disabled_for_unit_size_16x16(
            unit_blk_size, enable_tip_refinemv, cm->features.tip_frame_mode)) {
      blk_width = get_tip_block_width_with_same_mv(
          cm, tpl_mvs, unit_blk_size, blk_col, blk_col_end, max_allow_blk_size);
    }

    tpl_mvs = tpl_mvs + blk_col;
    MV mv[2];
    if (tpl_mvs->mfmv0.as_int != 0 && tpl_mvs->mfmv0.as_int != INVALID_MV) {
      tip_get_mv_projection(&mv[0], tpl_mvs->mfmv0.as_mv,
                            tip_ref->ref_frames_offset_sf[0]);
      tip_get_mv_projection(&mv[1], tpl_mvs->mfmv0.as_mv,
                            tip_ref->ref_frames_offset_sf[1]);
      mv[0].row = (MV_COMP_DATA_TYPE)clamp(
          mv[0].row + cm->tip_global_motion.as_mv.row, MV_LOW + 1, MV_UPP - 1);
      mv[0].col = (MV_COMP_DATA_TYPE)clamp(
          mv[0].col + cm->tip_global_motion.as_mv.col, MV_LOW + 1, MV_UPP - 1);
      mv[1].row = (MV_COMP_DATA_TYPE)clamp(
          mv[1].row + cm->tip_global_motion.as_mv.row, MV_LOW + 1, MV_UPP - 1);
      mv[1].col = (MV_COMP_DATA_TYPE)clamp(
          mv[1].col + cm->tip_global_motion.as_mv.col, MV_LOW + 1, MV_UPP - 1);
    } else {
      mv[0] = cm->tip_global_motion.as_mv;
      mv[1] = cm->tip_global_motion.as_mv;
    }

    for (int plane = 0; plane < av2_num_planes(cm); plane++) {
      if (plane == 0 && copy_refined_mvs) {
        REFINEMV_SUBMB_INFO *refinemv_subinfo = &xd->refinemv_subinfo[0];
        fill_subblock_refine_mv(refinemv_subinfo, blk_width, blk_height, mv[0],
                                mv[1]);
        xd->opfl_vxy_bufs[0] = 0;
        xd->opfl_vxy_bufs[N_OF_OFFSETS * 1] = 0;
        xd->opfl_vxy_bufs[N_OF_OFFSETS * 2] = 0;
        xd->opfl_vxy_bufs[N_OF_OFFSETS * 3] = 0;
      }

      setup_pred_planes_for_tip(&cm->tip_ref, xd, plane, plane + 1,
                                current_tpl_col >> MI_SIZE_LOG2,
                                tpl_row >> MI_SIZE_LOG2);
      // The 8-bit views of the two references at their frame origins, as the 16-bit ones above
      const struct buf_2d_lbd pre_lbd[2] = {
          { tip_ref->ref_frame_buffer[0]->lbd_buf[plane],
            tip_ref->ref_frame_buffer[0]->lbd_stride[plane] },
          { tip_ref->ref_frame_buffer[1]->lbd_buf[plane],
            tip_ref->ref_frame_buffer[1]->lbd_stride[plane] }
      };

      tip_component_setup_dst_planes_lbd(cm, xd->tip_plane, plane, tpl_row,
                                     current_tpl_col);
      tip_component_build_inter_predictors_lbd(
          cm, xd, plane, xd->tip_plane, mv, blk_width, blk_height, current_tpl_col,
          tpl_row, tmp_conv_dst, calc_subpel_params_func, tip_mbmi, pre_lbd);

      if (plane == 0 && copy_refined_mvs) {
        MB_MODE_INFO mbmi;
        av2_zero(mbmi);
        mbmi.sb_type[PLANE_TYPE_Y] =
            get_tip_bsize_from_bw_bh(blk_width, blk_height);
        mbmi.ref_frame[0] = TIP_FRAME;
        mbmi.ref_frame[1] = NONE_FRAME;
        mbmi.mode = NEWMV;
        mbmi.skip_mode = 0;
        mbmi.motion_mode = SIMPLE_TRANSLATION;
        mbmi.interinter_comp.type = COMPOUND_AVERAGE;
        mbmi.cwp_idx = 0;
        mbmi.refinemv_flag = 0;

        // Save the MVs before refinement into the TMVP list.
        mbmi.mv[0].as_mv = cm->tip_global_motion.as_mv;
        mbmi.mv[1].as_mv = cm->tip_global_motion.as_mv;

        const int x_inside_boundary =
            AVMMIN(blk_width >> MI_SIZE_LOG2, (blk_col_end - blk_col)
                                                  << TMVP_SHIFT_BITS);
        const int y_inside_boundary =
            AVMMIN(step << TMVP_SHIFT_BITS, (blk_row_end - blk_row)
                                                << TMVP_SHIFT_BITS);
        if (cm->seq_params.order_hint_info.enable_ref_frame_mvs) {
          if (enable_refined_mvs_in_tmvp(cm, xd, &mbmi)) {
            av2_copy_frame_refined_mvs(cm, xd, &mbmi,
                                       blk_row << TMVP_SHIFT_BITS,
                                       blk_col << TMVP_SHIFT_BITS,
                                       x_inside_boundary, y_inside_boundary);
          } else {
            av2_copy_frame_mvs(cm, xd, &mbmi, blk_row << TMVP_SHIFT_BITS,
                               blk_col << TMVP_SHIFT_BITS, x_inside_boundary,
                               y_inside_boundary);
          }
        }
      }
    }
    blk_col += (blk_width >> TMVP_MI_SZ_LOG2) - step;
  }
}

// Frame processing for TIP
static void tip_setup_tip_frame_plane(
    AV2_COMMON *cm, MACROBLOCKD *xd, int blk_row_start, int blk_col_start,
    int blk_row_end, int blk_col_end, int mvs_stride, int unit_blk_size,
    int max_allow_blk_size, uint16_t **mc_buf, CONV_BUF_TYPE *tmp_conv_dst,
    CalcSubpelParamsFunc calc_subpel_params_func, int copy_refined_mvs) {
  const int step = (unit_blk_size >> TMVP_MI_SZ_LOG2);
  for (int blk_row = blk_row_start; blk_row < blk_row_end; blk_row += step) {
    av2_tip_setup_tip_frame_row(cm, xd, blk_row, blk_col_start, blk_row_end,
                                blk_col_end, mvs_stride, unit_blk_size,
                                max_allow_blk_size, mc_buf, tmp_conv_dst,
                                calc_subpel_params_func, copy_refined_mvs);
  }
}

// The 8-bit twin of the function above
static void tip_setup_tip_frame_plane_lbd(
    AV2_COMMON *cm, MACROBLOCKD *xd, int blk_row_start, int blk_col_start,
    int blk_row_end, int blk_col_end, int mvs_stride, int unit_blk_size,
    int max_allow_blk_size, CONV_BUF_TYPE *tmp_conv_dst,
    CalcSubpelParamsLbdFunc calc_subpel_params_func, int copy_refined_mvs) {
  const int step = (unit_blk_size >> TMVP_MI_SZ_LOG2);
  for (int blk_row = blk_row_start; blk_row < blk_row_end; blk_row += step) {
    av2_tip_setup_tip_frame_row_lbd(cm, xd, blk_row, blk_col_start, blk_row_end,
                                blk_col_end, mvs_stride, unit_blk_size,
                                max_allow_blk_size, tmp_conv_dst,
                                calc_subpel_params_func, copy_refined_mvs);
  }
}

static AVM_INLINE void tip_setup_tip_frame_planes(
    AV2_COMMON *cm, MACROBLOCKD *xd, int blk_row_start, int blk_col_start,
    int blk_row_end, int blk_col_end, int mvs_stride, uint16_t **mc_buf,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsFunc calc_subpel_params_func,
    int copy_refined_mvs, int extend_borders) {
  int unit_blk_size = (get_unit_bsize_for_tip_frame(
                           cm->features.tip_frame_mode, cm->tip_interp_filter,
                           cm->seq_params.enable_tip_refinemv) == BLOCK_16X16)
                          ? 16
                          : 8;
  tip_setup_tip_frame_plane(cm, xd, blk_row_start, blk_col_start, blk_row_end,
                            blk_col_end, mvs_stride, unit_blk_size,
                            MAX_BLOCK_SIZE_WITH_SAME_MV, mc_buf, tmp_conv_dst,
                            calc_subpel_params_func, copy_refined_mvs);
  if (extend_borders) {
    avm_extend_frame_borders(&cm->tip_ref.tip_frame->buf, av2_num_planes(cm),
                             cm->decoding);
  }
}

// The 8-bit twin of the function above: the 8-bit TIP frame, then the borders of its 8-bit planes
static AVM_INLINE void tip_setup_tip_frame_planes_lbd(
    AV2_COMMON *cm, MACROBLOCKD *xd, int blk_row_start, int blk_col_start,
    int blk_row_end, int blk_col_end, int mvs_stride,
    CONV_BUF_TYPE *tmp_conv_dst, CalcSubpelParamsLbdFunc calc_subpel_params_func,
    int copy_refined_mvs, int extend_borders) {
  int unit_blk_size = (get_unit_bsize_for_tip_frame(
                           cm->features.tip_frame_mode, cm->tip_interp_filter,
                           cm->seq_params.enable_tip_refinemv) == BLOCK_16X16)
                          ? 16
                          : 8;
  tip_setup_tip_frame_plane_lbd(cm, xd, blk_row_start, blk_col_start, blk_row_end,
                            blk_col_end, mvs_stride, unit_blk_size,
                            MAX_BLOCK_SIZE_WITH_SAME_MV, tmp_conv_dst,
                            calc_subpel_params_func, copy_refined_mvs);
  if (extend_borders) {
    avm_extend_frame_borders_lbd(&cm->tip_ref.tip_frame->buf, av2_num_planes(cm),
                             cm->decoding);
  }
}

void av2_setup_tip_frame(AV2_COMMON *cm, MACROBLOCKD *xd, uint16_t **mc_buf,
                         CONV_BUF_TYPE *tmp_conv_dst,
                         CalcSubpelParamsFunc calc_subpel_params_func,
                         int copy_refined_mvs) {
  const int mvs_rows =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_rows, TMVP_SHIFT_BITS);
  const int mvs_cols =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_cols, TMVP_SHIFT_BITS);
  tip_setup_tip_frame_planes(cm, xd, 0, 0, mvs_rows, mvs_cols, mvs_cols, mc_buf,
                             tmp_conv_dst, calc_subpel_params_func,
                             copy_refined_mvs, 1);
}

// The 8-bit twin of the function above: the 8-bit TIP frame from the 8-bit views of the two references
void av2_setup_tip_frame_lbd(AV2_COMMON *cm, MACROBLOCKD *xd,
                         CONV_BUF_TYPE *tmp_conv_dst,
                         CalcSubpelParamsLbdFunc calc_subpel_params_func,
                         int copy_refined_mvs) {
  const int mvs_rows =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_rows, TMVP_SHIFT_BITS);
  const int mvs_cols =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_cols, TMVP_SHIFT_BITS);
  tip_setup_tip_frame_planes_lbd(cm, xd, 0, 0, mvs_rows, mvs_cols, mvs_cols,
                             tmp_conv_dst, calc_subpel_params_func,
                             copy_refined_mvs, 1);
}

// Builds the TIP frame without its borders, for a build that is only measured against the source
static void tip_setup_tip_frame_no_borders(AV2_COMMON *cm, MACROBLOCKD *xd) {
  const int mvs_rows =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_rows, TMVP_SHIFT_BITS);
  const int mvs_cols =
      ROUND_POWER_OF_TWO(cm->mi_params.mi_cols, TMVP_SHIFT_BITS);
  if (cm->seq_params.bit_depth == AVM_BITS_8) {
    tip_setup_tip_frame_planes_lbd(cm, xd, 0, 0, mvs_rows, mvs_cols, mvs_cols,
                                   xd->tmp_conv_dst, av2_enc_calc_subpel_params_lbd,
                                   0 /* copy_refined_mvs */, 0);
  } else {
    tip_setup_tip_frame_planes(cm, xd, 0, 0, mvs_rows, mvs_cols, mvs_cols, NULL,
                               xd->tmp_conv_dst, av2_enc_calc_subpel_params,
                               0 /* copy_refined_mvs */, 0);
  }
}

// The TIP frame build at the bit depth of the encode: 8-bit encodes build the 8-bit TIP frame from the 8-bit
// references, the others the 16-bit one
static void tip_build_frame(AV2_COMMON *cm, MACROBLOCKD *xd, int copy_refined_mvs) {
  if (cm->seq_params.bit_depth == AVM_BITS_8) {
    av2_setup_tip_frame_lbd(cm, xd, xd->tmp_conv_dst, av2_enc_calc_subpel_params_lbd, copy_refined_mvs);
  } else {
    av2_setup_tip_frame(cm, xd, NULL, xd->tmp_conv_dst, av2_enc_calc_subpel_params, copy_refined_mvs);
  }
}

// One row of TIP units of the build above, at the bit depth of the encode
static void tip_build_frame_row(AV2_COMMON *cm, MACROBLOCKD *xd, int blk_row, int blk_col_start,
                                int blk_row_end, int blk_col_end, int mvs_stride, int unit_blk_size,
                                int max_allow_blk_size, int copy_refined_mvs) {
  if (cm->seq_params.bit_depth == AVM_BITS_8) {
    av2_tip_setup_tip_frame_row_lbd(cm, xd, blk_row, blk_col_start, blk_row_end, blk_col_end, mvs_stride,
                                    unit_blk_size, max_allow_blk_size, xd->tmp_conv_dst,
                                    av2_enc_calc_subpel_params_lbd, copy_refined_mvs);
  } else {
    av2_tip_setup_tip_frame_row(cm, xd, blk_row, blk_col_start, blk_row_end, blk_col_end, mvs_stride,
                                unit_blk_size, max_allow_blk_size, NULL, xd->tmp_conv_dst,
                                av2_enc_calc_subpel_params, copy_refined_mvs);
  }
}

//from encodeframe.c
static void tip_free_xd_scratch(MACROBLOCKD *xd) {
  svt_aom_free(xd->tmp_conv_dst);
  svt_aom_free(xd->opfl_vxy_bufs);
  svt_aom_free(xd->opfl_gxy_bufs);
  svt_aom_free(xd->opfl_dst_bufs);
  svt_aom_free(xd->opfl_tmp_bufs);
  xd->tmp_conv_dst = NULL;
  xd->opfl_vxy_bufs = NULL;
  xd->opfl_gxy_bufs = NULL;
  xd->opfl_dst_bufs = NULL;
  xd->opfl_tmp_bufs = NULL;
}

static int tip_init_xd(const AV2_COMMON *cm, MACROBLOCKD *xd) {
  memset(xd, 0, sizeof(*xd));
  // 32-byte aligned as avm_memalign(32, ...) in avm: the AVX2 optical-flow kernels use aligned loads on them
  xd->tmp_conv_dst = (CONV_BUF_TYPE *)svt_aom_memalign(
      32, sizeof(*xd->tmp_conv_dst) * MAX_SB_SQUARE);
  xd->opfl_vxy_bufs = (int *)svt_aom_memalign(
      32, sizeof(*xd->opfl_vxy_bufs) * 4 * N_OF_OFFSETS);
  xd->opfl_gxy_bufs = (int16_t *)svt_aom_memalign(
      32, sizeof(*xd->opfl_gxy_bufs) * 4 * MAX_SB_SQUARE);
  xd->opfl_dst_bufs = (uint16_t *)svt_aom_memalign(
      32, sizeof(*xd->opfl_dst_bufs) * 2 * MAX_SB_SQUARE);
  xd->opfl_tmp_bufs = (int16_t *)svt_aom_memalign(
      32, sizeof(*xd->opfl_tmp_bufs) * 2 * MAX_SB_SQUARE);
  if (!xd->tmp_conv_dst || !xd->opfl_vxy_bufs || !xd->opfl_gxy_bufs ||
      !xd->opfl_dst_bufs || !xd->opfl_tmp_bufs) {
    tip_free_xd_scratch(xd);
    return -1;
  }
  av2_setup_block_planes(xd, cm->seq_params.subsampling_x,
                         cm->seq_params.subsampling_y, av2_num_planes(cm));
  xd->bd = cm->seq_params.bit_depth;
  xd->mi_stride = cm->mi_params.mi_stride;
  // as x->e_mbd.global_motion = cm->global_motion in the avm encoder (encoder.c)
  xd->global_motion = cm->global_motion;
  return 0;
}

// SSE of two 8-bit planes. The SIMD kernel sums a whole call in 32-bit lanes: calls of at most 512 columns by 64
// rows cannot overflow them. Integer sums: the result is exact, the one of the same samples at 16 bits.
static int64_t tip_plane_sse_lbd(const uint8_t *a, int a_stride, const uint8_t *b, int b_stride, int width,
                                 int height) {
  int64_t sse = 0;
  for (int y = 0; y < height; y += 64) {
    for (int x = 0; x < width; x += 512) {
      sse += svt_aom_sse(a + (size_t)y * a_stride + x, a_stride, b + (size_t)y * b_stride + x, b_stride,
                         AVMMIN(512, width - x), AVMMIN(64, height - y));
    }
  }
  return sse;
}

// SSE of the weighted-TIP choice, on the visible samples of the source as linked in src: 8-bit encodes compare
// the 8-bit TIP frame with the 8-bit source, on the same samples
static int64_t tip_weight_sse(const AV2_COMMON *cm, const PictureBufferDesc *source_pic,
                              const YV12_BUFFER_CONFIG *src, const YV12_BUFFER_CONFIG *tip) {
  if (cm->seq_params.bit_depth != AVM_BITS_8) {
    int64_t sse = avm_highbd_get_y_sse(src, tip);
    sse += avm_highbd_get_u_sse(src, tip);
    sse += avm_highbd_get_v_sse(src, tip);
    return sse;
  }
  int64_t sse = 0;
  for (int p = 0; p < 3; ++p) {
    const int is_uv = p > 0;
    sse += tip_plane_sse_lbd(source_pic->buffer[p], source_pic->stride[p], tip->buffers8[p],
                             tip->strides[is_uv], src->crop_widths[is_uv], src->crop_heights[is_uv]);
  }
  return sse;
}

static AVM_INLINE void decide_tip_setting_and_setup_tip_frame(
    AV2_COMMON *const cm, PictureBufferDesc *source_pic) {

  MACROBLOCKD *xd = NULL;
  SVT_CALLOC_NO_CHECK(xd, 1, sizeof(*xd));
  if (xd == NULL || tip_init_xd(cm, xd)) {
    SVT_FREE(xd);
    cm->tip_global_wtd_index = 0;
    return;
  }

  YV12_BUFFER_CONFIG svt_source = { 0 };
  const YV12_BUFFER_CONFIG *svt_source_yv12 = NULL;
  const int have_source_pic = (source_pic != NULL);
  if (have_source_pic) {
    svt_av2_link_svt_to_avm_buffers(source_pic, &svt_source,
                                   cm->seq_params.bit_depth);
    svt_source_yv12 = &svt_source;
  }
  if (cm->features.tip_frame_mode) {
    if (is_unequal_weighted_tip_allowed(cm)) {
      int64_t best_sse = INT64_MAX;
      int8_t best_wtd_index = 0;
      YV12_BUFFER_CONFIG *tip_frame_buf = &cm->tip_ref.tip_frame->buf;
      for (int8_t wtd_index = 0; wtd_index < MAX_TIP_WTD_NUM; wtd_index++) {
        cm->tip_global_wtd_index = wtd_index;
        tip_setup_tip_frame_no_borders(cm, xd);

        if (!have_source_pic) continue;

        int64_t this_sse = tip_weight_sse(cm, source_pic, svt_source_yv12, tip_frame_buf);
        if (this_sse < best_sse) {
          best_wtd_index = wtd_index;
          best_sse = this_sse;
        }
      }
      cm->tip_global_wtd_index = have_source_pic ? best_wtd_index : 0;
    } else {
      cm->tip_global_wtd_index = 0;
    }

    tip_build_frame(cm, xd, 0 /* copy_refined_mvs */);
  }

  tip_free_xd_scratch(xd);
  SVT_FREE(xd);
}
#define TIP_COUNT_THRESHOLD 6
// This is an encoder-only function:
// Based on the statistics of the number of blocks coded in TIP mode in
// previous frames, a decision is made whether TIP mode should be enabled.
static AVM_INLINE int could_tip_mode_be_selected(AV2_COMMON *const cm, int one_sided_all) {
  const int cur_order_hint = cm->current_frame.display_order_hint;
  if (cm->bru.enabled) {
    if ((cm->tip_ref.ref_frame[0] == cm->bru.update_ref_idx) ||
        (cm->tip_ref.ref_frame[1] == cm->bru.update_ref_idx)) {
      return 0;
    }
  }

  if (cm->tip_ref.ref_frame[0] == NONE_FRAME ||
      cm->tip_ref.ref_frame[1] == NONE_FRAME)
    return 0;

//   if (cm->cur_frame->refs_restricted_status[cm->tip_ref.ref_frame[0]] ||
//       cm->cur_frame->refs_restricted_status[cm->tip_ref.ref_frame[1]])
//     return 0;

  if (cm->has_both_sides_refs) return 1;
  if (one_sided_all) return 1;
  if (cur_order_hint < INTER_REFS_PER_FRAME) return 1;

  //CHKN_TIP_TODO

//   if (cur_order_hint >= INTER_REFS_PER_FRAME) {
//     const int mvs_rows = cm->mi_params.mi_rows;
//     const int mvs_cols = cm->mi_params.mi_cols;
//     const int mvs_total = mvs_rows * mvs_cols;

//     for (int index = 0; index < INTER_REFS_PER_FRAME; ++index) {
//       const int percent = (cpi->tip_mode_count[index] * 100) / mvs_total;
//       if (percent >= TIP_COUNT_THRESHOLD) {
//         return 1;
//       }
//     }
//   }

  return 0;
}
void av2_enc_setup_tip_frame(AV2_COMMON *const cm,
                             PictureBufferDesc *source_pic, int one_sided_all) {

  cm->tip_global_motion.as_int = 0;
  cm->tip_interp_filter = MULTITAP_SHARP;
  cm->tip_global_wtd_index = 0;

  if (cm->seq_params.enable_tip && could_tip_mode_be_selected(cm, one_sided_all)) {
    if (cm->features.allow_ref_frame_mvs &&
        (cm->has_both_sides_refs || cm->ref_frames_info.num_past_refs >= 2)) {

      av2_enc_setup_tip_motion_field(cm);
      if (cm->features.tip_frame_mode) {
        decide_tip_setting_and_setup_tip_frame(cm, source_pic);
      }

    } else {
      cm->features.tip_frame_mode = TIP_FRAME_DISABLED;
    }
  } else {
    cm->features.tip_frame_mode = TIP_FRAME_DISABLED;
  }

  if (cm->features.allow_ref_frame_mvs &&
      cm->features.tip_frame_mode == TIP_FRAME_DISABLED) {
    // TPL mvs at non-sampled locations will be filled after it is hole-filled
    // and smoothed.
    av2_fill_tpl_mvs_sample_gap(cm);
  }

  //const int cur_order_hint = cm->current_frame.display_order_hint;
  //if (!cm->has_both_sides_refs && cur_order_hint < INTER_REFS_PER_FRAME) {
  //  cpi->tip_mode_count[cur_order_hint] = 0;
  //}
}

// Compare only visible samples. The source is at the bit depth of the TIP frame: 8 bits in 8-bit encodes, 16
// otherwise.
// Sum of squared differences of two 16-bit planes. The SIMD kernel sums at most 512 columns per call, so that its
// 32-bit lanes cannot overflow at 10 bits; deeper samples take the C loop. Integer sums: the result is exact.
static int64_t tip_plane_sse(const uint16_t *a, int a_stride, const uint16_t *b,
                             int b_stride, int width, int height, int bd) {
  int64_t sse = 0;
  if (bd > 10) {
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const int diff = a[(size_t)y * a_stride + x] - b[(size_t)y * b_stride + x];
        sse += (int64_t)diff * diff;
      }
    }
    return sse;
  }
  for (int x = 0; x < width; x += 512) {
    sse += svt_aom_highbd_sse((const uint8_t *)(a + x), a_stride,
                              (const uint8_t *)(b + x), b_stride,
                              AVMMIN(512, width - x), height);
  }
  return sse;
}

// SSE of the rows r0 .. r0 + rows - 1 of plane p of the TIP frame against the source, at the bit depth of the
// encode: 8-bit encodes compare the 8-bit TIP frame with the 8-bit source
static int64_t tip_source_plane_sse(const AV2_COMMON *cm, const PictureBufferDesc *source, int p, int r0,
                                    int width, int rows) {
  const YV12_BUFFER_CONFIG *tip = &cm->tip_ref.tip_frame->buf;
  const int src_stride = source->stride[p];
  const int tip_stride = tip->strides[p != 0];
  if (cm->seq_params.bit_depth == AVM_BITS_8) {
    return tip_plane_sse_lbd(source->buffer[p] + (size_t)r0 * src_stride, src_stride,
                             tip->buffers8[p] + (size_t)r0 * tip_stride, tip_stride, width, rows);
  }
  const uint16_t *src = (const uint16_t *)source->buffer[p];
  return tip_plane_sse(src + (size_t)r0 * src_stride, src_stride, tip->buffers[p] + (size_t)r0 * tip_stride,
                       tip_stride, width, rows, cm->seq_params.bit_depth);
}

static int64_t tip_source_sse(const AV2_COMMON *cm,
                              const PictureBufferDesc *source) {
  int64_t sse = 0;
  for (int p = 0; p < av2_num_planes(cm); ++p) {
    const int ss_x = p ? cm->seq_params.subsampling_x : 0;
    const int ss_y = p ? cm->seq_params.subsampling_y : 0;
    const int width = (cm->width + (1 << ss_x) - 1) >> ss_x;
    const int height = (cm->height + (1 << ss_y) - 1) >> ss_y;
    sse += tip_source_plane_sse(cm, source, p, 0, width, height);
  }
  return sse;
}

// With tip_ctrls.output_rank_band_period (avm hl_sf.tip_direct_output_rank_band_period, tip_search.c), the TIP direct
// output search ranks its offset candidates on bands of TIP_RANK_BAND_HEIGHT luma rows. A band holds whole rows of
// TIP units of either size (8x8 or 16x16). SVT does not loop filter the TIP frame in this search, so the SSE after
// the loop filter of avm is the SSE of the build.
#define TIP_RANK_BAND_LOG2 4
#define TIP_RANK_BAND_HEIGHT (1 << TIP_RANK_BAND_LOG2)

// The band ranking: band b of the frame is ranked if b % period == period / 2.
typedef struct {
  int64_t rdmult;
  int bit_depth;
  int mvs_rows;
  int mvs_cols;
  int period;
  // Bands in the frame and bands ranked on. The SSE of the ranked bands times
  // num_bands / num_ranked estimates the SSE of the frame.
  int num_bands;
  int num_ranked;
  // SSE of the ranked bands in the zero-offset build.
  int64_t sse0;
  // Luma rows of the tops of the ranked bands, in build order.
  int *band_y0;
} TipRankBands;

// SSE of the TIP frame against the source on the band of luma rows starting at
// y0 and the chroma rows it covers.
static int64_t tip_band_sse(const AV2_COMMON *cm,
                            const PictureBufferDesc *source, int y0) {
  const int y1 = AVMMIN(y0 + TIP_RANK_BAND_HEIGHT, cm->height);
  int64_t sse = 0;
  for (int p = 0; p < av2_num_planes(cm); ++p) {
    const int ss_x = p ? cm->seq_params.subsampling_x : 0;
    const int ss_y = p ? cm->seq_params.subsampling_y : 0;
    const int width = (cm->width + (1 << ss_x) - 1) >> ss_x;
    const int r0 = y0 >> ss_y;
    const int r1 = (y1 == cm->height)
                       ? (cm->height + (1 << ss_y) - 1) >> ss_y
                       : y1 >> ss_y;
    if (r1 > r0) {
      sse += tip_source_plane_sse(cm, source, p, r0, width, r1 - r0);
    }
  }
  return sse;
}

// Selects the bands to rank on, all of them if the frame has too few for the
// period, and measures them in the zero-offset build in the TIP frame buffer.
static void tip_rank_bands_init(const AV2_COMMON *cm,
                                const PictureBufferDesc *source,
                                int64_t rdmult, int period, TipRankBands *rb) {
  rb->rdmult = rdmult;
  rb->bit_depth = cm->seq_params.bit_depth;
  rb->mvs_rows = ROUND_POWER_OF_TWO(cm->mi_params.mi_rows, TMVP_SHIFT_BITS);
  rb->mvs_cols = ROUND_POWER_OF_TWO(cm->mi_params.mi_cols, TMVP_SHIFT_BITS);
  rb->num_bands =
      (cm->height + TIP_RANK_BAND_HEIGHT - 1) >> TIP_RANK_BAND_LOG2;
  if ((period >> 1) >= rb->num_bands) period = 1;
  rb->period = period;
  rb->num_ranked = (rb->num_bands - (period >> 1) + period - 1) / period;
  rb->sse0 = 0;
  for (int b = period >> 1; b < rb->num_bands; b += period) {
    rb->sse0 += tip_band_sse(cm, source, b << TIP_RANK_BAND_LOG2);
  }
  rb->band_y0 = NULL;
}

typedef struct {
  int64_t sse;
  int y0;
} TipBandKey;

static int tip_band_key_cmp(const void *a, const void *b) {
  const TipBandKey *const x = (const TipBandKey *)a;
  const TipBandKey *const y = (const TipBandKey *)b;
  if (x->sse != y->sse) return x->sse > y->sse ? -1 : 1;
  return x->y0 - y->y0;
}

// Sets the build order of the ranked bands: descending SSE of the zero-offset
// build, so that a losing candidate is stopped after fewer bands. The order does
// not change the result of the ranking.
static int tip_rank_bands_order(const AV2_COMMON *cm,
                                const PictureBufferDesc *source,
                                TipRankBands *rb) {
  TipBandKey *keys = NULL;
  SVT_MALLOC_NO_CHECK(keys, rb->num_ranked * sizeof(*keys));
  SVT_MALLOC_NO_CHECK(rb->band_y0, rb->num_ranked * sizeof(*rb->band_y0));
  if (keys == NULL || rb->band_y0 == NULL) {
    SVT_FREE(keys);
    SVT_FREE(rb->band_y0);
    return -1;
  }
  for (int i = 0; i < rb->num_ranked; ++i) {
    keys[i].y0 = ((rb->period >> 1) + i * rb->period) << TIP_RANK_BAND_LOG2;
    keys[i].sse = tip_band_sse(cm, source, keys[i].y0);
  }
  qsort(keys, rb->num_ranked, sizeof(*keys), tip_band_key_cmp);
  for (int i = 0; i < rb->num_ranked; ++i) rb->band_y0[i] = keys[i].y0;
  SVT_FREE(keys);
  return 0;
}

// RD cost of an offset candidate, with rate symbols of the global offset, from
// the SSE of its ranked bands scaled to the frame.
static int64_t tip_rank_cost(const TipRankBands *rb, int64_t sse, int rate) {
  const int64_t d = rb->num_ranked == rb->num_bands
                        ? sse
                        : sse * rb->num_bands / rb->num_ranked;
  return (int64_t)RDCOST_DBL_WITH_NATIVE_BD_DIST(rb->rdmult, rate << 5, d,
                                                 rb->bit_depth);
}

// Builds the TIP frame on the ranked bands, without border extension, and
// returns their SSE. Once the RD cost of the SSE so far reaches stop_cost, the
// candidate cannot win: the build ends there and *stopped is set.
static int64_t tip_rank_build(AV2_COMMON *cm, MACROBLOCKD *xd,
                              const PictureBufferDesc *source,
                              const TipRankBands *rb, int rate,
                              int64_t stop_cost, int *stopped) {
  const int unit_size = get_unit_bsize_for_tip_frame(
                            cm->features.tip_frame_mode, cm->tip_interp_filter,
                            cm->seq_params.enable_tip_refinemv) == BLOCK_16X16
                            ? 16
                            : 8;
  const int step = unit_size >> TMVP_MI_SZ_LOG2;
  int64_t sse = 0;
  *stopped = 0;
  for (int i = 0; i < rb->num_ranked; ++i) {
    const int y0 = rb->band_y0[i];
    const int row_end =
        AVMMIN(rb->mvs_rows, (y0 + TIP_RANK_BAND_HEIGHT) >> TMVP_MI_SZ_LOG2);
    for (int blk_row = y0 >> TMVP_MI_SZ_LOG2; blk_row < row_end;
         blk_row += step) {
      tip_build_frame_row(cm, xd, blk_row, 0, rb->mvs_rows, rb->mvs_cols,
                          rb->mvs_cols, unit_size,
                          MAX_BLOCK_SIZE_WITH_SAME_MV, 0);
    }
    sse += tip_band_sse(cm, source, y0);
    if (tip_rank_cost(rb, sse, rate) >= stop_cost) {
      *stopped = 1;
      break;
    }
  }
  return sse;
}

// The offset search, with every MULTITAP_SHARP candidate built and measured on
// the ranked bands only. Leaves the winner in cm->tip_global_motion.
static void tip_rank_offsets(AV2_COMMON *cm, MACROBLOCKD *xd,
                             const PictureBufferDesc *source,
                             const TipRankBands *rb) {
  static const int tip_search_dir[8][2] = {
    { -1, -1 }, { -1, 0 }, { -1, 1 }, { 0, -1 },
    { 0, 1 },   { 1, -1 }, { 1, 0 },  { 1, 1 },
  };
  cm->tip_interp_filter = MULTITAP_SHARP;
  int_mv best_mv;
  best_mv.as_int = 0;
  int64_t best_cost = tip_rank_cost(rb, rb->sse0, 1);
  int best_center[2] = { 0, 0 };
  for (int search_step = 8; search_step > 0; search_step >>= 1) {
    for (int idx = 0; idx < 8; ++idx) {
      int_mv ref_mv;
      ref_mv.as_mv.row = best_center[0] + tip_search_dir[idx][0] * search_step;
      ref_mv.as_mv.col = best_center[1] + tip_search_dir[idx][1] * search_step;
      if (abs(ref_mv.as_mv.row) > 15 || abs(ref_mv.as_mv.col) > 15) continue;
      cm->tip_global_motion.as_int = ref_mv.as_int;
      int stopped;
      const int64_t this_sse =
          tip_rank_build(cm, xd, source, rb, 13, best_cost, &stopped);
      if (stopped) continue;
      const int64_t this_cost = tip_rank_cost(rb, this_sse, 13);
      if (this_cost < best_cost) {
        best_mv = ref_mv;
        best_cost = this_cost;
      }
    }
    best_center[0] = best_mv.as_mv.row;
    best_center[1] = best_mv.as_mv.col;
  }
  cm->tip_global_motion = best_mv;
}

// Builds the TIP frame with the current global offset and filter on the whole
// frame and returns its SSE.
static int64_t tip_full_build_sse(AV2_COMMON *cm, MACROBLOCKD *xd,
                                  const PictureBufferDesc *source) {
  tip_setup_tip_frame_no_borders(cm, xd);
  return tip_source_sse(cm, source);
}

// Completes the search after tip_rank_offsets(). The offset is kept only if its
// MULTITAP_SHARP build beats the zero-offset build on the whole frame with the
// RD cost of the offset search. The interpolation filter is then chosen at that
// offset by the SSE of the whole frame. sse0: SSE of the zero-offset
// MULTITAP_SHARP build. Leaves the winner in cm->tip_global_motion and
// cm->tip_interp_filter, and returns its SSE.
static int64_t tip_rank_pick_filter(AV2_COMMON *cm, MACROBLOCKD *xd,
                                    const PictureBufferDesc *source,
                                    int64_t rdmult, int64_t sse0) {
  const int bit_depth = cm->seq_params.bit_depth;
  int64_t filter_sse[MULTITAP_SHARP + 1];
  if (cm->tip_global_motion.as_int != 0) {
    for (InterpFilter f = EIGHTTAP_REGULAR; f <= MULTITAP_SHARP; ++f) {
      cm->tip_interp_filter = f;
      filter_sse[f] = tip_full_build_sse(cm, xd, source);
    }
    if (RDCOST_DBL_WITH_NATIVE_BD_DIST(rdmult, 13 << 5,
                                       filter_sse[MULTITAP_SHARP], bit_depth) >=
        RDCOST_DBL_WITH_NATIVE_BD_DIST(rdmult, 1 << 5, sse0, bit_depth))
      cm->tip_global_motion.as_int = 0;
  }
  if (cm->tip_global_motion.as_int == 0) {
    for (InterpFilter f = EIGHTTAP_REGULAR; f < MULTITAP_SHARP; ++f) {
      cm->tip_interp_filter = f;
      filter_sse[f] = tip_full_build_sse(cm, xd, source);
    }
    filter_sse[MULTITAP_SHARP] = sse0;
  }
  InterpFilter best = EIGHTTAP_REGULAR;
  for (InterpFilter f = EIGHTTAP_SMOOTH; f <= MULTITAP_SHARP; ++f) {
    if (filter_sse[f] < filter_sse[best]) best = f;
  }
  cm->tip_interp_filter = best;
  return filter_sse[best];
}

bool allow_tip_direct_output(const AV2_COMMON *cm) {
  if (!frame_is_intra_only(cm) && cm->seq_params.enable_tip == 1 &&
      cm->features.tip_frame_mode && !cm->bru.enabled) {
    return true;
  }

  return false;
}

// Early termination of the TIP direct output search: bits of a TIP output frame
#define TIP_OUTPUT_MIN_BITS 40

PictureBufferDesc *svt_av2_tip_source_pic(const PictureControlSet *pcs) {
  return pcs->ppcs->av2_cm->seq_params.bit_depth == AVM_BITS_8 ? pcs->ppcs->enhanced_pic
                                                                : pcs->input_frame16bit;
}

int compute_tip_direct_output_mode_RD(AV2_COMMON *cm,
                                      const PictureBufferDesc *source_pic,
                                      TipDirectOutputRD *result,
                                      int64_t coded_rate, int64_t coded_sse,
                                      int early_term_margin,
                                      int rank_band_period,
                                      int zero_offset_only,
                                      int reuse_ref_build) {

  memset(result, 0, sizeof(*result));
  result->sse = result->rate = INT64_MAX;

  if (!allow_tip_direct_output(cm)) return 0;

  MACROBLOCKD *xd = NULL;
  SVT_CALLOC_NO_CHECK(xd, 1, sizeof(*xd));
  if (xd == NULL || tip_init_xd(cm, xd)) {
    SVT_FREE(xd);
    return -1;
  }

  const TIP_FRAME_MODE saved_mode = cm->features.tip_frame_mode;
  const int_mv saved_mv = cm->tip_global_motion;
  const InterpFilter saved_filter = cm->tip_interp_filter;
  {
    cm->features.tip_frame_mode = TIP_FRAME_AS_OUTPUT;

    // These two variables must be false when using TIP_FRAME_AS_OUTPUT.
    // So, we first backup the original values, then set them to false and
    // restore original values after the search.
    const int backup_coded_lossless = cm->features.coded_lossless;
    const int backup_all_lossless = cm->features.all_lossless;
    cm->features.coded_lossless = 0;
    cm->features.all_lossless = 0;

    // The TIP reference frame of the picture (zero offset, MULTITAP_SHARP) is still in the TIP frame buffer. As
    // output it differs only in the optical flow SAD threshold, so it stands for the zero-offset output build
    const int ref_in_buffer = reuse_ref_build &&
                              cm->seq_params.enable_tip_refinemv &&
                              saved_mode == TIP_FRAME_AS_REF &&
                              saved_mv.as_int == 0 &&
                              saved_filter == MULTITAP_SHARP;
    cm->tip_global_motion.as_int = 0;
    cm->tip_interp_filter = MULTITAP_SHARP;
    if (!ref_in_buffer) {
      tip_setup_tip_frame_no_borders(cm, xd);
    }

    const int64_t rdmult =
      av2_compute_rd_mult_tip_output(cm, cm->quant_params.base_qindex);


    if (cm->seq_params.enable_lf_sub_pu && cm->features.allow_lf_sub_pu) {
    //  const int u_ac_delta_q_backup = cm->quant_params.u_ac_delta_q;
    //  const int v_ac_delta_q_backup = cm->quant_params.v_ac_delta_q;
    //  const int base_qindex_backup = cm->quant_params.base_qindex;
    //  if (cm->seq_params.enable_tip_explicit_qp == 0) {
    //    const int avg_u_ac_delta_q =
    //        (cm->tip_ref.ref_frame_buffer[0]->u_ac_delta_q +
    //         cm->tip_ref.ref_frame_buffer[1]->u_ac_delta_q + 1) >>
    //        1;
    //    const int avg_v_ac_delta_q =
    //        (cm->tip_ref.ref_frame_buffer[0]->v_ac_delta_q +
    //         cm->tip_ref.ref_frame_buffer[1]->v_ac_delta_q + 1) >>
    //        1;
    //    const int avg_base_qindex =
    //        (cm->tip_ref.ref_frame_buffer[0]->base_qindex +
    //         cm->tip_ref.ref_frame_buffer[1]->base_qindex + 1) >>
    //        1;
    //    cm->cur_frame->u_ac_delta_q = cm->quant_params.u_ac_delta_q =
    //        avg_u_ac_delta_q;
    //    cm->cur_frame->v_ac_delta_q = cm->quant_params.v_ac_delta_q =
    //        avg_v_ac_delta_q;
    //    cm->cur_frame->base_qindex = cm->quant_params.base_qindex =
    //        avg_base_qindex;
    //  }
    //  search_tip_filter_level(cpi, cm);
    //  init_tip_lf_parameter(cm, 0, av2_num_planes(cm));
    //  loop_filter_tip_frame(cm, &td->mb.e_mbd, 0, av2_num_planes(cm));
    //  if (cm->seq_params.enable_tip_explicit_qp == 0) {
    //    cm->cur_frame->u_ac_delta_q = cm->quant_params.u_ac_delta_q =
    //        u_ac_delta_q_backup;
    //    cm->cur_frame->v_ac_delta_q = cm->quant_params.v_ac_delta_q =
    //        v_ac_delta_q_backup;
    //    cm->cur_frame->base_qindex = cm->quant_params.base_qindex =
    //        base_qindex_backup;
    //  }
    //  avm_extend_frame_borders(&cm->tip_ref.tip_frame->buf, av2_num_planes(cm),
    //                           0);
    }

      // Compute sse and rate.
    const int search_dir[8][2] = {
      { -1, -1 }, { -1, 0 }, { -1, 1 }, { 0, -1 },
      { 0, 1 },   { 1, -1 }, { 1, 0 },  { 1, 1 },
    };
    int64_t best_sse = tip_source_sse(cm, source_pic);
    if (early_term_margin >= 0) {
      const double coded_rdcost = RDCOST_DBL_WITH_NATIVE_BD_DIST(
          rdmult, coded_rate, coded_sse, cm->seq_params.bit_depth);
      const double tip_rdcost_bound = RDCOST_DBL_WITH_NATIVE_BD_DIST(
          rdmult, TIP_OUTPUT_MIN_BITS << 5,
          best_sse * 100 / (100 + early_term_margin),
          cm->seq_params.bit_depth);
      if (tip_rdcost_bound >= coded_rdcost) {
        cm->features.coded_lossless = backup_coded_lossless;
        cm->features.all_lossless = backup_all_lossless;
        cm->features.tip_frame_mode = saved_mode;
        cm->tip_global_motion = saved_mv;
        cm->tip_interp_filter = saved_filter;
        tip_free_xd_scratch(xd);
        SVT_FREE(xd);
        return 0;
      }
    }
    int_mv best_mv;
    best_mv.as_int = 0;
    InterpFilter best_interp_filter = MULTITAP_SHARP;
    TipRankBands rank_bands;
    if (zero_offset_only) {
      // Keep the zero offset and MULTITAP_SHARP of the build above
    } else if (rank_band_period > 0) {
      // Rank the global offsets on row bands, starting from the zero-offset
      // MULTITAP_SHARP build in the TIP frame buffer (avm tip_search.c).
      const int64_t frame_sse0 = best_sse;
      tip_rank_bands_init(cm, source_pic, rdmult, rank_band_period,
                          &rank_bands);
      if (tip_rank_bands_order(cm, source_pic, &rank_bands) == 0) {
        tip_rank_offsets(cm, xd, source_pic, &rank_bands);
        SVT_FREE(rank_bands.band_y0);
        best_sse =
            tip_rank_pick_filter(cm, xd, source_pic, rdmult, frame_sse0);
        best_mv = cm->tip_global_motion;
        best_interp_filter = cm->tip_interp_filter;
      } else {
        rank_band_period = 0;
      }
    }
    if (!zero_offset_only && rank_band_period <= 0) {
      int_mv ref_mv;
      ref_mv.as_int = 0;

      int sym_rate_cost = 1;
      best_sse = (int64_t)RDCOST_DBL_WITH_NATIVE_BD_DIST(
          rdmult, (sym_rate_cost << 5), best_sse, cm->seq_params.bit_depth);
      int best_center[2] = { 0, 0 };

      int search_step = 8;
      while (search_step > 0) {
        for (int idx = 0; idx < 8; ++idx) {
          ref_mv.as_mv.row = best_center[0] + search_dir[idx][0] * search_step;
          ref_mv.as_mv.col = best_center[1] + search_dir[idx][1] * search_step;

          if (abs(ref_mv.as_mv.row) > 15 || abs(ref_mv.as_mv.col) > 15) continue;

          cm->tip_global_motion.as_int = ref_mv.as_int;
          tip_build_frame(cm, xd, 0 /* copy_refined_mvs */);
          if (cm->seq_params.enable_lf_sub_pu && cm->features.allow_lf_sub_pu) {
            //loop_filter_tip_frame(cm, &td->mb.e_mbd, 0, av2_num_planes(cm));
          }

          int64_t this_sse = tip_source_sse(cm, source_pic);

          sym_rate_cost = 13;
          this_sse = (int64_t)RDCOST_DBL_WITH_NATIVE_BD_DIST(
              rdmult, (sym_rate_cost << 5), this_sse, cm->seq_params.bit_depth);
          if (this_sse < best_sse) {
            best_mv = ref_mv;
            best_sse = this_sse;
          }
        }
        best_center[0] = best_mv.as_mv.row;
        best_center[1] = best_mv.as_mv.col;
        search_step >>= 1;
      }

      cm->tip_global_motion = best_mv;

      best_sse = INT64_MAX;

      for (InterpFilter interp_filter = EIGHTTAP_REGULAR;
           interp_filter <= MULTITAP_SHARP; ++interp_filter) {
        cm->tip_interp_filter = interp_filter;
        tip_build_frame(cm, xd, 0 /* copy_refined_mvs */);
        if (cm->seq_params.enable_lf_sub_pu && cm->features.allow_lf_sub_pu) {
          //loop_filter_tip_frame(cm, &td->mb.e_mbd, 0, av2_num_planes(cm));
        }

        int64_t this_sse = tip_source_sse(cm, source_pic);

        if (this_sse < best_sse) {
          best_interp_filter = interp_filter;
          best_sse = this_sse;
        }
      }
    }
    result->sse = best_sse;
    result->global_motion = best_mv;
    result->interp_filter = best_interp_filter;

    // Restore.
    cm->features.coded_lossless = backup_coded_lossless;
    cm->features.all_lossless = backup_all_lossless;
    cm->features.tip_frame_mode = saved_mode;
  }

  cm->tip_global_motion = saved_mv;
  cm->tip_interp_filter = saved_filter;

  tip_free_xd_scratch(xd);
  SVT_FREE(xd);
  const int64_t tip_rate = get_tip_output_rate(
      cm, result->global_motion, result->interp_filter);
  if (tip_rate < 0) return -1;
  result->rate = tip_rate;
  result->valid = true;
  return 0;
}

void svt_av2_tip_prepare_output_state(AV2_COMMON *cm) {
    cm->features.tip_frame_mode = TIP_FRAME_AS_OUTPUT;
    if (!cm->seq_params.enable_tip_explicit_qp) {
      const RefCntBuffer *ref0 = cm->tip_ref.ref_frame_buffer[0];
      const RefCntBuffer *ref1 = cm->tip_ref.ref_frame_buffer[1];
      cm->quant_params.base_qindex = (ref0->base_qindex + ref1->base_qindex + 1) >> 1;
      cm->quant_params.u_ac_delta_q = (ref0->u_ac_delta_q + ref1->u_ac_delta_q + 1) >> 1;
      cm->quant_params.v_ac_delta_q = (ref0->v_ac_delta_q + ref1->v_ac_delta_q + 1) >> 1;
    }
    cm->cur_frame->base_qindex = cm->quant_params.base_qindex;
    cm->cur_frame->u_ac_delta_q = cm->quant_params.u_ac_delta_q;
    cm->cur_frame->v_ac_delta_q = cm->quant_params.v_ac_delta_q;

    // Derivation must run again with the inherited TIP QP (AVM finalize_tip_mode).
    int refs[2] = {0};
    choose_primary_secondary_ref_frame(cm, refs, 0);
    cm->features.signal_primary_ref_frame = 0;
    cm->features.primary_ref_frame = cm->features.derived_primary_ref_frame = refs[0];
    cm->features.derived_secondary_ref_frame = refs[1];

    cm->lf.apply_deblocking_filter[0] = cm->lf.apply_deblocking_filter[1] = 0;
    cm->cdef_info.cdef_frame_enable = 0;
    cm->gdf_info.gdf_mode = 0;
    for (int p = 0; p < av2_num_planes(cm); ++p) {
      cm->ccso_info.ccso_enable[p] = 0;
      // ccso_enable = 0 for TIP-output frames. So clear it here
      // or a later frame could pick this frame for CCSO reuse.
      cm->cur_frame->ccso_info.ccso_enable[p] = 0;
      cm->rst_info[p].frame_restoration_type = RESTORE_NONE;
      cm->rst_info[p].frame_filters_on = 0;
      cm->rst_info[p].temporal_pred_flag = 0;
      cm->cur_frame->rst_info[p].frame_filters_on = 0;
      cm->cur_frame->rst_info[p].temporal_pred_flag = 0;
    }
    for (int ref = 0; ref < INTER_REFS_PER_FRAME; ++ref) {
      cm->global_motion[ref] = default_warp_params;
      cm->cur_frame->global_motion[ref] = default_warp_params;
    }
  }

  static int64_t normal_source_sse(const PictureControlSet *pcs, const PictureBufferDesc *recon) {
    const AV2_COMMON *cm = pcs->ppcs->av2_cm;
    // The source of the bit depth of the encode: 8-bit encodes compare the 8-bit source with their 8-bit recon
    const PictureBufferDesc *source = svt_av2_tip_source_pic(pcs);
    int64_t sse = 0;
    for (int p = 0; p < av2_num_planes(cm); ++p) {
      const int ss_x = p ? cm->seq_params.subsampling_x : 0;
      const int ss_y = p ? cm->seq_params.subsampling_y : 0;
      const int width = (cm->width + (1 << ss_x) - 1) >> ss_x;
      const int height = (cm->height + (1 << ss_y) - 1) >> ss_y;
      if (cm->seq_params.bit_depth == AVM_BITS_8) {
        sse += tip_plane_sse_lbd(source->buffer[p], source->stride[p], recon->buffer[p], recon->stride[p], width,
                                 height);
        continue;
      }
      const uint16_t *src = (const uint16_t *)source->buffer[p];
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          const size_t pos = (size_t)y * recon->stride[p] + x;
          const int rec = ((const uint16_t *)recon->buffer[p])[pos];
          const int diff = src[(size_t)y * source->stride[p] + x] - rec;
          sse += (int64_t)diff * diff;
        }
      }
    }
    return sse;
  }

  // TIP-first state update after a normal encode (avm av2_tip_first_finalize); tip_output: TIP direct output won
  static void tip_first_update_normal(PictureControlSet *pcs, int64_t normal_rate, int64_t normal_sse,
                                      bool tip_output) {
    if (!pcs->scs->tip_ctrls.tip_first_max_run) return;
    TipFirstLayerState *st = &pcs->tip_first_state;
    st->normal_rate = normal_rate;
    st->normal_sse = normal_sse;
    st->normal_qindex = pcs->ppcs->av2_cm->quant_params.base_qindex;
    st->valid = true;
    st->last_tip = tip_output;
    st->run = 0;
    st->cur_tip = tip_output;
  }

  void svt_av2_tip_first_publish(PictureControlSet *pcs) {
    if (!pcs->scs->tip_ctrls.tip_first_max_run) return;
    EncodeContext *enc_ctx = pcs->scs->enc_ctx;
    const int layer = svt_av2_tip_first_layer(pcs->ppcs->temporal_layer_index);
    svt_block_on_mutex(enc_ctx->tip_first_mutex);
    // The pictures of a layer publish in decode order (the picture manager starts a picture after the previous one
    // of its layer published)
    assert(enc_ctx->tip_first.published_decode_order[layer] == pcs->ppcs->tip_first_prev_decode_order);
    enc_ctx->tip_first.layer[layer] = pcs->tip_first_state;
    enc_ctx->tip_first.published_decode_order[layer] = (int64_t)pcs->ppcs->decode_order;
    svt_release_mutex(enc_ctx->tip_first_mutex);
  }

  // Rebuilds the TIP reference frame used by the normal encode (zero offset, MULTITAP_SHARP) in the TIP frame buffer
  static int tip_build_ref_frame(AV2_COMMON *cm) {
    MACROBLOCKD *xd = NULL;
    SVT_CALLOC_NO_CHECK(xd, 1, sizeof(*xd));
    if (xd == NULL || tip_init_xd(cm, xd)) {
      SVT_FREE(xd);
      return -1;
    }
    cm->tip_global_motion.as_int = 0;
    cm->tip_interp_filter = MULTITAP_SHARP;
    tip_build_frame(cm, xd, 0 /* copy_refined_mvs */);
    tip_free_xd_scratch(xd);
    SVT_FREE(xd);
    return 0;
  }

  // TIP-first (avm av2_tip_first_try): when the previous frame of the same temporal layer was coded as TIP direct
  // output and the qindex matches the layer's last normal encode, search TIP direct output before the normal encode.
  // If its RD cost is tip_first_margin_pct % below that normal-encode RD cost, the picture skips the normal encode.
  // Called in MD config, after av2_enc_setup_tip_frame().
  void svt_av2_tip_first_decide(PictureControlSet *pcs) {
    AV2_COMMON *cm = pcs->ppcs->av2_cm;
    const TipCtrls *ctrls = &pcs->scs->tip_ctrls;
    EncodeContext *enc_ctx = pcs->scs->enc_ctx;
    TipFirstLayerState *st = &pcs->tip_first_state;
    pcs->tip_first_searched = false;
    pcs->tip_first_skip = false;
    pcs->tip_first_tg_done = 0;
    memset(st, 0, sizeof(*st));
    if (!ctrls->tip_first_max_run) return;
    // Intra-only frames leave an empty state, and the pictures after them start from one (tip_first_reset)
    if (frame_is_intra_only(cm)) return;
    const PictureParentControlSet *ppcs = pcs->ppcs;
    if (!ppcs->tip_first_reset && ppcs->tip_first_prev_decode_order >= 0) {
      // State left by the previous picture of the layer, published before the picture was started
      const int layer = svt_av2_tip_first_layer(ppcs->temporal_layer_index);
      svt_block_on_mutex(enc_ctx->tip_first_mutex);
      assert(enc_ctx->tip_first.published_decode_order[layer] == ppcs->tip_first_prev_decode_order);
      *st = enc_ctx->tip_first.layer[layer];
      svt_release_mutex(enc_ctx->tip_first_mutex);
    }
    st->cur_tip = false;
    // Lossless frames take TIP direct output only when it is exact, which is not checked here
    if (!allow_tip_direct_output(cm) || cm->quant_params.base_qindex == 0) return;
    const bool try_tip = st->last_tip && st->valid && st->run < ctrls->tip_first_max_run &&
        st->normal_qindex == cm->quant_params.base_qindex;
    const int64_t normal_rate = st->normal_rate;
    const int64_t normal_sse = st->normal_sse;
    const bool follow_parent = !st->valid && ctrls->tip_first_follow_parent && ppcs->tip_first_parent_tip;
    // if (!try_tip) return;
    if (!try_tip && !follow_parent) return;

    TipDirectOutputRD *tip = &pcs->tip_direct_output_rd;
    // Full search (no early termination): there is no coded frame yet to compare against
    const int zero_offset = follow_parent ? 0 : ctrls->tip_first_zero_offset;
    if (compute_tip_direct_output_mode_RD(
            cm, svt_av2_tip_source_pic(pcs), tip, 0, 0, -1, ctrls->output_rank_band_period,
            // ctrls->tip_first_zero_offset, ctrls->output_reuse_ref_build) == 0 &&
            zero_offset, ctrls->output_reuse_ref_build) == 0 &&
        tip->valid) {
      pcs->tip_first_searched = true;
      if (!st->valid) {
        pcs->tip_first_skip = true;
        return;
      }
      const int64_t rdmult = av2_compute_rd_mult_tip_output(cm, cm->quant_params.base_qindex);
      const double tip_cost = RDCOST_DBL_WITH_NATIVE_BD_DIST(rdmult, tip->rate, tip->sse, cm->seq_params.bit_depth);
      const double normal_cost = RDCOST_DBL_WITH_NATIVE_BD_DIST(
          rdmult, normal_rate, normal_sse, cm->seq_params.bit_depth);
      if (tip_cost * 100 <= (100 - ctrls->tip_first_margin_pct) * normal_cost) {
        pcs->tip_first_skip = true;
        return;
      }
    }
    // The normal encode follows; the search left its last candidate in the TIP frame buffer, so restore the TIP ref
    if (tip_build_ref_frame(cm)) {
      // Not fatal: the search result is still used for the final decision
      SVT_LOG("TIP-first: TIP reference rebuild failed.\n");
    }
  }

  // Normal encode vs TIP direct output, for a picture whose normal encode ran. Returns 1 when TIP direct output
  // wins, 0 when the normal encode is kept, -1 on error.
  static int tip_output_wins_over_normal(PictureControlSet *pcs) {
    AV2_COMMON *cm = pcs->ppcs->av2_cm;
    TipDirectOutputRD *tip = &pcs->tip_direct_output_rd;
    const int early_term_margin = pcs->scs->tip_ctrls.output_early_term_margin;
    if (early_term_margin < 0 && !tip->valid) return 0;
    if (!allow_tip_direct_output(cm)) return 0;

    // Measure the normal frame OBU only when we have a valid  TIP candidate.
    svt_aom_bitstream_reset(pcs->bitstream_ptr);
    if (svt_avm_write_frame_obu(pcs->bitstream_ptr, pcs, 0) != SVT_ErrorNone)
      return -1;
    const int64_t normal_rate =
        (int64_t)svt_aom_bitstream_get_bytes_count(pcs->bitstream_ptr) << 8;

    PictureBufferDesc *recon;
    svt_aom_get_recon_pic(pcs, &recon, cm->seq_params.bit_depth > AVM_BITS_8);
    const int64_t normal_sse = normal_source_sse(pcs, recon);
    const int64_t rdmult = av2_compute_rd_mult_tip_output(cm, cm->quant_params.base_qindex);
    // TIP-first: the search already ran before the normal encode
    if (early_term_margin >= 0 && !pcs->tip_first_searched) {
      // Pre-check on the TIP reference frame of the picture, still in the TIP frame buffer: when even its SSE lowered
      // by the margin cannot beat the coded frame, skip the search and its zero-offset output build
      const int pre_margin = pcs->scs->tip_ctrls.output_pre_check_margin;
      bool pre_skip = false;
      if (pre_margin >= 0) {
        const double coded_rdcost = RDCOST_DBL_WITH_NATIVE_BD_DIST(
          rdmult, normal_rate, normal_sse, cm->seq_params.bit_depth);
        const double tip_rdcost_bound = RDCOST_DBL_WITH_NATIVE_BD_DIST(
          rdmult, TIP_OUTPUT_MIN_BITS << 5,
          tip_source_sse(cm, svt_av2_tip_source_pic(pcs)) * (100 - pre_margin) / 100, cm->seq_params.bit_depth);
        pre_skip = tip_rdcost_bound >= coded_rdcost;
      }
      if (pre_skip) {
        memset(tip, 0, sizeof(*tip));
        tip->sse = tip->rate = INT64_MAX;
      } else if (compute_tip_direct_output_mode_RD(cm, svt_av2_tip_source_pic(pcs), tip, normal_rate, normal_sse,
                                                   early_term_margin,
                                                   pcs->scs->tip_ctrls.output_rank_band_period, 0,
                                                   pcs->scs->tip_ctrls.output_reuse_ref_build) != 0) {
        return -1;
      }
    }
    if (!tip->valid) {
      tip_first_update_normal(pcs, normal_rate, normal_sse, false);
      return 0;
    }
    const double normal_cost = RDCOST_DBL_WITH_NATIVE_BD_DIST(
      rdmult, normal_rate, normal_sse, cm->seq_params.bit_depth);
     double tip_cost = RDCOST_DBL_WITH_NATIVE_BD_DIST(
      rdmult, tip->rate, tip->sse, cm->seq_params.bit_depth);


    //tip_cost = (3*tip_cost) /4; //CHKN_TIP_TEMP

    if (!(tip_cost < normal_cost) || (cm->features.coded_lossless && tip->sse != 0)) {
      tip_first_update_normal(pcs, normal_rate, normal_sse, false);
      cm->tip_global_motion.as_int = 0;
      cm->tip_interp_filter = MULTITAP_SHARP;
      return 0;  //final TIP=OFF decision
    }
    tip_first_update_normal(pcs, normal_rate, normal_sse, true);
    return 1;
  }

  int svt_av2_finalize_tip_mode(PictureControlSet *pcs) {
    AV2_COMMON *cm = pcs->ppcs->av2_cm;
    TipDirectOutputRD *tip = &pcs->tip_direct_output_rd;
    if (pcs->tip_first_skip) {
      // TIP-first: coded as TIP direct output without a normal encode
      pcs->tip_first_state.last_tip = true;
      pcs->tip_first_state.run++;
      pcs->tip_first_state.cur_tip = true;
    } else {
      const int ret = tip_output_wins_over_normal(pcs);
      if (ret <= 0) return ret;
    }

    // The TIP output picture is only read as a reference, as the recon output or by the statistics: a picture that is
    // none of these is not built (the bitstream does not depend on it)
    const bool build_output = svt_aom_pic_is_ref(pcs->ppcs) || pcs->scs->static_config.recon_enabled ||
        pcs->scs->static_config.stat_report;
    // Allocate every scratch buffer before changing live state. Allocation
    // failure therefore leaves the normal reconstruction, CDF and TMVP intact.
    MACROBLOCKD *xd = NULL;
    if (build_output) {
      SVT_CALLOC_NO_CHECK(xd, 1, sizeof(*xd));
      if (xd == NULL || tip_init_xd(cm, xd)) {
        SVT_FREE(xd);
        pcs->tip_first_state.cur_tip = false;
        return -1;
      }
    }

    svt_av2_tip_prepare_output_state(cm);
    cm->tip_global_motion = tip->global_motion;
    cm->tip_interp_filter = tip->interp_filter;
    if (cm->features.primary_ref_frame == PRIMARY_REF_NONE ||
      cm->features.cross_frame_context == CROSS_FRAME_CONTEXT_DISABLED) {
      svt_av2_set_default_frame_contexts(cm);
    } else {
      const ReferenceObject *ref = pcs->ref_pic_ptr_array[cm->features.primary_ref_frame]->object_ptr;
      *cm->fc = ref->frame_context;
    }
    assert(cm->fc->initialized);

    if (build_output) {
      xd->global_motion = cm->global_motion;
      xd->cur_frame_force_integer_mv = cm->features.cur_frame_force_integer_mv;
      // Non-reference pictures have no persistent TMVP allocation in SVT.
      tip_build_frame(cm, xd, cm->cur_frame->mvs != NULL);
      tip_free_xd_scratch(xd);
      SVT_FREE(xd);


      PictureBufferDesc *recon16, *recon8;
      svt_aom_get_recon_pic(pcs, &recon16, true);
      svt_aom_get_recon_pic(pcs, &recon8, false);
      const YV12_BUFFER_CONFIG *src = &cm->tip_ref.tip_frame->buf;
      // Copy the entire coded picture, including samples outside the display
      // crop. These samples are generated by TIP and used by later reference
      // interpolation; leaving the discarded normal reconstruction there causes
      // encoder/decoder drift at non-block-aligned picture boundaries.
      for (int p = 0; p < av2_num_planes(cm); ++p) {
        const int width = src->widths[p != 0];
        const int height = src->heights[p != 0];
        for (int y = 0; y < height; ++y) {
          if (cm->seq_params.bit_depth == SVT_EIGHT_BIT) {
            // 8-bit encodes: the 8-bit TIP frame, widened into the 16-bit recon when the picture has one
            const uint8_t *row8 = src->buffers8[p] + (size_t)y * src->strides[p != 0];
            memcpy(recon8->buffer[p] + (size_t)y * recon8->stride[p], row8, width);
            if (recon16 && recon16->buffer[p]) {
              uint16_t *row16 = (uint16_t *)recon16->buffer[p] + (size_t)y * recon16->stride[p];
              for (int x = 0; x < width; ++x) row16[x] = row8[x];
            }
            continue;
          }
          const uint16_t *row = src->buffers[p] + (size_t)y * src->strides[p != 0];
          if (recon16 && recon16->buffer[p]) {
            memcpy((uint16_t *)recon16->buffer[p] + (size_t)y * recon16->stride[p], row, width * sizeof(*row));
          }
        }
      }
    }

    FrameHeader *hdr = &pcs->ppcs->frm_hdr;
    hdr->quantization_params.base_q_idx = cm->quant_params.base_qindex;
    hdr->quantization_params.delta_q_ac[1] = cm->quant_params.u_ac_delta_q;
    hdr->quantization_params.delta_q_ac[2] = cm->quant_params.v_ac_delta_q;
    pcs->ppcs->avg_qp = (cm->quant_params.base_qindex + 2) >> 2;
    pcs->intra_coded_area = 0;
    pcs->hp_coded_area = 0;
    pcs->far_coded_area = UINT64_MAX;
    pcs->skip_coded_area = (uint32_t)(pcs->ppcs->aligned_width * pcs->ppcs->aligned_height);
    //SVT_LOG("TIP OUTPUT poc=%llu tip_sse=%lld tip_rate=%lld tip_first=%d\n", (unsigned long long)pcs->picture_number,
    //    (long long)tip->sse, (long long)tip->rate, pcs->tip_first_skip);
    return 1;
  }

// clang-format on
