/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 3-Clause Clear License and
* the Alliance for Open Media Patent License 1.0. If the BSD 3-Clause Clear License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdlib.h>
#include <stdbool.h>

#include "definitions.h"
#include "utility.h"
#include "rd_cost.h"
#include "full_loop.h"
#include "pic_operators.h"
#include "md_process.h"
#include "transforms.h"
#include "motion_estimation.h"
#include "aom_dsp_rtcd.h"
#include "coding_loop.h"
#include "svt_log.h"
#include "common_utils.h"
#include "resize.h"
#include "tx_loop.h"
#include "mv.h"
#include "mcomp.h"
#include "av1me.h"
#include "limits.h"
#include "ac_bias.h"

#include "pack_unpack_c.h"
#include "enc_inter_prediction.h"
#include "enc_mode_config.h"
#include "entropy_coding.h"

#include "inter_prediction.h"
#include "enc_intra_prediction.h"
#include "recon_intra.h"
#include "mode_decision.h"
#include "adaptive_mv_pred.h"
#include "segmentation.h"
#include "avm_compat/av2/common/pred_common.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/common/reconinter.h"
#include "avm_compat/av2/common/bru.h"
#include "avm_compat/av2/encoder/encodemv.h"
#include "avm_compat/av2/encoder/partition_search.h"
#include "avm_compat/av2/encoder/tx_search.h"

void av2_find_mv_refs(const AV2_COMMON* cm, const MACROBLOCKD* xd, MB_MODE_INFO* mi, MV_REFERENCE_FRAME ref_frame,
                      uint8_t ref_mv_count[MODE_CTX_REF_FRAMES], CANDIDATE_MV ref_mv_stack[][MAX_REF_MV_STACK_SIZE],
                      uint16_t ref_mv_weight[][MAX_REF_MV_STACK_SIZE], int_mv mv_ref_list[][MAX_MV_REF_CANDIDATES],
                      int_mv* global_mvs, WARP_CANDIDATE warp_param_stack[][MAX_WARP_REF_CANDIDATES],
                      int max_num_of_warp_candidates, uint8_t valid_num_warp_candidates[INTER_REFS_PER_FRAME]);
void av2_find_mode_ctx(const AV2_COMMON* cm, const MACROBLOCKD* xd, int16_t* mode_context,
                       MV_REFERENCE_FRAME ref_frame);
MV_REFERENCE_FRAME svt2_get_ref_frame_type(uint8_t list, uint8_t ref_idx);

#define INIT_BIT_EST 6000
#define DIVIDE_AND_ROUND(x, y) (((x) + ((y) >> 1)) / (y))
uint64_t svt_spatial_full_distortion_ssim_kernel(uint8_t* input, uint32_t input_offset, uint32_t input_stride,
                                                 uint8_t* recon, int32_t recon_offset, uint32_t recon_stride,
                                                 uint32_t area_width, uint32_t area_height, bool hbd, double ac_bias);
void     aom_av1_set_ssim_rdmult(ModeDecisionContext* ctx, PictureControlSet* pcs, const int mi_row, const int mi_col);

static const PredictionFunc product_prediction_fun_table[2] = {svt_av2_intra_prediction,
                                                               svt_aom_inter_pu_prediction_av2};

// AV2 CfL/MHCCP/MRLS: commit this block's final recon (luma + chroma) from blk_ptr->recon_tmp into the
// REAL recon picture as we go, in decode order. CfL and MRLS both read their neighbor samples directly
// from the recon pic during MD (av2_cfl_stage_neighbor_luma / av2_mrl_stage_neighbor_luma), so no
// separate frame buffer is needed. This mirrors copy_recon (coding_loop.c) but runs at the MD commit
// point; the post-MD bypass copy_recon is skipped when cfl/mhccp/mrls is on so the pic is written
// exactly once. Skipped for fixed_partition: there MD writes the pic directly (mode_decision.c) and
// recon_tmp is not populated.
// recon_tmp and the selected recon pic are both at the encoder bit depth, so this is a plain copy;
// bytes_per_sample follows hbd_md.
static void copy_blk_recon_to_recon_pic(PictureControlSet* pcs, ModeDecisionContext* ctx, int org_x, int org_y,
                                        int bwidth, int bheight, int org_x_uv, int org_y_uv, int bwidth_uv,
                                        int bheight_uv, bool has_luma, bool has_chroma) {
    if (ctx->fixed_partition || !ctx->blk_ptr->recon_tmp) {
        return;
    }
    if (!(pcs->ppcs->av2_cm->seq_params.enable_cfl_intra || pcs->ppcs->av2_cm->seq_params.enable_mhccp ||
          pcs->ppcs->av2_cm->seq_params.enable_mrls || svt_av2_md_dlk_rd_recon(pcs, ctx))) {
        return;
    }
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(pcs, &recon_pic, ctx->hbd_md);
    const PictureBufferDesc* const rt  = ctx->blk_ptr->recon_tmp;
    const size_t                   bps = ctx->hbd_md ? sizeof(uint16_t) : sizeof(uint8_t);

    if (has_luma) {
        uint8_t* const yp = recon_pic->y_buffer + ((size_t)org_y * recon_pic->y_stride + (size_t)org_x) * bps;
        for (int r = 0; r < bheight; ++r) {
            svt_memcpy(yp + (size_t)r * recon_pic->y_stride * bps,
                       rt->y_buffer + (size_t)r * rt->y_stride * bps,
                       (size_t)bwidth * bps);
        }
    }
    if (has_chroma) {
        uint8_t* const up = recon_pic->u_buffer + ((size_t)org_y_uv * recon_pic->u_stride + (size_t)org_x_uv) * bps;
        uint8_t* const vp = recon_pic->v_buffer + ((size_t)org_y_uv * recon_pic->v_stride + (size_t)org_x_uv) * bps;
        for (int r = 0; r < bheight_uv; ++r) {
            svt_memcpy(up + (size_t)r * recon_pic->u_stride * bps,
                       rt->u_buffer + (size_t)r * rt->u_stride * bps,
                       (size_t)bwidth_uv * bps);
            svt_memcpy(vp + (size_t)r * recon_pic->v_stride * bps,
                       rt->v_buffer + (size_t)r * rt->v_stride * bps,
                       (size_t)bwidth_uv * bps);
        }
    }
}

/***************************************************
* Update Neighbor Arrays from blk_ptr  ->  ctx->na
***************************************************/
static void update_ctx_na_from_blk(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree) {
    const BLOCK_SIZE bsize           = pc_tree->bsize;
    const int        mi_row          = pc_tree->mi_row;
    const int        mi_col          = pc_tree->mi_col;
    const int        bwidth          = block_size_wide[bsize];
    const int        bheight         = block_size_high[bsize];
    const int        org_x           = mi_col << MI_SIZE_LOG2;
    const int        org_y           = mi_row << MI_SIZE_LOG2;
    const int        blk_origin_x_uv = (pc_tree->chroma_ref_info.mi_col_chroma_base << MI_SIZE_LOG2) >> 1;
    const int        blk_origin_y_uv = (pc_tree->chroma_ref_info.mi_row_chroma_base << MI_SIZE_LOG2) >> 1;
    const BLOCK_SIZE bsize_uv        = get_plane_block_size(pc_tree->chroma_ref_info.bsize_base, 1, 1);
    const int        bwidth_uv       = block_size_wide[bsize_uv];
    const int        bheight_uv      = block_size_high[bsize_uv];
    const bool       has_chroma      = pc_tree->chroma_ref_info.is_chroma_ref;
    const bool       has_luma        = pc_tree->tree_type != CHROMA_PART;

    PARTITION_CONTEXT above = partition_context_lookup[bsize].above;
    PARTITION_CONTEXT left  = partition_context_lookup[bsize].left;
    NeighborArrayUnit* part_na = has_luma ? ctx->leaf_partition_na : ctx->leaf_partition_na_chroma;
    // The chroma block of an extended-SDP intra region in inter frames is not a partition-tree node and has no partition
    // context of its own.
    if (has_luma || frame_is_intra_only(pcs->ppcs->av2_cm)) {
        svt_aom_neighbor_array_unit_mode_write_pu(
            part_na, (uint8_t*)&above, org_x, org_y, bwidth, bheight, NEIGHBOR_ARRAY_UNIT_TOP_MASK);
        svt_aom_neighbor_array_unit_mode_write_pu(
            part_na, (uint8_t*)&left, org_x, org_y, bwidth, bheight, NEIGHBOR_ARRAY_UNIT_LEFT_MASK);
    }
    if (ctx->rate_est_ctrls.update_skip_ctx_dc_sign_ctx && has_luma) {
        // The entropy context this block hands to its neighbors was captured per 4x4 unit during the
        // encode (BlkStruct::ent_ctx), so it is already TX-partition- and sub-TX-correct; copy it
        // straight into the arrays that tx_loop.c hands to get_txb_ctx() as pd->above/left_entropy_context.
        const EntropyCtxData* const ent_ctx = &ctx->blk_ptr->ent_ctx;
        svt_memcpy(
            svt_aom_na_top_ptr_pu(ctx->luma_dc_sign_level_coeff_na, org_x), ent_ctx->above[AVM_PLANE_Y], bwidth >> 2);
        svt_memcpy(
            svt_aom_na_left_ptr_pu(ctx->luma_dc_sign_level_coeff_na, org_y), ent_ctx->left[AVM_PLANE_Y], bheight >> 2);
    }
    if (ctx->rate_est_ctrls.update_skip_ctx_dc_sign_ctx) {
        const EntropyCtxData* const ent_ctx = &ctx->blk_ptr->ent_ctx;
        if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_memcpy(svt_aom_na_top_ptr_pu(ctx->cb_dc_sign_level_coeff_na, blk_origin_x_uv),
                       ent_ctx->above[AVM_PLANE_U],
                       bwidth_uv >> 2);
            svt_memcpy(svt_aom_na_left_ptr_pu(ctx->cb_dc_sign_level_coeff_na, blk_origin_y_uv),
                       ent_ctx->left[AVM_PLANE_U],
                       bheight_uv >> 2);
            svt_memcpy(svt_aom_na_top_ptr_pu(ctx->cr_dc_sign_level_coeff_na, blk_origin_x_uv),
                       ent_ctx->above[AVM_PLANE_V],
                       bwidth_uv >> 2);
            svt_memcpy(svt_aom_na_left_ptr_pu(ctx->cr_dc_sign_level_coeff_na, blk_origin_y_uv),
                       ent_ctx->left[AVM_PLANE_V],
                       bheight_uv >> 2);
        }
    }
    if (pcs->ppcs->frm_hdr.tx_mode == TX_MODE_SELECT && has_luma) {
        uint8_t      tx_size = blk_size_to_tx_size[bsize];
        TXFM_CONTEXT bw      = tx_size_wide[tx_size];
        TXFM_CONTEXT bh      = tx_size_high[tx_size];

        svt_aom_neighbor_array_unit_mode_write_pu(
            ctx->txfm_context_array, (uint8_t*)&bw, org_x, org_y, bwidth, bheight, NEIGHBOR_ARRAY_UNIT_TOP_MASK);

        svt_aom_neighbor_array_unit_mode_write_pu(
            ctx->txfm_context_array, (uint8_t*)&bh, org_x, org_y, bwidth, bheight, NEIGHBOR_ARRAY_UNIT_LEFT_MASK);
    }
    if (!ctx->skip_intra || ctx->inter_intra_comp_ctrls.enabled) {
        if (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec && !ctx->hbd_md) {
            // copy HBD
            if (has_luma) {
                svt_aom_update_recon_neighbor_array16bit(ctx->luma_recon_na_16bit,
                                                         ctx->blk_ptr->neigh_top_recon_16bit[0],
                                                         ctx->blk_ptr->neigh_left_recon_16bit[0],
                                                         org_x,
                                                         org_y,
                                                         bwidth,
                                                         bheight);
            }

            if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
                svt_aom_update_recon_neighbor_array16bit(ctx->cb_recon_na_16bit,
                                                         ctx->blk_ptr->neigh_top_recon_16bit[1],
                                                         ctx->blk_ptr->neigh_left_recon_16bit[1],
                                                         blk_origin_x_uv,
                                                         blk_origin_y_uv,
                                                         bwidth_uv,
                                                         bheight_uv);
                svt_aom_update_recon_neighbor_array16bit(ctx->cr_recon_na_16bit,
                                                         ctx->blk_ptr->neigh_top_recon_16bit[2],
                                                         ctx->blk_ptr->neigh_left_recon_16bit[2],
                                                         blk_origin_x_uv,
                                                         blk_origin_y_uv,
                                                         bwidth_uv,
                                                         bheight_uv);
            }

            // copy 8 bit
            if (has_luma) {
                svt_aom_update_recon_neighbor_array(ctx->recon_neigh_y,
                                                    ctx->blk_ptr->neigh_top_recon[0],
                                                    ctx->blk_ptr->neigh_left_recon[0],
                                                    org_x,
                                                    org_y,
                                                    bwidth,
                                                    bheight);
            }

            if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
                svt_aom_update_recon_neighbor_array(ctx->recon_neigh_cb,
                                                    ctx->blk_ptr->neigh_top_recon[1],
                                                    ctx->blk_ptr->neigh_left_recon[1],
                                                    blk_origin_x_uv,
                                                    blk_origin_y_uv,
                                                    bwidth_uv,
                                                    bheight_uv);
                svt_aom_update_recon_neighbor_array(ctx->recon_neigh_cr,
                                                    ctx->blk_ptr->neigh_top_recon[2],
                                                    ctx->blk_ptr->neigh_left_recon[2],
                                                    blk_origin_x_uv,
                                                    blk_origin_y_uv,
                                                    bwidth_uv,
                                                    bheight_uv);
            }
        } else if (!ctx->hbd_md) {
            if (has_luma) {
                svt_aom_update_recon_neighbor_array(ctx->recon_neigh_y,
                                                    ctx->blk_ptr->neigh_top_recon[0],
                                                    ctx->blk_ptr->neigh_left_recon[0],
                                                    org_x,
                                                    org_y,
                                                    bwidth,
                                                    bheight);
            }
            copy_blk_recon_to_recon_pic(pcs,
                                        ctx,
                                        org_x,
                                        org_y,
                                        bwidth,
                                        bheight,
                                        blk_origin_x_uv,
                                        blk_origin_y_uv,
                                        bwidth_uv,
                                        bheight_uv,
                                        has_luma,
                                        has_chroma);
            if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
                svt_aom_update_recon_neighbor_array(ctx->recon_neigh_cb,
                                                    ctx->blk_ptr->neigh_top_recon[1],
                                                    ctx->blk_ptr->neigh_left_recon[1],
                                                    blk_origin_x_uv,
                                                    blk_origin_y_uv,
                                                    bwidth_uv,
                                                    bheight_uv);
                svt_aom_update_recon_neighbor_array(ctx->recon_neigh_cr,
                                                    ctx->blk_ptr->neigh_top_recon[2],
                                                    ctx->blk_ptr->neigh_left_recon[2],
                                                    blk_origin_x_uv,
                                                    blk_origin_y_uv,
                                                    bwidth_uv,
                                                    bheight_uv);
            }
        } else {
            if (has_luma) {
                svt_aom_update_recon_neighbor_array16bit(ctx->luma_recon_na_16bit,
                                                         ctx->blk_ptr->neigh_top_recon_16bit[0],
                                                         ctx->blk_ptr->neigh_left_recon_16bit[0],
                                                         org_x,
                                                         org_y,
                                                         bwidth,
                                                         bheight);
            }
            copy_blk_recon_to_recon_pic(pcs,
                                        ctx,
                                        org_x,
                                        org_y,
                                        bwidth,
                                        bheight,
                                        blk_origin_x_uv,
                                        blk_origin_y_uv,
                                        bwidth_uv,
                                        bheight_uv,
                                        has_luma,
                                        has_chroma);
            if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
                svt_aom_update_recon_neighbor_array16bit(ctx->cb_recon_na_16bit,
                                                         ctx->blk_ptr->neigh_top_recon_16bit[1],
                                                         ctx->blk_ptr->neigh_left_recon_16bit[1],
                                                         blk_origin_x_uv,
                                                         blk_origin_y_uv,
                                                         bwidth_uv,
                                                         bheight_uv);
                svt_aom_update_recon_neighbor_array16bit(ctx->cr_recon_na_16bit,
                                                         ctx->blk_ptr->neigh_top_recon_16bit[2],
                                                         ctx->blk_ptr->neigh_left_recon_16bit[2],
                                                         blk_origin_x_uv,
                                                         blk_origin_y_uv,
                                                         bwidth_uv,
                                                         bheight_uv);
            }
        }
    }
}

/* input is bsize of the block to copy. mi_row/mi_col are the origin coordinates of the block to be copied. */
void svt_aom_copy_neighbour_arrays(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t src_idx, uint32_t dst_idx,
                                   PC_TREE* pc_tree) {
    const uint16_t tile_idx = ctx->tile_index;

    const BLOCK_SIZE bsize        = pc_tree->bsize;
    const int        mi_row       = pc_tree->mi_row;
    const int        mi_col       = pc_tree->mi_col;
    const int        bwidth       = block_size_wide[bsize];
    const int        bheight      = block_size_high[bsize];
    const int        blk_org_x    = mi_col << MI_SIZE_LOG2;
    const int        blk_org_y    = mi_row << MI_SIZE_LOG2;
    const int        blk_org_x_uv = (pc_tree->chroma_ref_info.mi_col_chroma_base << MI_SIZE_LOG2) >> 1;
    const int        blk_org_y_uv = (pc_tree->chroma_ref_info.mi_row_chroma_base << MI_SIZE_LOG2) >> 1;
    const BLOCK_SIZE bsize_uv     = get_plane_block_size(pc_tree->chroma_ref_info.bsize_base, 1, 1);
    const int        bwidth_uv    = block_size_wide[bsize_uv];
    const int        bheight_uv   = block_size_high[bsize_uv];
    const bool       has_chroma   = pc_tree->chroma_ref_info.is_chroma_ref;

    svt_aom_copy_neigh_arr_pu(pcs->mdleaf_partition_na[src_idx][tile_idx],
                              pcs->mdleaf_partition_na[dst_idx][tile_idx],
                              blk_org_x,
                              blk_org_y,
                              bwidth,
                              bheight,
                              NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
    // SDP: the chroma-tree partition context is only written when SDP splits the trees
    if (pcs->ppcs->av2_cm->seq_params.enable_sdp) {
        svt_aom_copy_neigh_arr_pu(pcs->mdleaf_partition_na_chroma[src_idx][tile_idx],
                                  pcs->mdleaf_partition_na_chroma[dst_idx][tile_idx],
                                  blk_org_x,
                                  blk_org_y,
                                  bwidth,
                                  bheight,
                                  NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
    }

    // if using 8bit MD and bypassing encdec, need to save 8bit and 10bit recon
    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec && !ctx->hbd_md) {
        // Copy 10bit arrays
        svt_aom_copy_neigh_arr(pcs->md_luma_recon_na_16bit[src_idx][tile_idx],
                               pcs->md_luma_recon_na_16bit[dst_idx][tile_idx],
                               blk_org_x,
                               blk_org_y,
                               bwidth,
                               bheight,
                               NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_aom_copy_neigh_arr(pcs->md_cb_recon_na_16bit[src_idx][tile_idx],
                                   pcs->md_cb_recon_na_16bit[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);

            svt_aom_copy_neigh_arr(pcs->md_cr_recon_na_16bit[src_idx][tile_idx],
                                   pcs->md_cr_recon_na_16bit[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        }

        // Copy 8bit arrays
        svt_aom_copy_neigh_arr(pcs->md_luma_recon_na[src_idx][tile_idx],
                               pcs->md_luma_recon_na[dst_idx][tile_idx],
                               blk_org_x,
                               blk_org_y,
                               bwidth,
                               bheight,
                               NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_aom_copy_neigh_arr(pcs->md_cb_recon_na[src_idx][tile_idx],
                                   pcs->md_cb_recon_na[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);

            svt_aom_copy_neigh_arr(pcs->md_cr_recon_na[src_idx][tile_idx],
                                   pcs->md_cr_recon_na[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        }
    } else if (!ctx->hbd_md) {
        svt_aom_copy_neigh_arr(pcs->md_luma_recon_na[src_idx][tile_idx],
                               pcs->md_luma_recon_na[dst_idx][tile_idx],
                               blk_org_x,
                               blk_org_y,
                               bwidth,
                               bheight,
                               NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_aom_copy_neigh_arr(pcs->md_cb_recon_na[src_idx][tile_idx],
                                   pcs->md_cb_recon_na[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);

            svt_aom_copy_neigh_arr(pcs->md_cr_recon_na[src_idx][tile_idx],
                                   pcs->md_cr_recon_na[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        }
    } else {
        svt_aom_copy_neigh_arr(pcs->md_luma_recon_na_16bit[src_idx][tile_idx],
                               pcs->md_luma_recon_na_16bit[dst_idx][tile_idx],
                               blk_org_x,
                               blk_org_y,
                               bwidth,
                               bheight,
                               NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_aom_copy_neigh_arr(pcs->md_cb_recon_na_16bit[src_idx][tile_idx],
                                   pcs->md_cb_recon_na_16bit[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);

            svt_aom_copy_neigh_arr(pcs->md_cr_recon_na_16bit[src_idx][tile_idx],
                                   pcs->md_cr_recon_na_16bit[dst_idx][tile_idx],
                                   blk_org_x_uv,
                                   blk_org_y_uv,
                                   bwidth_uv,
                                   bheight_uv,
                                   NEIGHBOR_ARRAY_UNIT_FULL_MASK);
        }
    }

    //svt_aom_neighbor_array_unit_reset(pcs->md_y_dcs_na[depth]);
    svt_aom_copy_neigh_arr_pu(pcs->md_y_dcs_na[src_idx][tile_idx],
                              pcs->md_y_dcs_na[dst_idx][tile_idx],
                              blk_org_x,
                              blk_org_y,
                              bwidth,
                              bheight,
                              NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);

    if (has_chroma && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
        svt_aom_copy_neigh_arr_pu(pcs->md_cb_dc_sign_level_coeff_na[src_idx][tile_idx],
                                  pcs->md_cb_dc_sign_level_coeff_na[dst_idx][tile_idx],
                                  blk_org_x_uv,
                                  blk_org_y_uv,
                                  bwidth_uv,
                                  bheight_uv,
                                  NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
        //svt_aom_neighbor_array_unit_reset(pcs->md_cr_dc_sign_level_coeff_na[depth]);

        svt_aom_copy_neigh_arr_pu(pcs->md_cr_dc_sign_level_coeff_na[src_idx][tile_idx],
                                  pcs->md_cr_dc_sign_level_coeff_na[dst_idx][tile_idx],
                                  blk_org_x_uv,
                                  blk_org_y_uv,
                                  bwidth_uv,
                                  bheight_uv,
                                  NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
    }

    //svt_aom_neighbor_array_unit_reset(pcs->md_txfm_context_array[depth]);
    svt_aom_copy_neigh_arr_pu(pcs->md_txfm_context_array[src_idx][tile_idx],
                              pcs->md_txfm_context_array[dst_idx][tile_idx],
                              blk_org_x,
                              blk_org_y,
                              bwidth,
                              bheight,
                              NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
}

// Update the neighbour arrays with the data from the passed block. Assumes the block is valid
// and the data is accurate (i.e. the block was tested in MD as PARTITION_NONE).
static void md_update_all_neighbour_arrays(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree) {
    assert(pc_tree->tested_blk);
    ctx->blk_ptr    = pc_tree->blk_data;
    MACROBLOCKD* xd = &ctx->av2x->e_mbd;

    update_ctx_na_from_blk(pcs, ctx, pc_tree);
    svt_aom_update_mi_map(pcs, ctx, pc_tree);
    av2_mark_block_as_coded(xd, pc_tree->bsize, pcs->ppcs->av2_cm->sb_size);
}

// Recursively re-commit the neighbour arrays / mi_grid for every PARTITION_NONE leaf under the
// FINAL, already-chosen partition of pc_tree (pc_tree->partition). This is necessary because
// svt_av2_pick_partition tests multiple candidate shapes (NONE/HORZ/VERT) at a node, and testing a
// LATER shape's subblocks (each of which commits its own data via md_update_all_neighbour_arrays
// as soon as its own recursive svt_av2_pick_partition call resolves to PARTITION_NONE) can overwrite
// the shared neighbour-array/mi_grid state that an EARLIER, ultimately-winning shape's subblocks
// had already committed. Once the winning partition is known, the shared state for its entire
// subtree must be re-established, since it may have been clobbered by a losing shape tested after it.
static void md_update_all_neighbour_arrays_recursive(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                                     PC_TREE* pc_tree) {
    if (!pc_tree) {
        return;
    }
    // Extended SDP :
    if (pc_tree->intra_region) {
        md_update_all_neighbour_arrays_recursive(pcs, ctx, pc_tree->region_luma);
        svt_av2_sdp_copy_luma_mi_per_4x4(pcs->ppcs->av2_cm,
                                         pc_tree->mi_row,
                                         pc_tree->mi_col,
                                         mi_size_high[pc_tree->bsize],
                                         mi_size_wide[pc_tree->bsize]);
        md_update_all_neighbour_arrays(pcs, ctx, pc_tree->region_chroma);
        // the commits set xd->tree_type to the luma / chroma tree; later coded-map resets of the enclosing nodes
        // (av2_mark_block_as_not_coded()) must clear both trees
        ctx->av2x->e_mbd.tree_type = pc_tree->tree_type;
        return;
    }
    if (pc_tree->partition == PARTITION_NONE) {
        md_update_all_neighbour_arrays(pcs, ctx, pc_tree);
        return;
    }
    const int sub_blocks = svt_aom_num_av2_partition_subblocks(pc_tree->partition);
    for (int i = 0; i < sub_blocks; ++i) {
        md_update_all_neighbour_arrays_recursive(pcs, ctx, pc_tree->split[pc_tree->partition][i]);
    }
}

/*******************************************
 * Coding Loop - Fast Loop Initialization
 *******************************************/
static void product_coding_loop_init_fast_loop(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    // Generate Split, Skip and intra mode contexts for the rate estimation
    svt_aom_coding_loop_context_generation(pcs, ctx);

    return;
}

uint32_t hadamard_path(ModeDecisionCandidateBuffer* cand_bf, ModeDecisionContext* ctx, PictureBufferDesc* input_pic,
                       BlockLocation* loc) {
    PictureBufferDesc* pred = cand_bf->pred;

    const uint32_t input_origin_index = loc->input_origin_index;

    BLOCK_SIZE bsize = ctx->blk_geom->bsize;
    uint32_t  input_idx, pred_idx, res_idx;

    int16_t* res_ptr   = (int16_t*)cand_bf->residual->y_buffer;
    int32_t* coeff_ptr = (int32_t*)ctx->tx_coeffs->y_buffer;

    uint32_t satd_cost = 0;

    const TxSize tx_size = AOMMIN(TX_32X32, max_txsize_lookup[bsize]);

    const int stepr = svt_tx_size_high_unit[tx_size];
    const int stepc = svt_tx_size_wide_unit[tx_size];
    const int txbw  = SV1_tx_size_wide[tx_size];
    const int txbh  = SV1_tx_size_high[tx_size];

    const int max_blocks_wide = block_size_wide[bsize] >> MI_SIZE_LOG2;
    const int max_blocks_high = block_size_high[bsize] >> MI_SIZE_LOG2;

    int row, col;

    for (row = 0; row < max_blocks_high; row += stepr) {
        for (col = 0; col < max_blocks_wide; col += stepc) {
            input_idx = ((row * input_pic->y_stride) + col) << 2;
            pred_idx  = ((row * pred->y_stride) + col) << 2;
            res_idx   = 0;

            svt_aom_residual_kernel(input_pic->y_buffer,
                                    input_idx + input_origin_index,
                                    input_pic->y_stride,
                                    pred->y_buffer,
                                    pred_idx,
                                    pred->y_stride,
                                    (int16_t*)res_ptr,
                                    res_idx,
                                    cand_bf->residual->y_stride,
                                    ctx->hbd_md,
                                    txbw,
                                    txbh);

            switch (tx_size) {
            case SV1_TX_4X4:
                svt_aom_hadamard_4x4(res_ptr, cand_bf->residual->y_stride, &(coeff_ptr[0]));
                break;

            case SV1_TX_8X8:
                svt_aom_hadamard_8x8(res_ptr, cand_bf->residual->y_stride, &(coeff_ptr[0]));
                break;

            case SV1_TX_16X16:
                svt_aom_hadamard_16x16(res_ptr, cand_bf->residual->y_stride, &(coeff_ptr[0]));
                break;

            case SV1_TX_32X32:
                svt_aom_hadamard_32x32(res_ptr, cand_bf->residual->y_stride, &(coeff_ptr[0]));
                break;

            default:
                assert(0);
            }
            satd_cost += svt_aom_satd(&(coeff_ptr[0]), SV1_tx_size_2d[tx_size]);
        }
    }
    return (satd_cost);
}

void fast_loop_core(ModeDecisionCandidateBuffer* cand_bf, PictureControlSet* pcs, ModeDecisionContext* ctx,
                    PictureBufferDesc* input_pic, BlockLocation* loc) {
    const uint32_t input_origin_index = loc->input_origin_index;
    uint64_t       luma_fast_dist;
    // AV2 lambda is already bit-depth adjusted, so use the active MD lambda directly.
    uint32_t               full_lambda = ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD];
    ModeDecisionCandidate* cand        = cand_bf->cand;
    PictureBufferDesc*     pred        = cand_bf->pred;
    // Prediction
    ctx->uv_intra_comp_only = false;
    product_prediction_fun_table[is_inter_mode(cand->mbmi.mode) || cand->block_mi.use_intrabc](
        ctx->hbd_md, ctx, pcs, cand_bf);
    // 8-bit encodes predict the luma at 8 bits, only into cand_bf->pred: pred_buf16 holds it in 10-bit encodes only
    cand_bf->valid_luma_pred = ctx->hbd_md != 0;

    //if (ctx->mds0_use_hadamard_blk) {
    //    uint32_t satd           = hadamard_path(cand_bf, ctx, input_pic, loc);
    //    cand_bf->luma_fast_dist = satd;
    //    //CHKN_10B_TODO: Verify that the SATD calculation is correctly normalized for 8/10-bit input.
    //    luma_fast_dist = cand_bf->luma_fast_dist << 4;
    //} else
    {
        // Distortion
        if (!ctx->hbd_md) {
            const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[ctx->blk_geom->bsize];
            unsigned int            sse;
            uint8_t*                pred_y = pred->y_buffer;
            uint8_t*                src_y  = input_pic->y_buffer + input_origin_index;
            cand_bf->luma_fast_dist        = fn_ptr->vf(pred_y, pred->y_stride, src_y, input_pic->y_stride, &sse);
        } else {
            const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[ctx->blk_geom->bsize];
            unsigned int            sse;
            uint16_t*               pred_y = ((uint16_t*)pred->y_buffer);
            uint16_t*               src_y  = ((uint16_t*)input_pic->y_buffer) + input_origin_index;
            // vf_hbd_10  scales the bit depth internally.
            cand_bf->luma_fast_dist = fn_ptr->vf_hbd_10(
                CONVERT_TO_BYTEPTR(pred_y), pred->y_stride, CONVERT_TO_BYTEPTR(src_y), input_pic->y_stride, &sse);
        }
        // Shift variance by 4 because we use full lambda in the cost (since variance is proportional to sse)
        // and full lambda is set with the expectation the variance is a squared metric shifted by 4 (the same
        // shift is applied to sse in the full loop)
        luma_fast_dist = cand_bf->luma_fast_dist << 4;
    }
    // Extended SDP: the best luma prediction of the intra and of the inter candidates
    if (is_inter_mode(cand->mbmi.mode)) {
        ctx->mds0_best_inter_dist = MIN(ctx->mds0_best_inter_dist, cand_bf->luma_fast_dist);
    } else if (!cand->block_mi.use_intrabc) {
        ctx->mds0_best_intra_dist = MIN(ctx->mds0_best_intra_dist, cand_bf->luma_fast_dist);
    }
    if (ctx->mds0_ctrls.pruning_method_th) {
        if (ctx->mds0_ctrls.pruning_method_th != (uint8_t)~0 &&
            (MIN(ctx->md_me_dist, ctx->md_pme_dist) / (ctx->blk_geom->bwidth * ctx->blk_geom->bheight)) >
                ctx->mds0_ctrls.pruning_method_th) {
            if (ctx->mds0_ctrls.per_class_dist_to_cost_th[cand_bf->cand->cand_class] != (uint16_t)~0 &&
                ctx->mds0_best_cost_per_class[cand_bf->cand->cand_class] != (uint64_t)~0) {
                const uint64_t distortion_cost = RDCOST(full_lambda, 0, luma_fast_dist);
                if ((100 *
                     (int64_t)((int64_t)distortion_cost -
                               (int64_t)ctx->mds0_best_cost_per_class[cand_bf->cand->cand_class])) >
                    ((int64_t)ctx->mds0_best_cost_per_class[cand_bf->cand->cand_class] *
                     ctx->mds0_ctrls.per_class_dist_to_cost_th[cand_bf->cand->cand_class])) {
                    *(cand_bf->fast_cost) = MAX_MODE_COST;
                    return;
                }
            }
        } else {
            if (ctx->mds0_ctrls.dist_to_cost_th != (uint16_t)~0 && ctx->mds0_best_cost != (uint64_t)~0) {
                const uint64_t distortion_cost = RDCOST(full_lambda, 0, luma_fast_dist);
                if ((100 * (int64_t)((int64_t)distortion_cost - (int64_t)ctx->mds0_best_cost)) >
                    ((int64_t)ctx->mds0_best_cost * ctx->mds0_ctrls.dist_to_cost_th)) {
                    *(cand_bf->fast_cost) = MAX_MODE_COST;
                    return;
                }
            }
        }
    }
    // Fast Cost
    if (ctx->shut_fast_rate) {
        *(cand_bf->fast_cost)     = luma_fast_dist;
        cand_bf->fast_luma_rate   = 0;
        cand_bf->fast_chroma_rate = 0;
    } else {
        svt_av2_fast_rate(pcs, ctx, cand_bf);
        uint64_t fast_rate    = cand_bf->fast_luma_rate + cand_bf->fast_chroma_rate;
        *(cand_bf->fast_cost) = RDCOST(full_lambda, fast_rate, luma_fast_dist);
    }

    // Init full cost in case we bypass stage1/stage2
    *(cand_bf->full_cost) = *(cand_bf->fast_cost);
}

/* Set the max number of NICs for each MD stage, based on the picture type and scaling settings.

   pic_type = I_SLICE ? 0 : REF ? 1 : 2;
*/
void svt_aom_set_nics(SequenceControlSet* scs, NicScalingCtrls* scaling_ctrls, uint32_t mds1_count[CAND_CLASS_TOTAL],
                      uint32_t mds2_count[CAND_CLASS_TOTAL], uint32_t mds3_count[CAND_CLASS_TOTAL], uint8_t pic_type,
                      uint32_t qp) {
    for (CandClass cidx = CAND_CLASS_0; cidx < CAND_CLASS_TOTAL; cidx++) {
        mds1_count[cidx] = MD_STAGE_NICS[pic_type][cidx];
        mds2_count[cidx] = MD_STAGE_NICS[pic_type][cidx] >> 1;
        mds3_count[cidx] = MD_STAGE_NICS[pic_type][cidx] >> 2;
    }

    // minimum nics allowed
    uint8_t min_mds1_nics = (pic_type < 2 && scaling_ctrls->stage1_scaling_num) ? 2 : 1;
    uint8_t min_mds2_nics = (pic_type < 2 && scaling_ctrls->stage2_scaling_num) ? 2 : 1;
    uint8_t min_mds3_nics = (pic_type < 2 && scaling_ctrls->stage3_scaling_num) ? 2 : 1;

    // Set the scaling numerators
    uint32_t stage1_num = scaling_ctrls->stage1_scaling_num;
    uint32_t stage2_num = scaling_ctrls->stage2_scaling_num;
    uint32_t stage3_num = scaling_ctrls->stage3_scaling_num;
    // The scaling denominator is 16 for all stages
    uint32_t scale_denum = MD_STAGE_NICS_SCAL_DENUM;
    // no NIC setting should be done beyond this point
    for (CandClass cidx = 0; cidx < CAND_CLASS_TOTAL; ++cidx) {
        mds1_count[cidx] = MAX(min_mds1_nics, DIVIDE_AND_ROUND(mds1_count[cidx] * stage1_num, scale_denum));
        mds2_count[cidx] = MAX(min_mds2_nics, DIVIDE_AND_ROUND(mds2_count[cidx] * stage2_num, scale_denum));
        mds3_count[cidx] = MAX(min_mds3_nics, DIVIDE_AND_ROUND(mds3_count[cidx] * stage3_num, scale_denum));
    }
    uint32_t q_weight, q_weight_denom;
    svt_aom_get_qp_based_th_scaling_factors(scs->qp_based_th_scaling_ctrls.nic_max_qp_based_th_scaling,
                                            &q_weight,
                                            &q_weight_denom,
                                            qp,
                                            scs->static_config.encoder_bit_depth);
    for (CandClass cidx = 0; cidx < CAND_CLASS_TOTAL; ++cidx) {
        mds1_count[cidx] = MAX(min_mds1_nics, DIVIDE_AND_ROUND(mds1_count[cidx] * q_weight, q_weight_denom));
        mds2_count[cidx] = MAX(min_mds2_nics, DIVIDE_AND_ROUND(mds2_count[cidx] * q_weight, q_weight_denom));
        mds3_count[cidx] = MAX(min_mds3_nics, DIVIDE_AND_ROUND(mds3_count[cidx] * q_weight, q_weight_denom));
    }
}

void set_md_stage_counts(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    // Step 1: Set the number of NICs for each stage
    // no NIC setting should be done beyond this point
    // Set md_stage count
    uint8_t pic_type = pcs->slice_type == I_SLICE ? 0 : !pcs->ppcs->is_highest_layer ? 1 : 2;
    svt_aom_set_nics(pcs->scs,
                     &ctx->nic_ctrls.scaling_ctrls,
                     ctx->md_stage_1_count,
                     ctx->md_stage_2_count,
                     ctx->md_stage_3_count,
                     pic_type,
                     pcs->ppcs->scs->static_config.qp);

    // Step 2: derive bypass_stage1 flags
    ctx->bypass_md_stage_1 = (ctx->nic_ctrls.md_staging_mode == MD_STAGING_MODE_1 ||
                              ctx->nic_ctrls.md_staging_mode == MD_STAGING_MODE_2)
        ? false
        : true;
    ctx->bypass_md_stage_2 = (ctx->nic_ctrls.md_staging_mode == MD_STAGING_MODE_2) ? false : true;
}

static void sort_fast_cost_based_candidates(
    ModeDecisionContext* ctx, uint32_t input_buffer_start_idx,
    uint32_t  input_buffer_count, //how many cand buffers to sort. one of the buffer can have max cost.
    uint32_t* cand_buff_indices) {
    ModeDecisionCandidateBuffer** buffer_ptr_array     = ctx->cand_bf_ptr_array;
    uint32_t                      input_buffer_end_idx = input_buffer_start_idx + input_buffer_count - 1;
    uint32_t                      buffer_index, i, j;
    uint32_t                      k = 0;
    for (buffer_index = input_buffer_start_idx; buffer_index <= input_buffer_end_idx; buffer_index++, k++) {
        cand_buff_indices[k] = buffer_index;
    }
    for (i = 0; i < input_buffer_count - 1; ++i) {
        for (j = i + 1; j < input_buffer_count; ++j) {
            if (*(buffer_ptr_array[cand_buff_indices[j]]->fast_cost) <
                *(buffer_ptr_array[cand_buff_indices[i]]->fast_cost)) {
                buffer_index         = cand_buff_indices[i];
                cand_buff_indices[i] = (uint32_t)cand_buff_indices[j];
                cand_buff_indices[j] = (uint32_t)buffer_index;
            }
        }
    }
}

void sort_full_cost_based_candidates(ModeDecisionContext* ctx, uint32_t num_of_cand_to_sort,
                                     uint32_t* cand_buff_indices) {
    uint32_t                      i, j, index;
    ModeDecisionCandidateBuffer** buffer_ptr_array = ctx->cand_bf_ptr_array;
    for (i = 0; i < num_of_cand_to_sort - 1; ++i) {
        for (j = i + 1; j < num_of_cand_to_sort; ++j) {
            if (*(buffer_ptr_array[cand_buff_indices[j]]->full_cost) <
                *(buffer_ptr_array[cand_buff_indices[i]]->full_cost)) {
                index                = cand_buff_indices[i];
                cand_buff_indices[i] = (uint32_t)cand_buff_indices[j];
                cand_buff_indices[j] = (uint32_t)index;
            }
        }
    }
}

static void construct_best_sorted_arrays_md_stage_3(
    ModeDecisionContext* ctx,
    uint32_t*            best_candidate_index_array) { //best = union from all classes

    uint32_t best_candi = 0;
    for (CandClass class_i = CAND_CLASS_0; class_i < CAND_CLASS_TOTAL; class_i++) {
        for (uint32_t candi = 0; candi < ctx->md_stage_3_count[class_i]; candi++) {
            best_candidate_index_array[best_candi++] = ctx->cand_buff_indices[class_i][candi];
        }
    }

    assert(best_candi == ctx->md_stage_3_total_count);
}

/* Determine if independent chroma search should be performed. Function is called when the
independent chroma search is set to be performed before the last MD stage.

The chroma search may be skipped if there are no intra candidates, or based on speed features.*/
static bool perform_ind_uv_search_last_mds(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer** buffer_ptr_array,
                                           uint32_t* best_cand_idx_array) {
    const uint32_t mds3_cand_count  = ctx->md_stage_3_total_count;
    uint16_t       mds3_intra_count = 0;
    uint64_t       best_intra_cost  = MAX_MODE_COST;
    uint64_t       best_inter_cost  = MAX_MODE_COST;
    for (uint32_t i = 0; i < mds3_cand_count; ++i) {
        uint32_t   id       = best_cand_idx_array[i];
        const bool is_inter = (is_inter_mode(buffer_ptr_array[id]->cand->mbmi.mode) ||
                               buffer_ptr_array[id]->cand->block_mi.use_intrabc);
        // If independent chroma search is to be skipped when there is only UV_DC_PRED modes, don't count UV_DC_PRED
        mds3_intra_count += !is_inter &&
                (!ctx->uv_ctrls.skip_ind_uv_if_only_dc || buffer_ptr_array[id]->cand->block_mi.uv_mode != UV_DC_PRED)
            ? 1
            : 0;
        if (is_inter) {
            if (*buffer_ptr_array[id]->full_cost < best_inter_cost) {
                best_inter_cost = *buffer_ptr_array[id]->full_cost;
            }
        } else {
            if (*buffer_ptr_array[id]->full_cost < best_intra_cost) {
                best_intra_cost = *buffer_ptr_array[id]->full_cost;
            }
        }
    }

    // Update md_stage_3_total_intra_count based based on inter/intra cost deviation
    if (ctx->uv_ctrls.inter_vs_intra_cost_th &&
        (best_inter_cost * ctx->uv_ctrls.inter_vs_intra_cost_th) < (best_intra_cost * 100)) {
        mds3_intra_count = 0;
    }

    return (mds3_intra_count > 0);
}

// Returns true if cost deviates from best_cost by more than th percent.
// cost == MAX_CU_COST means the corresponding candidate was never evaluated, so there is no info
// to justify evaluating the dependent candidate and the TH is considered exceeded.
static bool cost_dev_exceeds_th(uint64_t cost, uint64_t best_cost, int16_t th) {
    if (cost == MAX_CU_COST) {
        return true;
    }
    // Covers best_cost == MAX_CU_COST (i.e. nothing evaluated yet), where no pruning is possible
    if (cost <= best_cost) {
        return false;
    }
    assert(best_cost);
    return ((cost - best_cost) * 100) > ((uint64_t)th * best_cost);
}

// returns true if the candidate should be processed during the current MDS0 iteration, false otherwise.
// Function will only be applicate to classes which use multiple iterations.
// Iteration layout (see md_stage_0): regular (itr 0) then angular (itr 1).
static bool process_cand_itr(ModeDecisionContext* ctx, const ModeDecisionCandidate* cand, uint8_t itr) {
    const PREDICTION_MODE mode        = cand->mbmi.mode;
    const int             angle_delta = cand->mbmi.angle_delta[PLANE_TYPE_Y];
    assert(mode < INTRA_MODES);
    assert(abs(angle_delta) <= MAX_ANGLE_DELTA);

    // Check whether the candidate belongs to the group evaluated by the current iteration.
    if ((itr == 0) != (angle_delta == 0)) {
        return false;
    }

    // Angular iteration: use the regular info to reduce the angular processing.
    // Eval the child-angular if the parent-angular is the best out of the regular modes (i.e. the
    // regular iteration eval)
    if (itr == 1) {
        const int8_t th = abs(angle_delta) == 1 ? ctx->intra_ctrls.skip_angular_delta1_th
            : abs(angle_delta) == 2             ? ctx->intra_ctrls.skip_angular_delta2_th
                                                : ctx->intra_ctrls.skip_angular_delta3_th;
        if (th != -1 &&
            cost_dev_exceeds_th(
                ctx->mds0_reg_intra_cost[mode][0 + MAX_ANGLE_DELTA], ctx->mds0_best_reg_intra_cost, th)) {
            return false;
        }
    }

    return true;
}

// returns true if the MRLS (CLASS_5) candidate should be processed at MDS0 (see the MrlCtrls fields used)
static bool mrl_cand_allowed(const ModeDecisionContext* ctx, const ModeDecisionCandidate* cand) {
    if (ctx->mrls_ctrls.parent_survived &&
        ctx->mds0_reg_intra_cost[cand->mbmi.mode][cand->mbmi.angle_delta[PLANE_TYPE_Y] + MAX_ANGLE_DELTA] >
            ctx->mds0_reg_intra_cutoff) {
        return false;
    }
    if (ctx->mrls_ctrls.first_list_modes && cand->mbmi.y_mode_idx < FIRST_MODE_COUNT) {
        return true;
    }
    if (ctx->mrls_ctrls.mode_survived && !ctx->mrl0_mode_survived[cand->mbmi.mode]) {
        return false;
    }
    return ctx->mrls_ctrls.mds0_prune_th == -1 ||
        !cost_dev_exceeds_th(
               ctx->mds0_reg_intra_cost[cand->mbmi.mode][cand->mbmi.angle_delta[PLANE_TYPE_Y] + MAX_ANGLE_DELTA],
               ctx->mds0_best_reg_intra_cost,
               ctx->mrls_ctrls.mds0_prune_th);
}

// Inject the MRLS candidates of the CLASS_0 modes not injected with them that pass the MDS0 prune
static void inject_pruned_mrl_candidates(PictureControlSet* pcs, ModeDecisionContext* ctx, uint32_t* cand_total_cnt) {
    const uint32_t reg_cand_cnt = *cand_total_cnt;
    for (uint32_t cand_idx = 0; cand_idx < reg_cand_cnt; cand_idx++) {
        const ModeDecisionCandidate* cand = &ctx->fast_cand_array[cand_idx];
        if (cand->cand_class != CAND_CLASS_0 || cand->mbmi.use_intra_dip || !av2_is_directional_mode(cand->mbmi.mode) ||
            mrl_injected_with_mode(&ctx->mrls_ctrls, cand->mbmi.y_mode_idx) || !mrl_cand_allowed(ctx, cand)) {
            continue;
        }
        const uint32_t start = *cand_total_cnt;
        svt_av2_inject_mrl_candidates(pcs, ctx, cand_idx, cand_total_cnt);
        for (uint32_t i = start; i < *cand_total_cnt; i++) {
            ctx->fast_cand_array[i].cand_class = CAND_CLASS_5;
            memset(ctx->fast_cand_array[i].cctx_type, CCTX_NONE, sizeof(ctx->fast_cand_array[i].cctx_type));
            ctx->md_stage_0_count[CAND_CLASS_5]++;
        }
    }
}

static void md_stage_0(PictureControlSet* pcs, ModeDecisionContext* ctx,
                       ModeDecisionCandidateBuffer** cand_bf_ptr_array_base,
                       ModeDecisionCandidate* fast_candidate_array, uint32_t fast_cand_count,
                       PictureBufferDesc* input_pic, BlockLocation* loc, uint32_t cand_bf_start_index,
                       uint32_t max_buffers) {
    // Set MD Staging fast_loop_core settings
    ctx->mds_do_ifs    = (ctx->ifs_ctrls.level == IFS_MDS0);
    ctx->mds_skip_opfl = pcs->ppcs->scs->opfl_ctrls.md_start_stage > MD_STAGE_0;
    ctx->mds_do_chroma = false;
    // 2nd fast loop: src-to-recon
    uint32_t highest_cost_index = cand_bf_start_index;

    // Process CLASS_0 candidates through iterations at mds0, so that the info gathered by an
    // earlier iteration can be used to prune the candidates of a later one;
    // 1st iteration : evaluate the regular mode(s) (i.e. pAngle==0, default reference line).
    //
    // 2nd iteration : evaluate the angular (pAngle!=0) mode(s) using the default reference line
    //    - skip pAngle !=0 of a given mode, if pAngle==0 of the same mode is not the best after the 1st iteration
    //      and if the cost to the best is significant
    //
    // An iteration is only split off when the pruning it feeds is enabled; otherwise the candidates
    // of the merged iterations are evaluated together (in injection order) as a single iteration.
    const bool use_angular_itr = ctx->target_class == CAND_CLASS_0 &&
        (ctx->intra_ctrls.skip_angular_delta1_th != -1 || ctx->intra_ctrls.skip_angular_delta2_th != -1 ||
         ctx->intra_ctrls.skip_angular_delta3_th != -1);
    const uint8_t tot_itr = 1 + (use_angular_itr ? 1 : 0);

    // Only CLASS_0 gathers the default-reference-line cost info, for its angular iteration and for CLASS_5
    const bool track_intra_costs = ctx->target_class == CAND_CLASS_0 && (use_angular_itr || ctx->mrls_ctrls.enabled);
    if (track_intra_costs) {
        ctx->mds0_best_reg_intra_cost = MAX_CU_COST;
        for (unsigned i = 0; i < INTRA_MODES; i++) {
            for (unsigned j = 0; j < 2 * MAX_ANGLE_DELTA + 1; j++) {
                ctx->mds0_reg_intra_cost[i][j] = MAX_CU_COST;
            }
        }
    }

    uint32_t tot_processed_cand = 0;

    for (uint8_t itr = 0; itr < tot_itr; itr++) {
        for (uint32_t cand_idx = 0; cand_idx < fast_cand_count; cand_idx++) {
            if (fast_candidate_array[cand_idx].cand_class != ctx->target_class) {
                continue;
            }

            ModeDecisionCandidateBuffer* cand_bf = cand_bf_ptr_array_base[highest_cost_index];
            ModeDecisionCandidate*       cand = cand_bf->cand = &fast_candidate_array[cand_idx];
            // The buffer now holds a different candidate, so it carries no searched TX partition
            cand_bf->valid_tx_part = false;
            cand_bf->prev_luma_no_coeff = false;
            cand_bf->pred_without_opfl  = false;
            // Note the cand->mbmi hasn't been copied to ctx->av2x->e_mbd yet
            set_default_interp_filters(
                &cand->mbmi, pcs->ppcs->av2_cm, &ctx->av2x->e_mbd, pcs->ppcs->av2_cm->features.interp_filter);
            cand->block_mi.interp_filters = av1_broadcast_interp_filter(cand->mbmi.interp_fltr);
            // Check whether a candidate should be considered in the current iteration
            if (tot_itr > 1 && !process_cand_itr(ctx, cand, itr)) {
                continue;
            }
            if (ctx->target_class == CAND_CLASS_5 && !mrl_cand_allowed(ctx, cand)) {
                continue;
            }

            // Perform prediction and calculate cost
            fast_loop_core(cand_bf, pcs, ctx, input_pic, loc);

            tot_processed_cand++;

            if (*cand_bf->fast_cost < ctx->mds0_best_cost) {
                ctx->mds0_best_cost  = *cand_bf->fast_cost;
                ctx->mds0_best_class = cand->cand_class;
                if (cand->cand_class == CAND_CLASS_0) {
                    ctx->mds0_best_class0_cost = *cand_bf->fast_cost;
                }
            }
            if (*cand_bf->fast_cost < ctx->mds0_best_cost_per_class[cand_bf->cand->cand_class]) {
                ctx->mds0_best_cost_per_class[cand_bf->cand->cand_class] = *cand_bf->fast_cost;
            }
            // Record the cost info used to prune the candidates of the later iteration and of CLASS_5
            if (track_intra_costs) {
                const PREDICTION_MODE mode                                    = cand->mbmi.mode;
                const int             angle_delta                             = cand->mbmi.angle_delta[PLANE_TYPE_Y];
                ctx->mds0_reg_intra_cost[mode][angle_delta + MAX_ANGLE_DELTA] = *cand_bf->fast_cost;
                if (*cand_bf->fast_cost < ctx->mds0_best_reg_intra_cost) {
                    ctx->mds0_best_reg_intra_cost = *cand_bf->fast_cost;
                }
            }

            // Get the candidate buffer to use for processing the next candidate.
            // The buffer will be an empty buffer or the buffer of the candidate with the
            // highest cost so far.
            if (tot_processed_cand < max_buffers) {
                highest_cost_index++;
            } else {
                const uint64_t* fast_cost_array    = ctx->fast_cost_array;
                const uint32_t  buffer_index_start = cand_bf_start_index;
                const uint32_t  buffer_index_end   = buffer_index_start + max_buffers;
                if (max_buffers == 2) {
                    highest_cost_index = fast_cost_array[buffer_index_start] < fast_cost_array[buffer_index_start + 1]
                        ? buffer_index_start + 1
                        : buffer_index_start;
                } else {
                    highest_cost_index    = buffer_index_start;
                    uint64_t highest_cost = fast_cost_array[buffer_index_start];
                    for (uint32_t buff = buffer_index_start + 1; buff < buffer_index_end; buff++) {
                        if (fast_cost_array[buff] > highest_cost) {
                            highest_cost_index = buff;
                            highest_cost       = fast_cost_array[buff];
                        }
                    }
                }
            }
        }
    }

    //if pruning happened, update MDS1 count accordingly to not process invalid candidates in subsequent MD stages
    ctx->md_stage_1_count[ctx->target_class] = MIN(ctx->md_stage_1_count[ctx->target_class], tot_processed_cand);

    // Set the cost of the scratch candidate to max to get discarded @ the sorting phase
    *(cand_bf_ptr_array_base[highest_cost_index]->fast_cost) = MAX_CU_COST;
}

static void svt_init_mv_cost_params(svt_mv_cost_param* mv_cost_params, PictureControlSet* pcs, ModeDecisionContext* ctx,
                                    const Mv* ref_mv, uint16_t base_q_idx, uint32_t rdmult, uint8_t hbd_md) {
    mv_cost_params->ref_mv        = ref_mv;
    mv_cost_params->full_ref_mv   = SV1_get_fullmv_from_mv(ref_mv);
    mv_cost_params->early_exit_th = 1020 - (ctx->blk_geom->sq_size >> 2);
    // Use the entropy-based mv cost
    mv_cost_params->mv_cost_type    = SV1_MV_COST_ENTROPY;
    mv_cost_params->mv_costs        = &ctx->md_rate_est_ctx->mv_costs;
    mv_cost_params->pb_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
    mv_cost_params->error_per_bit   = AOMMAX(rdmult >> RD_EPB_SHIFT, 1);
    mv_cost_params->sad_per_bit     = svt_aom_get_sad_per_bit(base_q_idx, hbd_md);
}

static void md_full_pel_search(PictureControlSet* pcs, ModeDecisionContext* ctx, PictureBufferDesc* input_pic,
                               PictureBufferDesc* ref_pic, uint32_t input_origin_index, DistortionType dist_type,
                               int16_t mvx, int16_t mvy, int16_t search_position_start_x, int16_t search_position_end_x,
                               int16_t search_position_start_y, int16_t search_position_end_y,
                               int16_t sparse_search_step, uint8_t is_sprs_lev0_performed, int16_t* best_mvx,
                               int16_t* best_mvy, uint64_t* best_cost, uint8_t hbd_md) {
    // Mvcost params
    svt_mv_cost_param mv_cost_params;
    FrameHeader*      frm_hdr = &pcs->ppcs->frm_hdr;
    uint32_t          rdmult  = ctx->rdmult[hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
    svt_init_mv_cost_params(
        &mv_cost_params, pcs, ctx, &ctx->ref_mv, frm_hdr->quantization_params.base_q_idx, rdmult, hbd_md);
    uint64_t cost;
    // Search area adjustment
    if ((ctx->blk_org_x + (mvx >> 3) + search_position_start_x) < (-ref_pic->border + 1)) {
        search_position_start_x = (-ref_pic->border + 1) - (ctx->blk_org_x + (mvx >> 3));
    }

    if ((ctx->blk_org_x + ctx->blk_geom->bwidth + (mvx >> 3) + search_position_end_x) >
        (ref_pic->border + ref_pic->max_width - 1)) {
        search_position_end_x = (ref_pic->border + ref_pic->max_width - 1) -
            (ctx->blk_org_x + ctx->blk_geom->bwidth + (mvx >> 3));
    }

    if ((ctx->blk_org_y + (mvy >> 3) + search_position_start_y) < (-ref_pic->border + 1)) {
        search_position_start_y = (-ref_pic->border + 1) - (ctx->blk_org_y + (mvy >> 3));
    }

    if ((ctx->blk_org_y + ctx->blk_geom->bheight + (mvy >> 3) + search_position_end_y) >
        (ref_pic->border + ref_pic->max_height - 1)) {
        search_position_end_y = (ref_pic->border + ref_pic->max_height - 1) -
            (ctx->blk_org_y + ctx->blk_geom->bheight + (mvy >> 3));
    }
    for (int32_t refinement_pos_x = search_position_start_x; refinement_pos_x <= search_position_end_x;
         refinement_pos_x         = refinement_pos_x + sparse_search_step) {
        for (int32_t refinement_pos_y = search_position_start_y; refinement_pos_y <= search_position_end_y;
             refinement_pos_y         = refinement_pos_y + sparse_search_step) {
            // If sparse search level_1, and if search level_0 previously performed
            if (sparse_search_step == 2 && is_sprs_lev0_performed) {
                // If level_0 range
                if ((refinement_pos_x + (mvx >> 3)) >= ctx->sprs_lev0_start_x &&
                    (refinement_pos_x + (mvx >> 3)) <= ctx->sprs_lev0_end_x &&
                    (refinement_pos_y + (mvy >> 3)) >= ctx->sprs_lev0_start_y &&
                    (refinement_pos_y + (mvy >> 3)) <= ctx->sprs_lev0_end_y) {
                    // If level_0 position
                    if (refinement_pos_x % 4 == 0 && refinement_pos_y % 4 == 0) {
                        continue;
                    }
                }
            }
            int32_t ref_origin_index = (ctx->blk_org_x + (mvx >> 3) + refinement_pos_x) +
                (ctx->blk_org_y + (mvy >> 3) + refinement_pos_y) * ref_pic->y_stride;

            if (dist_type == VAR) {
                if (!hbd_md) {
                    const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[ctx->blk_geom->bsize];
                    unsigned int            sse;
                    uint8_t*                pred_y = ref_pic->y_buffer + ref_origin_index;
                    uint8_t*                src_y  = input_pic->y_buffer + input_origin_index;
                    cost = fn_ptr->vf(pred_y, ref_pic->y_stride, src_y, input_pic->y_stride, &sse);
                } else {
                    const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[ctx->blk_geom->bsize];
                    unsigned int            sse;
                    uint16_t*               pred_y = ((uint16_t*)ref_pic->y_buffer) + ref_origin_index;
                    uint16_t*               src_y  = ((uint16_t*)input_pic->y_buffer) + input_origin_index;
                    cost                           = fn_ptr->vf_hbd_10(CONVERT_TO_BYTEPTR(pred_y),
                                                                       ref_pic->y_stride,
                                                                       CONVERT_TO_BYTEPTR(src_y),
                                                                       input_pic->y_stride,
                                                                       &sse);
                }
            } else if (dist_type == SSD) {
                SpatialFullDistType spatial_full_dist_type_fun = hbd_md ? svt_full_distortion_kernel16_bits
                                                                        : svt_spatial_full_distortion_kernel;

                cost = spatial_full_dist_type_fun(input_pic->y_buffer,
                                                  input_origin_index,
                                                  input_pic->y_stride,
                                                  ref_pic->y_buffer,
                                                  ref_origin_index,
                                                  ref_pic->y_stride,
                                                  ctx->blk_geom->bwidth,
                                                  ctx->blk_geom->bheight);
            } else { // SAD
                if (hbd_md) {
                    cost = sad_16b_kernel(((uint16_t*)input_pic->y_buffer) + input_origin_index,
                                          input_pic->y_stride,
                                          ((uint16_t*)ref_pic->y_buffer) + ref_origin_index,
                                          ref_pic->y_stride,
                                          ctx->blk_geom->bheight,
                                          ctx->blk_geom->bwidth);
                } else {
                    cost = svt_nxm_sad_kernel(input_pic->y_buffer + input_origin_index,
                                              input_pic->y_stride,
                                              ref_pic->y_buffer + ref_origin_index,
                                              ref_pic->y_stride,
                                              ctx->blk_geom->bheight,
                                              ctx->blk_geom->bwidth);
                }
            }
            Mv best_mv;
            best_mv.x = mvx + (refinement_pos_x * 8);
            best_mv.y = mvy + (refinement_pos_y * 8);
            // SAD pairs with the libaom sad_per_bit MV cost; VAR/SSD keep the full-lambda (error_per_bit) cost
            if (dist_type == SAD) {
                cost += svt_aom_fp_mvsad_err_cost(&best_mv, &mv_cost_params);
            } else {
                cost += svt_aom_fp_mv_err_cost(&best_mv, &mv_cost_params);
            }
            if (cost < *best_cost) {
                *best_mvx  = mvx + (refinement_pos_x * 8);
                *best_mvy  = mvy + (refinement_pos_y * 8);
                *best_cost = cost;
            }
        }
    }
}

// Derive me_sb_addr and me_block_offset used to access ME_MV
static void derive_me_offsets(const SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx) {
    // @ this stage NSQ block(s) are inheriting SQ block(s) ME results; MV(s), pruning PA_ME results

    ctx->geom_offset_x = 0;
    ctx->geom_offset_y = 0;

    if (scs->super_block_size != 64) {
        uint32_t me_sb_size         = scs->b64_size;
        uint32_t me_pic_width_in_sb = (pcs->ppcs->aligned_width + scs->b64_size - 1) / me_sb_size;
        uint32_t me_sb_x            = (ctx->blk_org_x / me_sb_size);
        uint32_t me_sb_y            = (ctx->blk_org_y / me_sb_size);
        // ME data is tracked per b64 unit; mask selects this block's b64 position within the coding SB
        // (sb_mask covers a 2x2 b64 grid for SB128, 4x4 for SB256).
        uint32_t sb_mask = (block_size_wide[svt_aom_get_frame_sb_bsize(scs, pcs->slice_type)] / me_sb_size) - 1;
        ctx->me_sb_addr             = me_sb_x + me_sb_y * me_pic_width_in_sb;
        ctx->geom_offset_x          = (me_sb_x & sb_mask) * me_sb_size;
        ctx->geom_offset_y          = (me_sb_y & sb_mask) * me_sb_size;
        ctx->me_block_offset        = svt_aom_get_me_block_offset(
            ctx->blk_org_x, ctx->blk_org_y, ctx->blk_geom->bsize, pcs->ppcs->enable_me_8x8, pcs->ppcs->enable_me_16x16);
    } else {
        ctx->me_sb_addr = ctx->sb_ptr->index;

        ctx->me_block_offset = svt_aom_get_me_block_offset(
            ctx->blk_org_x, ctx->blk_org_y, ctx->blk_geom->bsize, pcs->ppcs->enable_me_8x8, pcs->ppcs->enable_me_16x16);
    }

    assert(ctx->me_block_offset != (uint32_t)(-1));
    ctx->me_cand_offset = ctx->me_block_offset * pcs->ppcs->pa_me_data->max_cand;
}

static void md_me_refinement(PictureControlSet* pcs, ModeDecisionContext* ctx, PictureBufferDesc* input_pic,
                             uint32_t input_origin_index, MV_REFERENCE_FRAME ref, int16_t* me_mv_x, int16_t* me_mv_y) {
    const MvReferenceFrame rf = av2_ref_to_av1_ref(ref);
    assert(rf < SV1_REF_FRAMES); // Must be unipred
    const Mv      inherited_mv = {{*me_mv_x, *me_mv_y}};
    Mv            mvc_array[MAX_MD_ME_SEARCH_MVS];
    const uint8_t mvc_count = svt_aom_get_me_search_mvs(
        pcs->ppcs, ctx->blk_org_x, ctx->blk_org_y, ctx->blk_geom->bsize, ref, inherited_mv, mvc_array);
    // Search Center
    int16_t            search_center_mvx  = mvc_array[0].x;
    int16_t            search_center_mvy  = mvc_array[0].y;
    uint64_t           search_center_cost = MAX_CU_COST;
    uint8_t            hbd_md             = SVT_8_BIT_MD;
    ReferenceObject*   ref_obj            = pcs->ref_pic_ptr_array[ref]->object_ptr;
    PictureBufferDesc* ref_pic            = svt_aom_get_ref_pic_buffer(pcs, rf);
    // -------
    // Use scaled references if resolution of the reference is different from that of the input
    // -------
    svt_aom_use_scaled_rec_refs_if_needed(pcs, input_pic, ref_obj, &ref_pic, hbd_md);

    for (int16_t mvc_index = 0; mvc_index < mvc_count; mvc_index++) {
        // Round-up the search center to the closest integer
        mvc_array[mvc_index].x = (mvc_array[mvc_index].x + 4) & ~0x07;
        mvc_array[mvc_index].y = (mvc_array[mvc_index].y + 4) & ~0x07;
        md_full_pel_search(pcs,
                           ctx,
                           input_pic,
                           ref_pic,
                           input_origin_index,
                           ctx->md_me_refinement_ctrls.dist_type,
                           mvc_array[mvc_index].x,
                           mvc_array[mvc_index].y,
                           0,
                           0,
                           0,
                           0,
                           1,
                           0,
                           &search_center_mvx,
                           &search_center_mvy,
                           &search_center_cost,
                           hbd_md);
    }

    *me_mv_x                  = search_center_mvx;
    *me_mv_y                  = search_center_mvy;
    int16_t  best_search_mvx  = (int16_t)~0;
    int16_t  best_search_mvy  = (int16_t)~0;
    uint64_t best_search_cost = MAX_CU_COST;
    md_full_pel_search(pcs,
                       ctx,
                       input_pic,
                       ref_pic,
                       input_origin_index,
                       ctx->md_me_refinement_ctrls.dist_type,
                       search_center_mvx,
                       search_center_mvy,
                       -(ctx->md_me_refinement_ctrls.full_pel_search_width >> 1),
                       +(ctx->md_me_refinement_ctrls.full_pel_search_width >> 1),
                       -(ctx->md_me_refinement_ctrls.full_pel_search_height >> 1),
                       +(ctx->md_me_refinement_ctrls.full_pel_search_height >> 1),
                       4,
                       0,
                       &best_search_mvx,
                       &best_search_mvy,
                       &best_search_cost,
                       hbd_md);
    md_full_pel_search(pcs,
                       ctx,
                       input_pic,
                       ref_pic,
                       input_origin_index,
                       ctx->md_me_refinement_ctrls.dist_type,
                       best_search_mvx,
                       best_search_mvy,
                       -2,
                       +2,
                       -2,
                       +2,
                       2,
                       0,
                       &best_search_mvx,
                       &best_search_mvy,
                       &best_search_cost,
                       hbd_md);

    md_full_pel_search(pcs,
                       ctx,
                       input_pic,
                       ref_pic,
                       input_origin_index,
                       ctx->md_me_refinement_ctrls.dist_type,
                       best_search_mvx,
                       best_search_mvy,
                       -1,
                       +1,
                       -1,
                       +1,
                       1,
                       0,
                       &best_search_mvx,
                       &best_search_mvy,
                       &best_search_cost,
                       hbd_md);
    if (best_search_cost < search_center_cost) {
        *me_mv_x = best_search_mvx;
        *me_mv_y = best_search_mvy;
    }
}

/*
   clips input MV (in 1/8 precision) to stay within boundaries of a given ref pic
*/
static void clip_mv_on_pic_boundary(int32_t blk_org_x, int32_t blk_org_y, int32_t bwidth, int32_t bheight,
                                    PictureBufferDesc* ref_pic, int16_t* mvx, int16_t* mvy) {
    if (blk_org_x + (*mvx >> 3) + bwidth > ref_pic->max_width + ref_pic->border) {
        *mvx = (ref_pic->max_width - blk_org_x) * 8;
    }

    if (blk_org_y + (*mvy >> 3) + bheight > ref_pic->max_height + ref_pic->border) {
        *mvy = (ref_pic->max_height - blk_org_y) * 8;
    }

    if (blk_org_x + (*mvx >> 3) < -ref_pic->border) {
        *mvx = (-blk_org_x - bwidth) * 8;
    }

    if (blk_org_y + (*mvy >> 3) < -ref_pic->border) {
        *mvy = (-blk_org_y - bheight) * 8;
    }
}

/*
 * Perform 1/2-Pel, 1/4-Pel, and 1/8-Pel search around the best Full-Pel position
 */
static int md_subpel_search(SUBPEL_STAGE       search_stage, //ME or PME
                            PictureControlSet* pcs, ModeDecisionContext* ctx, MdSubPelSearchCtrls md_subpel_ctrls,
                            MV_REFERENCE_FRAME ref, Mv* me_mv_av1) {
    assert(ref < INTER_REFS_PER_FRAME); // Must be unipred

    AV2_COMMON* const  cm    = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x     = ctx->av2x;
    MACROBLOCKD* const xd    = &x->e_mbd;
    const BLOCK_SIZE   bsize = ctx->blk_geom->bsize;

    // Point the search's reference plane at the 16-bit reference, offset to this block: the AVM
    // sub-pel kernels read uint16_t samples only.  The source side is already wired to
    // pcs->input_frame16bit by svt_aom_init_xd() -> setup_src_planes().
    // Reference scaling is not handled here, matching svt_aom_inter_pu_prediction_av2(): the AV2
    // prediction path does not support scaled references yet either.
    PictureBufferDesc* const        ref_pic16 = svt_aom_get_ref_pic16b_buffer(pcs, av2_ref_to_av1_ref(ref));
    struct macroblockd_plane* const pd        = &xd->plane[0];
    uint16_t* const                 ref_base  = (uint16_t*)ref_pic16->buffer[0];
    pd->pre[0].buf0                           = ref_base;
    pd->pre[0].buf         = ref_base + ctx->blk_org_x + (size_t)ctx->blk_org_y * ref_pic16->y_stride;
    pd->pre[0].stride      = ref_pic16->y_stride;
    pd->pre[0].width       = ref_pic16->width;
    pd->pre[0].height      = ref_pic16->height;
    pd->pre[0].crop_width  = ref_pic16->width;
    pd->pre[0].crop_height = ref_pic16->height;

    // Set the src pic info; subpel search always uses 16bit buffers
    PictureBufferDesc* input_pic          = pcs->input_frame16bit;
    const uint32_t     input_origin_index = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);
    x->plane[0].src.buf                   = ((uint16_t*)input_pic->y_buffer) + input_origin_index;
    x->plane[0].src.buf0                  = (uint16_t*)input_pic->y_buffer;
    x->plane[0].src.width                 = input_pic->width;
    x->plane[0].src.height                = input_pic->height;
    x->plane[0].src.crop_width            = input_pic->width;
    x->plane[0].src.crop_height           = input_pic->height;
    x->plane[0].src.stride                = input_pic->y_stride;

    // ref_mv is used to calculate the cost of the motion vector
    const MV                ref_mv          = {ctx->ref_mv.y, ctx->ref_mv.x};
    const MvSubpelPrecision pb_mv_precision = cm->features.fr_mv_precision;

    SUBPEL_MOTION_SEARCH_PARAMS ms_params;
    av2_make_default_subpel_ms_params(
        &ms_params, cm, x, bsize, &ref_mv, pb_mv_precision, 0 /* is_ibc_cost */, NULL /* cost_list */);

    ms_params.forced_stop = md_subpel_ctrls.max_precision;
    // Maximum number of steps in logarithmic subpel search before giving up.
    ms_params.iters_per_step                = md_subpel_ctrls.subpel_iters_per_step;
    ms_params.var_params.subpel_search_type = md_subpel_ctrls.subpel_search_type;

    // The full-pel error of the ME MV is consumed by reference pruning and PME.
    if (search_stage == SPEL_ME) {
        ms_params.center_error_out = &ctx->fp_me_dist[ref];
    }

    const MV         me_mv           = {me_mv_av1->y, me_mv_av1->x};
    const FULLPEL_MV full_mv         = get_fullmv_from_mv(&me_mv);
    MV               subpel_start_mv = get_mv_from_fullmv(&full_mv);
    // Search the MVs that are compliant with the phase of ref_mv
    if (pb_mv_precision >= MV_PRECISION_HALF_PEL) {
        MV sub_mv_offset = {0, 0};
        get_phase_from_mv(ref_mv, &sub_mv_offset, pb_mv_precision);
        subpel_start_mv.col += sub_mv_offset.col;
        subpel_start_mv.row += sub_mv_offset.row;
    }

    MV           best_mv  = subpel_start_mv;
    int          not_used = 0;
    unsigned int pred_sse = 0; // not used

    int besterr = av2_find_best_sub_pixel_tree(
        xd, cm, &ms_params, subpel_start_mv, &best_mv, &not_used, &pred_sse, NULL /* last_mv_search_list */);

    me_mv_av1->x = (int16_t)best_mv.col;
    me_mv_av1->y = (int16_t)best_mv.row;

    return besterr;
}

// Copy ME_MVs (generated @ PA) from input buffer (pcs-> .. ->me_results) to local
// MD buffers (ctx->sb_me_mv)
static void read_refine_me_mvs(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    const SequenceControlSet* scs = pcs->scs;
    derive_me_offsets(scs, pcs, ctx);
    const uint8_t      hbd_md    = SVT_8_BIT_MD;
    PictureBufferDesc* input_pic = pcs->ppcs->enhanced_pic;
    const BlockGeom*   blk_geom  = ctx->blk_geom;

    // Update input origin
    const uint32_t     input_origin_index = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);
    const MeCandidate* me_results         = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];

    const bool do_me_refinement = ctx->md_me_refinement_ctrls.enabled &&
        !svt_aom_has_exact_me_block(ctx->blk_org_x,
                                    ctx->blk_org_y,
                                    blk_geom->bsize,
                                    pcs->ppcs->enable_me_8x8,
                                    pcs->ppcs->enable_me_16x16);
    MdSubPelSearchCtrls md_subpel_me_ctrls = ctx->md_subpel_me_ctrls;
    const bool          do_subpel          = md_subpel_me_ctrls.enabled;

    ctx->md_me_dist = (uint32_t)~0;
    for (int ref = 0; ref < ctx->num_total_refs_md; ref++) {
        const MvReferenceFrame rf = av2_ref_to_av1_ref(ref);

        ReferenceObject*   ref_obj = pcs->ref_pic_ptr_array[ref]->object_ptr;
        PictureBufferDesc* ref_pic = svt_aom_get_ref_pic_buffer(pcs, rf);
        // -------
        // Use scaled references if resolution of the reference is different from that of the input
        // -------
        svt_aom_use_scaled_rec_refs_if_needed(pcs, input_pic, ref_obj, &ref_pic, hbd_md);

        // Get the ME MV
        if (svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, ref)) {
            Mv                 me_mv;
            const MeCandidate* me_block_results = &me_results[ctx->me_cand_offset];
            const Mv           mv_cand          = me_block_results[ref].mv;
            me_mv.x                             = mv_cand.x * 8;
            me_mv.y                             = mv_cand.y * 8;
            clip_mv_on_pic_boundary(
                ctx->blk_org_x, ctx->blk_org_y, blk_geom->bwidth, blk_geom->bheight, ref_pic, &me_mv.x, &me_mv.y);

            if (ctx->shut_fast_rate) {
                ctx->ref_mv.as_int = 0;
            } else {
                MACROBLOCKD* xd2 = &ctx->av2x->e_mbd;

                MB_MODE_INFO mbmi;
                mbmi.mode             = NEWMV;
                mbmi.skip_mode        = 0;
                mbmi.use_amvd         = 0;
                mbmi.mv[0].as_mv.col  = me_mv.x;
                mbmi.mv[0].as_mv.row  = me_mv.y;
                mbmi.ref_frame[0]     = ref;
                mbmi.ref_frame[1]     = NONE_FRAME;
                mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
                mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
                set_precision_set(NULL, NULL, &mbmi, NOT_USED_VALUE, NULL);
                set_most_probable_mv_precision(NULL, &mbmi, NOT_USED_VALUE);
                mbmi.ref_mv_idx[0]   = av2_choose_best_mvref(pcs->ppcs->av2_cm, ctx, &mbmi);
                const int ref_mv_idx = get_ref_mv_idx(&mbmi, 0);
                int_mv    mvref = av2_get_ref_mv_from_stack(0, mbmi.ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd2, &mbmi);
                ctx->ref_mv.x   = (uint16_t)mvref.as_mv.col;
                ctx->ref_mv.y   = (uint16_t)mvref.as_mv.row;
            }

            // TODO: Update search funcs to use int32_t mv components
            if (do_me_refinement) {
                md_me_refinement(pcs, ctx, input_pic, input_origin_index, ref, &me_mv.x, &me_mv.y);
            }
            ctx->post_subpel_me_mv_cost[ref] = (int32_t)~0;
            ctx->fp_me_mv[ref].as_int        = me_mv.as_int;

            if (do_subpel) {
                ctx->post_subpel_me_mv_cost[ref] = md_subpel_search(SPEL_ME, pcs, ctx, md_subpel_me_ctrls, ref, &me_mv);
                if (ctx->post_subpel_me_mv_cost[ref] < ctx->md_me_dist) {
                    ctx->md_me_dist = ctx->post_subpel_me_mv_cost[ref];
                }
            } else if (ctx->updated_enable_pme || ctx->ref_pruning_ctrls.enabled) {
                // If full-pel cost for ME MVs will be needed for other features, ensure it is computed when subpel is off
                int32_t ref_origin_index = (ctx->blk_org_x + (me_mv.x >> 3)) +
                    (ctx->blk_org_y + (me_mv.y >> 3)) * ref_pic->y_stride;
                const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[ctx->blk_geom->bsize];
                unsigned int            sse;
                uint8_t*                pred_y = ref_pic->y_buffer + ref_origin_index;
                uint8_t*                src_y  = input_pic->y_buffer + input_origin_index;
                ctx->fp_me_dist[ref] = fn_ptr->vf(pred_y, ref_pic->y_stride, src_y, input_pic->y_stride, &sse);

                svt_mv_cost_param mv_cost_params;
                FrameHeader*      frm_hdr = &pcs->ppcs->frm_hdr;
                // Variance is computed for 8bit, so use 8bit lambda
                uint32_t rdmult = ctx->rdmult[SVT_8_BIT_MD];
                svt_init_mv_cost_params(
                    &mv_cost_params, pcs, ctx, &ctx->ref_mv, frm_hdr->quantization_params.base_q_idx, rdmult, hbd_md);
                Mv best_mv;
                best_mv.as_int = me_mv.as_int;
                ctx->fp_me_dist[ref] += svt_aom_fp_mv_err_cost(&best_mv, &mv_cost_params);
            }
            // Copy ME MV after subpel
            ctx->sub_me_mv[ref].as_int = me_mv.as_int;
            ctx->sb_me_mv[ref].as_int  = me_mv.as_int;
            clip_mv_on_pic_boundary(ctx->blk_org_x,
                                    ctx->blk_org_y,
                                    blk_geom->bwidth,
                                    blk_geom->bheight,
                                    ref_pic,
                                    &ctx->sb_me_mv[ref].x,
                                    &ctx->sb_me_mv[ref].y);
        }
    }
}

/*
Loop over TPL blocks in the SB to update inter information.  Return 1 if the stats for the SB are valid; else return 0.

sb_max_rf_idx: The maximum rf_idx selected by any TPL block in the SB
*/

static bool get_sb_tpl_inter_stats(PictureControlSet* pcs, ModeDecisionContext* ctx, uint8_t* sb_inter_selection,
                                   uint8_t* sb_max_ref_idx) {
    PictureParentControlSet* ppcs = pcs->ppcs;

    // Check that TPL data is available and that INTRA was tested in TPL.
    // Note that not all INTRA modes may be tested in TPL.
    if (ppcs->tpl_ctrls.enable && ppcs->tpl_src_data_ready &&
        (ppcs->temporal_layer_index < ppcs->hierarchical_levels || !ppcs->tpl_ctrls.disable_intra_pred_nref)) {
        const int      aligned16_width = (ppcs->aligned_width + 15) >> 4;
        const uint32_t mb_origin_x     = ctx->sb_origin_x;
        const uint32_t mb_origin_y     = ctx->sb_origin_y;
        const int      tpl_blk_size    = ppcs->tpl_ctrls.dispenser_search_level == 0 ? 16
            : ppcs->tpl_ctrls.dispenser_search_level == 1                            ? 32
                                                                                     : 64;
        // tpl_src_stats_buffer is created for 16x16 always, so TPL dispenser is for larger block sizes
        // the step between blocks must be adjusted
        const int tpl_blk_step = ppcs->tpl_ctrls.dispenser_search_level == 0 ? 1
            : ppcs->tpl_ctrls.dispenser_search_level == 1                    ? 2
                                                                             : 4;

        // Get actual SB width (for cases of incomplete SBs)
        const int sb_cols = MAX(1, get_visible_sb_width(ppcs, mb_origin_x) / tpl_blk_size);
        const int sb_rows = MAX(1, get_visible_sb_height(ppcs, mb_origin_y) / tpl_blk_size);

        int tot_cnt     = 0;
        int inter_cnt   = 0;
        int max_ref_idx = 0;

        // Loop over all blocks in the SB
        for (int i = 0; i < sb_rows; i++) {
            TplSrcStats* tpl_src_stats_buffer =
                &ppcs->pa_me_data->tpl_src_stats_buffer[((mb_origin_y >> 4) + (i * tpl_blk_step)) * aligned16_width +
                                                        (mb_origin_x >> 4)];
            for (int j = 0; j < sb_cols; j++) {
                tot_cnt++;
                if (!is_intra_mode(tpl_src_stats_buffer->best_mode)) {
                    max_ref_idx = MAX(max_ref_idx, ppcs->ref_order_remap[tpl_src_stats_buffer->best_rf_idx]);
                    inter_cnt++;
                }

                tpl_src_stats_buffer += tpl_blk_step;
            }
        }

        *sb_inter_selection = (inter_cnt * 100) / tot_cnt;
        *sb_max_ref_idx     = max_ref_idx;
        return 1;
    }
    return 0;
}

static void perform_md_reference_pruning(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    uint32_t early_inter_distortion_array[INTER_REFS_PER_FRAME];
    svt_memset(early_inter_distortion_array, 0xFE, sizeof(early_inter_distortion_array));
    uint32_t offset_tab[INTER_REFS_PER_FRAME] = {0};
    svt_memset(ctx->ref_filtering_res, 0, sizeof(ctx->ref_filtering_res));
    uint32_t min_dist     = (uint32_t)~0;
    int      use_tpl_info = 0;
    uint8_t  sb_max_ref_idx;
    uint8_t  sb_inter_selection;
    if (ctx->ref_pruning_ctrls.use_tpl_info_offset && pcs->ppcs->tpl_ctrls.enable) {
        if (get_sb_tpl_inter_stats(pcs, ctx, &sb_inter_selection, &sb_max_ref_idx)) {
            use_tpl_info = 1;
        }
    }
    for (int ref = 0; ref < ctx->num_total_refs_md; ++ref) {
        uint32_t best_mvp_distortion = (int32_t)~0;
        // Only use TPL info if all references are tested
        if (use_tpl_info) {
            if (ref > sb_max_ref_idx) {
                offset_tab[ref] += ctx->ref_pruning_ctrls.use_tpl_info_offset;
            }
        }
        // Step 1: derive the best MVP in term of distortion
        best_mvp_distortion = ctx->best_fp_mvp_dist[ref];

        // Evaluate the PA_ME MVs (if available)
        uint32_t           pa_me_distortion = (uint32_t)~0; //any non zero value
        const MeCandidate* me_results       = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];
        if (svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, ref)) {
            //uint32_t pa_me_distortion = ctx->post_subpel_me_mv_cost[][];
            pa_me_distortion = ctx->fp_me_dist[ref];
        }
        // early_inter_distortion_array
        early_inter_distortion_array[ref] = MIN(pa_me_distortion, best_mvp_distortion);
        if (early_inter_distortion_array[ref] < min_dist) {
            min_dist = early_inter_distortion_array[ref];
        }
    }
    const uint32_t blk_area = ctx->blk_geom->bheight * ctx->blk_geom->bwidth;
    const uint32_t th       = (ctx->ref_pruning_ctrls.check_closest_multiplier * blk_area *
                               pcs->ppcs->frm_hdr.quantization_params.base_q_idx) /
        24;
    if (ctx->ref_pruning_ctrls.check_closest_multiplier && early_inter_distortion_array[0] < th &&
        early_inter_distortion_array[1] < th) {
        for (int ref = 0; ref < ctx->num_total_refs_md; ref++) {
            for (unsigned gi = 0; gi < TOT_INTER_GROUP; gi++) {
                if (ref < 2 || ctx->ref_pruning_ctrls.max_dev_to_best[gi] == (uint32_t)~0) {
                    ctx->ref_filtering_res[gi][ref].do_ref = 1;
                }
            }
        }
    } else {
        // Sort early_inter_distortion_array
        uint32_t dev_to_the_best[INTER_REFS_PER_FRAME] = {0};
        for (int i = 0; i < ctx->num_total_refs_md; ++i) {
            dev_to_the_best[i] = (((int64_t)early_inter_distortion_array[i] - min_dist) * 100) / MAX(min_dist, 1);
        }
        for (int ref = 0; ref < ctx->num_total_refs_md; ref++) {
            for (unsigned gi = 0; gi < TOT_INTER_GROUP; gi++) {
                uint32_t offset     = offset_tab[ref];
                uint32_t pruning_th = (offset == (uint32_t)~0 || ctx->ref_pruning_ctrls.max_dev_to_best[gi] == 0) ? 0
                    : (ctx->ref_pruning_ctrls.max_dev_to_best[gi] == (uint32_t)~0)
                    ? (uint32_t)~0
                    : MAX(0, ((int64_t)ctx->ref_pruning_ctrls.max_dev_to_best[gi] - (int64_t)offset));

                if (dev_to_the_best[ref] < pruning_th) {
                    ctx->ref_filtering_res[gi][ref].do_ref = 1;
                }
            }
        }
    }
}

/*
 * Read/store all nearest/near MVs for a block for single ref case, and save the best distortion for each ref.
 */
static void build_single_ref_mvp_array(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    const uint8_t      hbd_md         = SVT_8_BIT_MD;
    PictureBufferDesc* input_pic      = pcs->ppcs->enhanced_pic;
    const BlockGeom*   blk_geom       = ctx->blk_geom;
    const bool         shut_fast_rate = ctx->shut_fast_rate;
    for (int ref = 0; ref < ctx->num_total_refs_md; ref++) {
        const MvReferenceFrame rf = av2_ref_to_av1_ref(ref);

        const MACROBLOCKD* const xd = &ctx->av2x->e_mbd;

        ReferenceObject*   ref_obj = pcs->ref_pic_ptr_array[ref]->object_ptr;
        PictureBufferDesc* ref_pic = svt_aom_get_ref_pic_buffer(pcs, rf);
        // -------
        // Use scaled references if resolution of the reference is different from that of the input
        // -------
        svt_aom_use_scaled_rec_refs_if_needed(pcs, input_pic, ref_obj, &ref_pic, hbd_md);
        if (shut_fast_rate) {
            ctx->mvp_array[ref][0].as_int = 0;
            ctx->mvp_count[ref]           = 1;
            continue;
        }
        int8_t mvp_count = 0;

        //NEAR
        MV_REFERENCE_FRAME av2_rf[2]     = {ref, NONE_FRAME};
        int                max_drl_index = get_drl_refmv_count(
            pcs->ppcs->av2_cm->features.max_drl_bits, ctx->av2x, av2_rf, NEARMV, 0, 0, 0, 0);

        for (int drli = 0; drli < max_drl_index; drli++) {
            Mv nearmv;
            nearmv.x = xd->ref_mv_stack[ref][drli].this_mv.as_mv.col;
            nearmv.y = xd->ref_mv_stack[ref][drli].this_mv.as_mv.row;

            // cppcheck doesn't work well when the rhs and lhs have the same union
            // store temp values before reassigning
            const int16_t x = (nearmv.x + 4) & ~0x07;
            const int16_t y = (nearmv.y + 4) & ~0x07;
            nearmv.x        = x;
            nearmv.y        = y;
            clip_mv_on_pic_boundary(
                ctx->blk_org_x, ctx->blk_org_y, blk_geom->bwidth, blk_geom->bheight, ref_pic, &nearmv.x, &nearmv.y);

            bool inj_near_mv = true;
            for (int idx = 0; idx < mvp_count; idx++) {
                if (nearmv.as_int == ctx->mvp_array[ref][idx].as_int) {
                    inj_near_mv = false;
                    break;
                }
            }
            if (inj_near_mv) {
                ctx->mvp_array[ref][mvp_count].as_int = nearmv.as_int;
                mvp_count++;
            }
        }
        ctx->mvp_count[ref] = mvp_count;

        // Compute the best distortion and save the best MVP index (results used in subpel, PME, and ref pruning)
        uint32_t best_mvp_cost      = (int32_t)~0;
        uint32_t input_origin_index = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);

        for (int8_t mvp_index = 0; mvp_index < ctx->mvp_count[ref]; mvp_index++) {
            int32_t ref_origin_index = (ctx->blk_org_x + (ctx->mvp_array[ref][mvp_index].x >> 3)) +
                (ctx->blk_org_y + (ctx->mvp_array[ref][mvp_index].y >> 3)) * ref_pic->y_stride;
            const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[ctx->blk_geom->bsize];
            unsigned int            sse;
            uint8_t*                pred_y   = ref_pic->y_buffer + ref_origin_index;
            uint8_t*                src_y    = input_pic->y_buffer + input_origin_index;
            uint32_t                mvp_cost = fn_ptr->vf(pred_y, ref_pic->y_stride, src_y, input_pic->y_stride, &sse);

            if (mvp_cost < best_mvp_cost) {
                ctx->best_fp_mvp_idx[ref]  = mvp_index;
                ctx->best_fp_mvp_dist[ref] = mvp_cost;
                best_mvp_cost              = mvp_cost;
            }
        }
    }
}

bool svt_aom_is_valid_unipred_ref(ModeDecisionContext* ctx, uint8_t inter_cand_group, int ref);

/*
* Performs an ME search around MVP(s)
* For a given (block, list_idx, ref_idx), if PME search is skipped then set ME_MV=ME_MV to preserve PME candidate = (ME_MV, PME_MV)
*/
static void pme_search(PictureControlSet* pcs, ModeDecisionContext* ctx, PictureBufferDesc* input_pic) {
    uint8_t hbd_md = SVT_8_BIT_MD;
    // Modulate the PME-full-pel search-area using QP
    // The PME-full-pel search will be skipped  if width or/and height ends-up equal to 0 (only subpel-search will take place)
    uint8_t full_pel_search_width  = ctx->md_pme_ctrls.full_pel_search_width;
    uint8_t full_pel_search_height = ctx->md_pme_ctrls.full_pel_search_height;
    if (ctx->md_pme_ctrls.sa_q_weight) {
        uint32_t q_weight, q_weight_denom;
        svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.pme_qp_based_th_scaling,
                                                &q_weight,
                                                &q_weight_denom,
                                                pcs->scs->static_config.qp,
                                                pcs->scs->static_config.encoder_bit_depth);
        full_pel_search_width  = MAX(3, DIVIDE_AND_ROUND(full_pel_search_width * q_weight, q_weight_denom));
        full_pel_search_height = MAX(3, DIVIDE_AND_ROUND(full_pel_search_height * q_weight, q_weight_denom));
    }
    input_pic = pcs->ppcs->enhanced_pic;

    uint32_t input_origin_index = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);

    for (int ref = 0; ref < ctx->num_total_refs_md; ref++) {
        const MvReferenceFrame rf = av2_ref_to_av1_ref(ref);

        // Reset search variable(s)
        uint32_t best_mvp_cost           = (int32_t)~0;
        uint64_t pme_mv_cost             = MAX_CU_COST;
        uint32_t me_mv_cost              = (int32_t)~0;
        uint32_t post_subpel_pme_mv_cost = (int32_t)~0;

        uint8_t ref_idx        = get_ref_frame_idx(rf);
        ctx->valid_pme_mv[ref] = 0;

        if (pcs->ppcs->scs->mrp_ctrls.pme_ref0_only && pcs->temporal_layer_index > 0) {
            if (ref_idx > 0) {
                continue;
            }
        }

        ReferenceObject*   ref_obj = pcs->ref_pic_ptr_array[ref]->object_ptr;
        PictureBufferDesc* ref_pic = svt_aom_get_ref_pic_buffer(pcs, rf);
        // -------
        // Use scaled references if resolution of the reference is different from that of the input
        // -------
        svt_aom_use_scaled_rec_refs_if_needed(pcs, input_pic, ref_obj, &ref_pic, hbd_md);
        if (!svt_aom_is_valid_unipred_ref(ctx, PRED_ME_GROUP, ref)) {
            continue;
        }
        // Get the ME MV
        const MeCandidate* me_results = pcs->ppcs->pa_me_data->me_results[ctx->me_sb_addr];

        uint8_t me_data_present = svt_aom_is_me_data_present(ctx->me_cand_offset, me_results, ref);

        if (me_data_present) {
            // Early MVP vs. ME_MV check; do not perform PME search for blocks that have a valid ME_MV unless the ME_MV has a different direction than all MVP(s) and the ME_MV mag is higher than MV_TH (not around(0,0))
            if (ctx->md_pme_ctrls.early_check_mv_th_multiplier != MIN_SIGNED_VALUE) {
                uint8_t is_me_mv_different_than_mvp = 0;
                for (int8_t mvp_index = 0; mvp_index < ctx->mvp_count[ref]; mvp_index++) {
                    Mv mvp = {.as_int = ctx->mvp_array[ref][mvp_index].as_int};

                    int mv_th = (((pcs->ppcs->enhanced_pic->width * pcs->ppcs->enhanced_pic->height) >> 17) *
                                 ctx->md_pme_ctrls.early_check_mv_th_multiplier) /
                        10;

                    // Check x direction
                    if (ABS(mvp.x) > mv_th) {
                        if (ctx->fp_me_mv[ref].x * mvp.x < 0) {
                            is_me_mv_different_than_mvp = 1;
                            break;
                        }
                    }

                    // Check y direction
                    if (ABS(mvp.y) > mv_th) {
                        if (ctx->fp_me_mv[ref].y * mvp.y < 0) {
                            is_me_mv_different_than_mvp = 1;
                            break;
                        }
                    }
                }

                if (is_me_mv_different_than_mvp == 0) {
                    ctx->valid_pme_mv[ref]       = 1;
                    ctx->pme_res[ref].dist       = ctx->post_subpel_me_mv_cost[ref];
                    ctx->best_pme_mv[ref].as_int = ctx->sub_me_mv[ref].as_int;
                    continue;
                }
            }

            me_mv_cost = ctx->fp_me_dist[ref];
        }

        // Step 1: derive the best MVP in term of distortion
        Mv best_mvp   = {.as_int = ctx->mvp_array[ref][ctx->best_fp_mvp_idx[ref]].as_int};
        best_mvp_cost = ctx->best_fp_mvp_dist[ref];
        if (me_data_present) {
            int64_t pme_to_me_cost_dev = (((int64_t)MAX(best_mvp_cost, 1) - (int64_t)MAX(me_mv_cost, 1)) * 100) /
                (int64_t)MAX(me_mv_cost, 1);

            if ((ABS(ctx->fp_me_mv[ref].x - best_mvp.x) <= ctx->md_pme_ctrls.pre_fp_pme_to_me_mv_th &&
                 ABS(ctx->fp_me_mv[ref].y - best_mvp.y) <= ctx->md_pme_ctrls.pre_fp_pme_to_me_mv_th) ||
                pme_to_me_cost_dev >= ctx->md_pme_ctrls.pre_fp_pme_to_me_cost_th) {
                ctx->valid_pme_mv[ref]       = 1;
                ctx->pme_res[ref].dist       = ctx->post_subpel_me_mv_cost[ref];
                ctx->best_pme_mv[ref].as_int = ctx->sub_me_mv[ref].as_int;
                continue;
            }
        }
        // Zero-init so upper 2 bytes of each int32_t component are defined.
        // md_full_pel_search writes x/y via int16_t* (lower 2 bytes only);
        // leaving the upper bytes uninitialised causes the ABS comparison
        // below to read uninitialised stack data (see TODO comment below).
        Mv best_search_mv = {0};
        // Set ref MV
        {
            MACROBLOCKD* xd2 = &ctx->av2x->e_mbd;

            MB_MODE_INFO mbmi;
            mbmi.mode             = NEWMV;
            mbmi.skip_mode        = 0;
            mbmi.use_amvd         = 0;
            mbmi.mv[0].as_mv.col  = best_mvp.x;
            mbmi.mv[0].as_mv.row  = best_mvp.y;
            mbmi.ref_frame[0]     = ref;
            mbmi.ref_frame[1]     = NONE_FRAME;
            mbmi.max_mv_precision = pcs->ppcs->av2_cm->features.fr_mv_precision;
            mbmi.pb_mv_precision  = pcs->ppcs->av2_cm->features.fr_mv_precision;
            set_precision_set(NULL, NULL, &mbmi, NOT_USED_VALUE, NULL);
            set_most_probable_mv_precision(NULL, &mbmi, NOT_USED_VALUE);
            mbmi.ref_mv_idx[0]   = av2_choose_best_mvref(pcs->ppcs->av2_cm, ctx, &mbmi);
            const int ref_mv_idx = get_ref_mv_idx(&mbmi, 0);
            int_mv    mvref      = av2_get_ref_mv_from_stack(0, mbmi.ref_frame, ref_mv_idx, /*x->mbmi_ext*/ xd2, &mbmi);
            ctx->ref_mv.x        = (uint16_t)mvref.as_mv.col;
            ctx->ref_mv.y        = (uint16_t)mvref.as_mv.row;
        }

        md_full_pel_search(pcs,
                           ctx,
                           input_pic,
                           ref_pic,
                           input_origin_index,
                           ctx->md_pme_ctrls.dist_type,
                           best_mvp.x,
                           best_mvp.y,
                           -(full_pel_search_width >> 1),
                           +(full_pel_search_width >> 1),
                           -(full_pel_search_height >> 1),
                           +(full_pel_search_height >> 1),
                           1,
                           0,
                           // TODO: update search func to use int32_t mv componenets
                           (int16_t*)&best_search_mv.x,
                           (int16_t*)&best_search_mv.y,
                           &pme_mv_cost,
                           hbd_md);
        if (me_data_present) {
            int64_t pme_to_me_cost_dev = (((int64_t)MAX(pme_mv_cost, 1) - (int64_t)MAX(me_mv_cost, 1)) * 100) /
                (int64_t)MAX(me_mv_cost, 1);

            if ((ABS(ctx->fp_me_mv[ref].x - best_search_mv.x) <= ctx->md_pme_ctrls.post_fp_pme_to_me_mv_th &&
                 ABS(ctx->fp_me_mv[ref].y - best_search_mv.y) <= ctx->md_pme_ctrls.post_fp_pme_to_me_mv_th) ||
                pme_to_me_cost_dev >= ctx->md_pme_ctrls.post_fp_pme_to_me_cost_th) {
                ctx->valid_pme_mv[ref]       = 1;
                ctx->pme_res[ref].dist       = ctx->post_subpel_me_mv_cost[ref];
                ctx->best_pme_mv[ref].as_int = ctx->sub_me_mv[ref].as_int;
                continue;
            }
        }
        if (ctx->md_subpel_pme_ctrls.enabled) {
            post_subpel_pme_mv_cost = (uint32_t)md_subpel_search(
                SPEL_PME, pcs, ctx, ctx->md_subpel_pme_ctrls, ref, &best_search_mv);
        }
        ctx->best_pme_mv[ref].as_int = best_search_mv.as_int;
        ctx->valid_pme_mv[ref]       = 1;
        ctx->pme_res[ref].dist       = post_subpel_pme_mv_cost;
    }
    for (int ref = 0; ref < ctx->num_total_refs_md; ref++) {
        if (ctx->pme_res[ref].dist < ctx->md_pme_dist) {
            ctx->md_pme_dist = ctx->pme_res[ref].dist;
        }
    }
}

extern const uint8_t  svt_aom_eb_av1_var_offs[MAX_SB_SIZE];
static const uint16_t eb_av1_var_offs_hbd[MAX_SB_SIZE] = {
    512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512,
    512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512,
    512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512,
    512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512,
    512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512,
    512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512, 512};

// Detect blocks that whose chroma component is important (used as a detector for chroma TX shortcuts in reg. PD1)
// Update ctx->chroma_complexity accordingly
void chroma_complexity_check_pred(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_buffer,
                                  PictureBufferDesc* input_pic, BlockLocation* loc, uint8_t use_var) {
    if (ctx->chroma_complexity == COMPONENT_CHROMA) {
        return;
    }

    uint32_t               y_dist = 0, cb_dist = 0, cr_dist = 0;
    uint8_t                shift          = 0;
    const CHROMA_REF_INFO* cri            = &cand_buffer->cand->mbmi.chroma_ref_info;
    const BLOCK_SIZE       bsize_base     = cri->bsize_base;
    const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(bsize_base, 1, 1);
    const int              uv_w           = block_size_wide[plane_bsize_uv];
    const int              uv_h           = block_size_high[plane_bsize_uv];
    shift                                 = uv_h > 8 ? 2 : uv_h > 4 ? 1 : 0; // no shift for 4x4

    if (!ctx->hbd_md) {
        y_dist = svt_nxm_sad_kernel(input_pic->y_buffer + loc->input_origin_index,
                                    input_pic->y_stride << shift,
                                    cand_buffer->pred->y_buffer,
                                    cand_buffer->pred->y_stride << shift,
                                    uv_h >> shift,
                                    uv_w);
        // Only need to check Cb component if not already identified as complex
        if (ctx->chroma_complexity == COMPONENT_LUMA || ctx->chroma_complexity == COMPONENT_CHROMA_CR) {
            cb_dist = svt_nxm_sad_kernel(input_pic->u_buffer + loc->input_cb_origin_in_index,
                                         input_pic->u_stride << shift,
                                         cand_buffer->pred->u_buffer,
                                         cand_buffer->pred->u_stride << shift,
                                         uv_h >> shift,
                                         uv_w);
        }
        // Only need to check Cr component if not already identified as complex
        if (ctx->chroma_complexity == COMPONENT_LUMA || ctx->chroma_complexity == COMPONENT_CHROMA_CB) {
            cr_dist = svt_nxm_sad_kernel(input_pic->v_buffer + loc->input_cb_origin_in_index,
                                         input_pic->v_stride << shift,
                                         cand_buffer->pred->v_buffer,
                                         cand_buffer->pred->v_stride << shift,
                                         uv_h >> shift,
                                         uv_w);
        }

    } else {
        y_dist = sad_16b_kernel(((uint16_t*)input_pic->y_buffer) + loc->input_origin_index,
                                input_pic->y_stride << shift,
                                (uint16_t*)cand_buffer->pred->y_buffer,
                                cand_buffer->pred->y_stride << shift,
                                uv_h >> shift,
                                uv_w);
        // Only need to check Cb component if not already identified as complex
        if (ctx->chroma_complexity == COMPONENT_LUMA || ctx->chroma_complexity == COMPONENT_CHROMA_CR) {
            cb_dist = sad_16b_kernel(((uint16_t*)input_pic->u_buffer) + loc->input_cb_origin_in_index,
                                     input_pic->u_stride << shift,
                                     (uint16_t*)cand_buffer->pred->u_buffer,
                                     cand_buffer->pred->u_stride << shift,
                                     uv_h >> shift,
                                     uv_w);
        }
        // Only need to check Cr component if not already identified as complex
        if (ctx->chroma_complexity == COMPONENT_LUMA || ctx->chroma_complexity == COMPONENT_CHROMA_CB) {
            cr_dist = sad_16b_kernel(((uint16_t*)input_pic->v_buffer) + loc->input_cb_origin_in_index,
                                     input_pic->v_stride << shift,
                                     (uint16_t*)cand_buffer->pred->v_buffer,
                                     cand_buffer->pred->v_stride << shift,
                                     uv_h >> shift,
                                     uv_w);
        }
    }
    y_dist <<= 1;

    if (cb_dist > y_dist && cr_dist > y_dist) {
        ctx->chroma_complexity = COMPONENT_CHROMA;
    } else if (cb_dist > y_dist) {
        ctx->chroma_complexity = (ctx->chroma_complexity == COMPONENT_CHROMA_CR) ? COMPONENT_CHROMA
                                                                                 : COMPONENT_CHROMA_CB;
    } else if (cr_dist > y_dist) {
        ctx->chroma_complexity = (ctx->chroma_complexity == COMPONENT_CHROMA_CB) ? COMPONENT_CHROMA
                                                                                 : COMPONENT_CHROMA_CR;
    }

    if (cb_dist > y_dist || cr_dist > y_dist) {
        ctx->cfl_complexity = COMPONENT_CHROMA;
    }

    if (use_var) {
        const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[plane_bsize_uv];
        unsigned int            sse;
        unsigned int            var_cb;
        unsigned int            var_cr;
        if (ctx->hbd_md) {
            var_cb = fn_ptr->vf_hbd_10(
                CONVERT_TO_BYTEPTR(((uint16_t*)input_pic->u_buffer) + loc->input_cb_origin_in_index),
                input_pic->u_stride,
                CONVERT_TO_BYTEPTR(eb_av1_var_offs_hbd),
                0,
                &sse);
            var_cr = fn_ptr->vf_hbd_10(
                CONVERT_TO_BYTEPTR(((uint16_t*)input_pic->v_buffer) + loc->input_cb_origin_in_index),
                input_pic->v_stride,
                CONVERT_TO_BYTEPTR(eb_av1_var_offs_hbd),
                0,
                &sse);
        } else {
            var_cb = fn_ptr->vf(input_pic->u_buffer + loc->input_cb_origin_in_index,
                                input_pic->u_stride,
                                svt_aom_eb_av1_var_offs,
                                0,
                                &sse);
            var_cr = fn_ptr->vf(input_pic->v_buffer + loc->input_cb_origin_in_index,
                                input_pic->v_stride,
                                svt_aom_eb_av1_var_offs,
                                0,
                                &sse);
        }

        int block_var_cb = ROUND_POWER_OF_TWO(var_cb, num_pels_log2_lookup[plane_bsize_uv]);
        int block_var_cr = ROUND_POWER_OF_TWO(var_cr, num_pels_log2_lookup[plane_bsize_uv]);

        // th controls how safe the detector is (can be changed in the future, or made a parameter)
        uint16_t th = 150;
        if (block_var_cb > th && block_var_cr > th) {
            ctx->chroma_complexity = COMPONENT_CHROMA;
        } else if (block_var_cb > th) {
            ctx->chroma_complexity = (ctx->chroma_complexity == COMPONENT_CHROMA_CR) ? COMPONENT_CHROMA
                                                                                     : COMPONENT_CHROMA_CB;
        } else if (block_var_cr > th) {
            ctx->chroma_complexity = (ctx->chroma_complexity == COMPONENT_CHROMA_CB) ? COMPONENT_CHROMA
                                                                                     : COMPONENT_CHROMA_CR;
        }
        if (block_var_cb > ctx->cfl_ctrls.cplx_th || block_var_cr > ctx->cfl_ctrls.cplx_th) {
            ctx->cfl_complexity = COMPONENT_CHROMA;
        }
    }
}

// Reset the TXS costs tracked over the candidates of an MD stage: no budget until the first
// candidate of the stage is costed
static void init_txs_stage_history(ModeDecisionContext* ctx) {
    ctx->txs_best_full_cost = UINT64_MAX;
    // Reset whenever the search can run: the top-N pruning may be enabled by an MD stage only
    if (ctx->txs_ctrls.enabled) {
        svt_av2_init_top_tx_part_rd_inter(ctx->av2x, ctx->blk_geom->bsize);
    }
    if (ctx->txs_ctrls.intra_enabled) {
        for (int i = 0; i < TOP_TX_PART_COUNT; i++) {
            ctx->av2x->top_tx_part_rd[i] = INT64_MAX;
        }
    }
}

// Track the best full cost of the current MD stage
static INLINE void update_txs_best_full_cost(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf) {
    ctx->txs_best_full_cost = MIN(ctx->txs_best_full_cost, *cand_bf->full_cost);
}

// Fast TXS settings of the early MD stages, on top of the signals derived for the last stage
// Keep the more aggressive of the fast setting and the derived one, so that an early MD stage never
// searches more than the last stage. hi: higher is more aggressive. lo: lower is more aggressive,
// with 0 off
static INLINE uint8_t fast_txs_hi(uint8_t fast, uint8_t derived) {
    return MAX(fast, derived);
}

static INLINE uint8_t fast_txs_lo(uint8_t fast, uint8_t derived) {
    return derived ? MIN(fast, derived) : fast;
}

static INLINE void apply_fast_txs_settings(ModeDecisionContext* ctx) {
    TxsControls* ctrls = &ctx->mds_txs_ctrls;

    if (is_intra_class(ctx->target_class)) {
        const int8_t intra_level = ctx->txs_ctrls.early_mds_intra_level;
        if (intra_level < 0) {
            return;
        }
        if (intra_level == 0) {
            ctrls->intra_enabled = 0;
            return;
        }
        if (intra_level >= 1) {
            // Test the other TX partitions only if the NONE cost is among the 1 best
            ctrls->intra_prune_tx_part_rd_eval = fast_txs_lo(1, ctrls->intra_prune_tx_part_rd_eval);
        }
        if (intra_level >= 2) {
            // NONE/SPLIT/HORZ/VERT only
            ctrls->intra_disable_multiway_tx_part = fast_txs_hi(1, ctrls->intra_disable_multiway_tx_part);
        }
        if (intra_level >= 3) {
            // Skip the 4-way/5-way partitions unless HORZ/VERT is the best so far
            ctrls->intra_restrict_tx_partition_type_search = fast_txs_hi(
                2, ctrls->intra_restrict_tx_partition_type_search);
        }
        return;
    }

    const int8_t inter_level = ctx->txs_ctrls.early_mds_inter_level;
    if (inter_level < 0) {
        return;
    }
    // The eob of an early stage comes without RDOQ and without the TX type search: too weak a proxy
    // for an all-zero residual, so the NONE cap is left to the last stage
    ctrls->txb_split_cap = 0;
    if (inter_level == 0) {
        ctrls->enabled = 0;
        return;
    }
    if (inter_level >= 1) {
        // Exit once the NONE cost is above the best cost of the block, and skip the TX partitions
        // that split a flat direction
        ctrls->adaptive_tx_partition_type_search_idx = fast_txs_hi(5, ctrls->adaptive_tx_partition_type_search_idx);
        ctrls->prune_tx_part_stationarity            = fast_txs_lo(2, ctrls->prune_tx_part_stationarity);
    }
    if (inter_level >= 2) {
        // Test the other TX partitions only if the NONE cost is among the 1 best
        ctrls->prune_inter_tx_part_rd_eval = fast_txs_lo(1, ctrls->prune_inter_tx_part_rd_eval);
    }
    if (inter_level >= 3) {
        // Skip the 4-way/5-way partitions unless HORZ/VERT is the best so far
        ctrls->restrict_tx_partition_type_search = fast_txs_hi(2, ctrls->restrict_tx_partition_type_search);
    }
}

// Set the TXS signals of the current MD stage from the derived signals and the current block
static INLINE void set_mds_txs_ctrls(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    ctx->mds_txs_ctrls = ctx->txs_ctrls;

    // Use the largest TX size for blocks of 16x16 and smaller in inter frames
    const BLOCK_SIZE bsize = ctx->blk_geom->bsize;
    if (pcs->slice_type != I_SLICE && block_size_wide[bsize] <= 16 && block_size_high[bsize] <= 16) {
        if (ctx->mds_txs_ctrls.use_largest_tx_size_for_small_bsize) {
            ctx->mds_txs_ctrls.enabled = 0;
        }
        if (ctx->mds_txs_ctrls.intra_largest_tx_size_for_small_bsize) {
            ctx->mds_txs_ctrls.intra_enabled = 0;
        }
    }

    // The early MD stages run with the fast settings
    if (ctx->md_stage < MD_STAGE_3) {
        apply_fast_txs_settings(ctx);
    }
}

// No TXS in this MD stage. Zeroed, so that no shortcut of a previous stage is left behind
static INLINE void disable_mds_txs(ModeDecisionContext* ctx) {
    memset(&ctx->mds_txs_ctrls, 0, sizeof(ctx->mds_txs_ctrls));
}

static void md_stage_1(PictureControlSet* pcs, ModeDecisionContext* ctx, PictureBufferDesc* input_pic,
                       BlockLocation* loc) {
#if MDS0_3_ONLY
    assert(0 && "Shoudln't be in MDS1");
#endif
    ModeDecisionCandidateBuffer** cand_bf_ptr_array = &(ctx->cand_bf_ptr_array[0]);

    // Set MD Staging full_loop_core settings
    // MDS2 is the rough stage of the TX partition search
    disable_mds_txs(ctx);
    ctx->mds_do_txt    = false;
    ctx->mds_do_chroma = false;
    ctx->mds_do_ifs    = (ctx->ifs_ctrls.level == IFS_MDS1);
    ctx->mds_skip_opfl = pcs->ppcs->scs->opfl_ctrls.md_start_stage > MD_STAGE_1;
    ctx->mds_do_rdoq   = false;
    ctx->mds_do_tcq    = false;
    for (uint32_t cand_cnt = 0; cand_cnt < ctx->md_stage_1_count[ctx->target_class]; cand_cnt++) {
        const uint32_t               cand_bf_index = ctx->cand_buff_indices[ctx->target_class][cand_cnt];
        ModeDecisionCandidateBuffer* cand_bf       = cand_bf_ptr_array[cand_bf_index];
        av2_full_loop_core(pcs, ctx, cand_bf, input_pic, loc);
    }
}

static void md_stage_2(PictureControlSet* pcs, ModeDecisionContext* ctx, PictureBufferDesc* input_pic,
                       BlockLocation* loc) {
#if MDS0_3_ONLY
    assert(0 && "Shoudln't be in MDS2");
#endif
    ModeDecisionCandidateBuffer** cand_bf_ptr_array = &(ctx->cand_bf_ptr_array[0]);

    // If IFS is set to MDS1, but MDS1 is bypassed, perform IFS in MDS2 instead. Note if ctx->perform_mds1 is false, MDS2 is also skipped
    ctx->mds_do_ifs         = (ctx->ifs_ctrls.level == IFS_MDS2 ||
                               (ctx->ifs_ctrls.level == IFS_MDS1 && (!ctx->perform_mds1 || ctx->bypass_md_stage_1)));
    ctx->mds_skip_opfl      = pcs->ppcs->scs->opfl_ctrls.md_start_stage > MD_STAGE_2;
    // The rough stage of the TX partition search: inter only, with the multiway partitions
    // restricted. The costs it produces are what the post-MDS2 pruning ranks the candidates on
    set_mds_txs_ctrls(pcs, ctx);
    ctx->mds_txs_ctrls.intra_enabled = 0;
    ctx->mds_do_txt                  = false;
    ctx->mds_do_rdoq                 = false;
    ctx->mds_do_tcq                  = false;
    ctx->mds_do_chroma               = false;
    // Rough mode: restrict the multiway TX partitions
    ctx->mds_disable_multiway_tx_part = ctx->mds_txs_ctrls.disable_multiway_tx_part_in_rough_mode;
    // A candidate only needs to be recomputed if MDS2 uses a feature MDS1 did not
    const bool redo_inter = ctx->mds_do_ifs || ctx->mds_txs_ctrls.enabled;
    const bool redo_intra = ctx->mds_txs_ctrls.intra_enabled;
    for (uint32_t cand_cnt = 0; cand_cnt < ctx->md_stage_2_count[ctx->target_class]; cand_cnt++) {
        uint32_t                     cand_bf_idx = ctx->cand_buff_indices[ctx->target_class][cand_cnt];
        ModeDecisionCandidateBuffer* cand_bf     = cand_bf_ptr_array[cand_bf_idx];
        ModeDecisionCandidate*       cand        = cand_bf->cand;
        if (is_inter_mode(cand->mbmi.mode) ? !redo_inter : !redo_intra) {
            continue;
        }
        av2_full_loop_core(pcs, ctx, cand_bf, input_pic, loc);
        update_txs_best_full_cost(ctx, cand_bf);
    }
}

static void update_intra_chroma_mode(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                     ModeDecisionCandidateBuffer* cand_bf) {
    ModeDecisionCandidate* cand     = cand_bf->cand;
    const uint8_t          is_inter = (is_inter_mode(cand->mbmi.mode) || cand->block_mi.use_intrabc);
    if (!is_inter && ctx->has_uv) {
        const UvPredictionMode intra_chroma_mode = ctx->best_uv_mode[cand->block_mi.mode];
        const int32_t          angle_delta       = ctx->best_uv_angle[cand->block_mi.mode];

        if (cand->block_mi.uv_mode != intra_chroma_mode || cand->block_mi.angle_delta[PLANE_TYPE_UV] != angle_delta) {
            // Update intra_chroma_mode
            cand->block_mi.uv_mode                    = intra_chroma_mode;
            cand->block_mi.angle_delta[PLANE_TYPE_UV] = angle_delta;

            // Update transform_type_uv
            const TxSize tx_size_uv          = av1_get_max_uv_txsize(ctx->blk_geom->bsize, 1, 1);
            cand_bf->cand->transform_type_uv = svt_aom_get_intra_uv_tx_type(
                cand->block_mi.uv_mode, tx_size_uv, pcs->ppcs->frm_hdr.reduced_tx_set);

            // Update fast_chroma_rate
            cand_bf->fast_chroma_rate = svt_aom_get_intra_uv_fast_rate(pcs, ctx, cand_bf, 1);
        }
    }
}

// Point the candidate at a shared TX output set
static void set_cand_tx_set(ModeDecisionContext* ctx, ModeDecisionCandidateBuffer* cand_bf, uint32_t tx_set) {
    cand_bf->rec_coeff   = &ctx->cand_rec_coeff_pool.descs[tx_set];
    cand_bf->quant       = &ctx->cand_quant_pool.descs[tx_set];
    cand_bf->tx_type_map = ctx->cand_tx_type_maps + (size_t)tx_set * CAND_TX_TYPE_MAP_SIZE;
#if TEMP_NO_RECON
    cand_bf->recon = &ctx->cand_recon_pool.descs[tx_set];
#endif
}

static void md_stage_3(PictureControlSet* pcs, ModeDecisionContext* ctx, PictureBufferDesc* input_pic,
                       BlockLocation* loc, uint32_t cand_total_cnt) {
    ModeDecisionCandidateBuffer** cand_bf_ptr_array = &(ctx->cand_bf_ptr_array[0]);
    // If EncDec is bypassed, disable features affecting the TX that are usually disabled in EncDec
    if (ctx->bypass_encdec) {
        ctx->pf_ctrls.pf_shape       = DEFAULT_SHAPE;
        ctx->rdoq_ctrls.skip_uv      = 0;
        ctx->rdoq_ctrls.dct_dct_only = 0;
    }

    // If IFS is set to a previous MD stage, but that MD stage is bypassed, perform IFS in MDS3 instead
    ctx->mds_do_ifs         = (ctx->ifs_ctrls.level == IFS_MDS3 ||
                               (ctx->ifs_ctrls.level == IFS_MDS1 &&
                                (!ctx->perform_mds1 || (ctx->bypass_md_stage_1 && ctx->bypass_md_stage_2))) ||
                               (ctx->ifs_ctrls.level == IFS_MDS2 && (!ctx->perform_mds1 || ctx->bypass_md_stage_2)));
    ctx->mds_skip_opfl      = false;
    set_mds_txs_ctrls(pcs, ctx);
    ctx->mds_do_rdoq = svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) ? false : ctx->rdoq_ctrls.enabled;
    // TCQ is only used when RDOQ is enabled
    ctx->mds_do_tcq = ctx->mds_do_rdoq && ctx->tcq_ctrls.enabled;
    // Full TXS search: all TX partitions
    ctx->mds_disable_multiway_tx_part = 0;
    ctx->mds_do_chroma                = (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) ? true : false;
    // MRLS candidates come last, by increasing MDS1 cost, so the ones after a costly one are skipped
    const int16_t mrl_exit_th = ctx->mrls_ctrls.mds3_exit_th;
    bool          mrl_exit    = false;
    uint64_t      best_cost   = MAX_CU_COST;
    // Same ranking as svt_aom_product_full_mode_decision(): the first lowest full cost
    uint64_t tx_set_best_cost = UINT64_MAX;
    for (uint32_t cand_cnt = 0; cand_cnt < cand_total_cnt; cand_cnt++) {
        uint32_t                     cand_bf_index = ctx->best_candidate_index_array[cand_cnt];
        ModeDecisionCandidateBuffer* cand_bf       = cand_bf_ptr_array[cand_bf_index];
        const ModeDecisionCandidate* cand          = cand_bf->cand;
        if (mrl_exit && cand->cand_class == CAND_CLASS_5) {
            *(cand_bf->full_cost) = MAX_MODE_COST;
            continue;
        }
        ctx->mds_do_txt = svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) ? 0 : ctx->txt_ctrls.enabled;

        if (ctx->txt_ctrls.skip_tx_search_prev_no_coeff && cand_bf->prev_luma_no_coeff) {
            ctx->mds_do_txt = false;
        }

        // If independent chroma search was performed before the last MD stage, update the chroma data
        if (ctx->ind_uv_avail && ctx->uv_ctrls.ind_uv_last_mds) {
            update_intra_chroma_mode(pcs, ctx, cand_bf);
        }

        if (ctx->share_cand_tx_sets) {
            set_cand_tx_set(ctx, cand_bf, ctx->cand_tx_scratch_set);
        }
        av2_full_loop_core(pcs, ctx, cand_bf, input_pic, loc);
        // The new best keeps its TX outputs; the previous best's set becomes the scratch
        if (ctx->share_cand_tx_sets && *(cand_bf->full_cost) < tx_set_best_cost) {
            tx_set_best_cost         = *(cand_bf->full_cost);
            ctx->cand_tx_scratch_set = 1 - ctx->cand_tx_scratch_set;
        }
        update_txs_best_full_cost(ctx, cand_bf);
        if (mrl_exit_th >= 0) {
            if (cand->cand_class == CAND_CLASS_5 &&
                cost_dev_exceeds_th(*(cand_bf->full_cost), best_cost, mrl_exit_th)) {
                mrl_exit = true;
            }
            best_cost = MIN(best_cost, *(cand_bf->full_cost));
        }
    }
}

void svt_aom_move_blk_data(BlkStruct* src, EcBlkStruct* dst, AV2_COMMON* cm, int mi_row, int mi_col,
                           bool publish_tx_types) {
    svt_memcpy(dst->cctx_type, src->cctx_type, sizeof(src->cctx_type[0]) * MAX_TXB_COUNT_UV);
    svt_memcpy(dst->eob_per_tx, src->eob_per_tx, sizeof(src->eob_per_tx));
    // Publish the block's tx types into the frame map, which entropy coding reads through
    // xd->tx_type_map, as avm's update_state() does. The block copy is packed with stride = block
    // width in 4x4 units, the frame map with the mi stride.
    if (publish_tx_types) {
        const BLOCK_SIZE bsize   = src->mbmi.sb_type[PLANE_TYPE_Y];
        const int        tx_cols = mi_size_wide[bsize];
        const int        tx_rows = mi_size_high[bsize];
        TX_TYPE*         map     = cm->mi_params.tx_type_map + get_mi_grid_idx(&cm->mi_params, mi_row, mi_col);
        for (int tx_r = 0; tx_r < tx_rows; ++tx_r) {
            svt_memcpy(map + (size_t)tx_r * cm->mi_params.mi_stride,
                       src->tx_type_map + (size_t)tx_r * tx_cols,
                       (size_t)tx_cols * sizeof(*map));
        }
    }

    dst->qindex = src->qindex;

    memcpy(&dst->mbmi_ext_frame, &src->mbmi_ext_frame, sizeof(MB_MODE_INFO_EXT_FRAME));
    memcpy(dst->mbmi_ext_frame.warp_param_stack,
           src->mbmi_ext_frame.warp_param_stack,
           sizeof(dst->mbmi_ext_frame.warp_param_stack));
}

/*
Perform search for the best chroma mode (intra modes only). The search is performed only on the intra luma
modes that will be tested in MDS3 (plus DC is always tested). The search involves the following main parts:

1. Prepare all the chroma candidates to be tested
2. Perform prediction and the full loop (TX, quant, inv. quant)
3. Compute the full cost for the remaining candidates and select the best chroma mode (to be combined
   with luma modes in future MD stages).

*/
static void search_best_mds3_uv_mode(PictureControlSet* pcs, PictureBufferDesc* input_pic,
                                     uint32_t input_cb_origin_in_index, uint32_t input_cr_origin_in_index,
                                     uint32_t cu_chroma_origin_index, ModeDecisionContext* ctx,
                                     uint32_t full_cand_count) {
    PictureParentControlSet* ppcs        = pcs->ppcs;
    FrameHeader*             frm_hdr     = &ppcs->frm_hdr;
    uint32_t                 full_lambda = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];

    uint64_t coeff_rate[UV_PAETH_PRED + 1][(MAX_ANGLE_DELTA << 1) + 1];
    uint64_t distortion[UV_PAETH_PRED + 1][(MAX_ANGLE_DELTA << 1) + 1];

    ModeDecisionCandidate* cand_array              = ctx->fast_cand_array;
    uint32_t               start_fast_buffer_index = ppcs->max_can_count;
    uint32_t               start_full_buffer_index = ctx->max_nics;
    unsigned int           uv_mode_total_count     = start_fast_buffer_index;
    const CHROMA_REF_INFO* cri                     = &ctx->av2x->e_mbd.mi[0]->chroma_ref_info;
    const BLOCK_SIZE       bsize_base              = cri->bsize_base;
    const BLOCK_SIZE       plane_bsize_uv          = get_plane_block_size(bsize_base, 1, 1);
    const int              uv_w                    = block_size_wide[plane_bsize_uv];
    const int              uv_h                    = block_size_high[plane_bsize_uv];
    const TxSize           tx_size_uv              = av1_get_max_uv_txsize(bsize_base, 1, 1);

    ModeDecisionCandidateBuffer** cand_bf_ptr_array_base = ctx->cand_bf_ptr_array;
    ModeDecisionCandidateBuffer** cand_bf_ptr_array      = &(cand_bf_ptr_array_base[0]);

    uint8_t tested_uv_modes[UV_PAETH_PRED + 1][(MAX_ANGLE_DELTA << 1) + 1] = {{0}};
    // Prepare the candidates to test
    // The search will only be over the chroma modes that are to be tested in MDS3 plus UV_DC_PRED, which will always be tested
    for (uint32_t full_loop_cand_idx = 0; full_loop_cand_idx < full_cand_count + 1; ++full_loop_cand_idx) {
        ModeDecisionCandidateBuffer* full_cand_bf;
        ModeDecisionCandidate*       full_cand;

        if (full_loop_cand_idx < full_cand_count) {
            uint32_t full_cand_index = ctx->best_candidate_index_array[full_loop_cand_idx];
            full_cand_bf             = cand_bf_ptr_array[full_cand_index];
            full_cand                = full_cand_bf->cand;

            /* Don't consider candidate if it's inter. UV_DC_PRED will always be tested and will be injected automatically as the final
            candidate, so don't need to add it. */
            if (is_inter_mode(full_cand->mbmi.mode) || full_cand->block_mi.use_intrabc ||
                full_cand->block_mi.uv_mode == UV_DC_PRED) {
                continue;
            }

            // CFL is tested in MDS3, so the intra_chroma_mode should not be CFL at this stage
            assert(full_cand->block_mi.uv_mode != UV_CFL_PRED);
            // Don't add duplicate types
            if (tested_uv_modes[full_cand->block_mi.uv_mode]
                               [MAX_ANGLE_DELTA + full_cand->block_mi.angle_delta[PLANE_TYPE_UV]]) {
                continue;
            }

            tested_uv_modes[full_cand->block_mi.uv_mode]
                           [MAX_ANGLE_DELTA + full_cand->block_mi.angle_delta[PLANE_TYPE_UV]] = 1;

            // Inject all intra chroma modes for candidates that made it to MDS3. Set here instead of below for sanitizer
            cand_array[uv_mode_total_count].block_mi.uv_mode = full_cand->block_mi.uv_mode;
            cand_array[uv_mode_total_count].block_mi.angle_delta[PLANE_TYPE_UV] =
                full_cand->block_mi.angle_delta[PLANE_TYPE_UV];
        } else {
            // Always test DC, which is injected during the last pass
            assert(full_loop_cand_idx == full_cand_count);
            cand_array[uv_mode_total_count].block_mi.uv_mode                    = UV_DC_PRED;
            cand_array[uv_mode_total_count].block_mi.angle_delta[PLANE_TYPE_UV] = 0;
        }

        cand_array[uv_mode_total_count].block_mi.use_intrabc               = 0;
        cand_array[uv_mode_total_count].block_mi.angle_delta[PLANE_TYPE_Y] = 0;
        cand_array[uv_mode_total_count].block_mi.mode                      = SV1_DC_PRED;
        cand_array[uv_mode_total_count].block_mi.cfl_alpha_signs           = 0;
        cand_array[uv_mode_total_count].block_mi.cfl_alpha_idx             = 0;
        cand_array[uv_mode_total_count].transform_type[0]                  = MAKE_TX_TYPE_FROM_PRIMARY_TX_TYPE(DCT_DCT);
        memset(cand_array[uv_mode_total_count].cctx_type, CCTX_NONE, sizeof(cand_array[0].cctx_type));
        cand_array[uv_mode_total_count].block_mi.ref_frame[0]              = SV1_INTRA_FRAME;
        cand_array[uv_mode_total_count].block_mi.ref_frame[1]              = SV1_NONE_FRAME;
        cand_array[uv_mode_total_count].block_mi.motion_mode               = SV1_SIMPLE_TRANSLATION;
        cand_array[uv_mode_total_count].transform_type_uv                  = svt_aom_get_intra_uv_tx_type(
            cand_array[uv_mode_total_count].block_mi.uv_mode, tx_size_uv, frm_hdr->reduced_tx_set);
        if (svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) &&
            cand_array[uv_mode_total_count].transform_type_uv != DCT_DCT) {
            continue;
        }
        uv_mode_total_count++;
    }
    uv_mode_total_count = uv_mode_total_count - start_fast_buffer_index;

    disable_mds_txs(ctx);
    ctx->mds_do_rdoq        = true;
    ctx->mds_do_txt         = svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) ? 0 : ctx->txt_ctrls.enabled;
    ctx->uv_intra_comp_only = true;
    // This function is only for searching chroma, so it is expected that chroma is valid for this block
    assert(ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1);
    ctx->mds_do_chroma = true;

    // Perform full-loop search for all UV modes
    for (unsigned int uv_mode_count = 0; uv_mode_count < uv_mode_total_count; uv_mode_count++) {
        ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[uv_mode_count + start_full_buffer_index];
        ModeDecisionCandidate* cand = cand_bf->cand = &ctx->fast_cand_array[uv_mode_count + start_fast_buffer_index];

        product_prediction_fun_table[is_inter_mode(cand->mbmi.mode)](ctx->hbd_md, ctx, pcs, cand_bf);

        uint16_t cb_qindex                                       = ctx->qp_index;
        uint64_t cb_coeff_bits                                   = 0;
        uint64_t cr_coeff_bits                                   = 0;
        uint64_t cb_full_distortion[DIST_TOTAL][DIST_CALC_TOTAL] = {{0}};
        uint64_t cr_full_distortion[DIST_TOTAL][DIST_CALC_TOTAL] = {{0}};

        //Cb Residual
        svt_aom_residual_kernel(input_pic->u_buffer,
                                input_cb_origin_in_index,
                                input_pic->u_stride,
                                cand_bf->pred->u_buffer,
                                cu_chroma_origin_index,
                                cand_bf->pred->u_stride,
                                (int16_t*)cand_bf->residual->u_buffer,
                                cu_chroma_origin_index,
                                cand_bf->residual->u_stride,
                                ctx->hbd_md,
                                uv_w,
                                uv_h);

        //Cr Residual
        svt_aom_residual_kernel(input_pic->v_buffer,
                                input_cr_origin_in_index,
                                input_pic->v_stride,
                                cand_bf->pred->v_buffer,
                                cu_chroma_origin_index,
                                cand_bf->pred->v_stride,
                                (int16_t*)cand_bf->residual->v_buffer,
                                cu_chroma_origin_index,
                                cand_bf->residual->v_stride,
                                ctx->hbd_md,
                                uv_w,
                                uv_h);

        svt_aom_full_loop_uv(pcs,
                             ctx,
                             cand_bf,
                             input_pic,
                             COMPONENT_CHROMA,
                             cb_qindex,
                             cb_full_distortion,
                             cr_full_distortion,
                             &cb_coeff_bits,
                             &cr_coeff_bits,
                             1);

        coeff_rate[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]] =
            cb_coeff_bits + cr_coeff_bits;
        distortion[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]] =
            cb_full_distortion[DIST_SSD][DIST_CALC_RESIDUAL] + cr_full_distortion[DIST_SSD][DIST_CALC_RESIDUAL];

    } // End full loop

    // Loop over all available luma intra modes, then loop over all uv_modes to derive the best uv_mode for a given intra mode
    memset(tested_uv_modes, 0, (UV_PAETH_PRED + 1) * ((MAX_ANGLE_DELTA << 1) + 1) * sizeof(tested_uv_modes[0][0]));
    for (uint32_t full_loop_cand_idx = 0; full_loop_cand_idx < full_cand_count; ++full_loop_cand_idx) {
        ModeDecisionCandidateBuffer* full_cand_bf;
        ModeDecisionCandidate*       full_cand;

        uint32_t full_cand_index = ctx->best_candidate_index_array[full_loop_cand_idx];
        full_cand_bf             = cand_bf_ptr_array[full_cand_index];
        full_cand                = full_cand_bf->cand;
        /* Don't consider candidate if it's inter. UV_DC_PRED will always be tested and will be injected automatically as the final
        candidate, so don't need to add it. */
        if (is_inter_mode(full_cand->mbmi.mode) || full_cand->block_mi.use_intrabc) {
            continue;
        }

        // Don't need to re-check modes as cost will be the same.  Cost will only depend on luma intra mode, not angle delta,
        // so no need to repeat for different angle deltas
        if (tested_uv_modes[full_cand->block_mi.mode][0]) {
            continue;
        }

        tested_uv_modes[full_cand->block_mi.mode][0] = 1;

        PredictionMode intra_mode = full_cand->block_mi.mode;
        // uv mode loop
        ctx->best_uv_cost[intra_mode] = (uint64_t)~0;
        for (unsigned int uv_mode_count = 0; uv_mode_count < uv_mode_total_count; uv_mode_count++) {
            ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[uv_mode_count + start_full_buffer_index];
            ModeDecisionCandidate*       cand    = cand_bf->cand =
                &ctx->fast_cand_array[uv_mode_count + start_fast_buffer_index];

            // Update the luma intra mode, as it affects the chroma mode rate
            cand->block_mi.mode       = intra_mode;
            cand_bf->fast_chroma_rate = svt_aom_get_intra_uv_fast_rate(pcs, ctx, cand_bf, 0);

            const uint64_t rate =
                coeff_rate[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]] +
                cand_bf->fast_chroma_rate;

            const uint64_t uv_cost = RDCOST(
                full_lambda,
                rate,
                distortion[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]]);

            if (uv_cost < ctx->best_uv_cost[intra_mode]) {
                ctx->best_uv_mode[intra_mode]  = cand->block_mi.uv_mode;
                ctx->best_uv_angle[intra_mode] = cand->block_mi.angle_delta[PLANE_TYPE_UV];
                ctx->best_uv_cost[intra_mode]  = uv_cost;
            }
        }
    }

    ctx->ind_uv_avail = 1;
}

/*
Perform search for the best chroma mode (intra modes only).  The search involves
the following main parts:

1. Prepare all the chroma candidates to be tested
2. Perform compensation and compute the distortion for each candidate
3. Sort the candidates, and for the best n candidates, perform the full loop (TX, quant, inv. quant)
4. Compute the full cost for the remaining candidates and select the best chroma mode (to be combined
   with luma modes in future MD stages).

*/
static void search_best_independent_uv_mode(PictureControlSet* pcs, PictureBufferDesc* input_pic,
                                            uint32_t input_cb_origin_in_index, uint32_t input_cr_origin_in_index,
                                            uint32_t cu_chroma_origin_index, ModeDecisionContext* ctx) {
    PictureParentControlSet* ppcs              = pcs->ppcs;
    FrameHeader*             frm_hdr           = &ppcs->frm_hdr;
    uint32_t                 full_lambda       = ctx->rdmult[ctx->hbd_md ? SVT_10_BIT_MD : SVT_8_BIT_MD];
    const CHROMA_REF_INFO*   cri_uv            = &ctx->av2x->e_mbd.mi[0]->chroma_ref_info;
    const BLOCK_SIZE         bsize_base_uv     = cri_uv->bsize_base;
    const BLOCK_SIZE         plane_bsize_uv    = get_plane_block_size(bsize_base_uv, 1, 1);
    const TxSize             tx_size_uv        = av1_get_max_uv_txsize(bsize_base_uv, 1, 1);

    uint64_t coeff_rate[UV_PAETH_PRED + 1][(MAX_ANGLE_DELTA << 1) + 1];
    uint64_t distortion[UV_PAETH_PRED + 1][(MAX_ANGLE_DELTA << 1) + 1];

    ModeDecisionCandidate* cand_array              = ctx->fast_cand_array;
    uint32_t               start_fast_buffer_index = ppcs->max_can_count;
    uint32_t               start_full_buffer_index = ctx->max_nics;
    unsigned int           uv_mode_total_count     = start_fast_buffer_index;
    UvPredictionMode       uv_mode_end             = (UvPredictionMode)ctx->intra_ctrls.intra_mode_end;
    uint8_t                uv_mode_start           = UV_DC_PRED;
    bool      use_angle_delta = ctx->intra_ctrls.angular_pred_level ? av1_use_angle_delta(ctx->blk_geom->bsize) : 0;
    uint8_t   disable_angle_prediction                    = (ctx->intra_ctrls.angular_pred_level == 0);
    const int uv_angle_delta_shift                        = 1;
    uint8_t   directional_mode_skip_mask[SV1_INTRA_MODES] = {0};
    // For aggressive angular levels, don't test angular candidate for certain modes
    if (ctx->intra_ctrls.angular_pred_level >= 4) {
        for (uint8_t i = SV1_D45_PRED; i < SV1_INTRA_MODE_END; i++) {
            directional_mode_skip_mask[i] = 1;
        }
    }

    // Prepare chroma candidates to be tested
    for (UvPredictionMode uv_mode = uv_mode_start; uv_mode <= uv_mode_end; ++uv_mode) {
        // If mode is not directional, or is enabled directional mode, proceed with injection
        if (!av1_is_directional_mode((PredictionMode)uv_mode) ||
            (!disable_angle_prediction && directional_mode_skip_mask[(PredictionMode)uv_mode] == 0)) {
            int uv_angle_delta_candidate_count = (use_angle_delta && av1_is_directional_mode((PredictionMode)uv_mode) &&
                                                  ctx->intra_ctrls.angular_pred_level <= 2)
                ? 7
                : 1;

            for (int uv_angle_delta_counter = 0; uv_angle_delta_counter < uv_angle_delta_candidate_count;
                 ++uv_angle_delta_counter) {
                int32_t uv_angle_delta = CLIP(uv_angle_delta_shift *
                                                  (uv_angle_delta_candidate_count == 1 ? 0
                                                                                       : uv_angle_delta_counter -
                                                           (uv_angle_delta_candidate_count >> 1)),
                                              -MAX_ANGLE_DELTA,
                                              MAX_ANGLE_DELTA);
                if (ctx->intra_ctrls.angular_pred_level >= 2 &&
                    (uv_angle_delta == -1 || uv_angle_delta == 1 || uv_angle_delta == -2 || uv_angle_delta == 2)) {
                    continue;
                }
                cand_array[uv_mode_total_count].block_mi.use_intrabc                = 0;
                cand_array[uv_mode_total_count].block_mi.angle_delta[PLANE_TYPE_UV] = 0;
                cand_array[uv_mode_total_count].block_mi.mode                       = SV1_DC_PRED;
                cand_array[uv_mode_total_count].block_mi.uv_mode                    = uv_mode;
                cand_array[uv_mode_total_count].block_mi.angle_delta[PLANE_TYPE_UV] = uv_angle_delta;
                cand_array[uv_mode_total_count].block_mi.cfl_alpha_signs            = 0;
                cand_array[uv_mode_total_count].block_mi.cfl_alpha_idx              = 0;
                cand_array[uv_mode_total_count].transform_type[0]     = MAKE_TX_TYPE_FROM_PRIMARY_TX_TYPE(DCT_DCT);
                memset(cand_array[uv_mode_total_count].cctx_type, CCTX_NONE, sizeof(cand_array[0].cctx_type));
                cand_array[uv_mode_total_count].block_mi.ref_frame[0] = SV1_INTRA_FRAME;
                cand_array[uv_mode_total_count].block_mi.ref_frame[1] = SV1_NONE_FRAME;
                cand_array[uv_mode_total_count].block_mi.motion_mode  = SV1_SIMPLE_TRANSLATION;
                cand_array[uv_mode_total_count].transform_type_uv     = svt_aom_get_intra_uv_tx_type(
                    uv_mode, tx_size_uv, frm_hdr->reduced_tx_set);
                if (svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) &&
                    cand_array[uv_mode_total_count].transform_type_uv != DCT_DCT) {
                    continue;
                }
                uv_mode_total_count++;
            }
        }
    }
    uv_mode_total_count = uv_mode_total_count - start_fast_buffer_index;

    // Prepare fast-loop search settings
    disable_mds_txs(ctx);
    ctx->mds_do_rdoq        = true;
    ctx->mds_do_txt         = svt_av2_is_lossless_segment(pcs, ctx->blk_ptr->segment_id) ? 0 : ctx->txt_ctrls.enabled;
    ctx->uv_intra_comp_only = true;
    // This function is only for searching chroma, so it is expected that chroma is valid for this block
    assert(ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1);
    ctx->mds_do_chroma = true;

    // Perform fast-loop search for all candidates
    for (unsigned int uv_mode_count = 0; uv_mode_count < uv_mode_total_count; uv_mode_count++) {
        ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[uv_mode_count + start_full_buffer_index];
        cand_bf->cand                        = &ctx->fast_cand_array[uv_mode_count + start_fast_buffer_index];
        product_prediction_fun_table[is_inter_mode(cand_bf->cand->mbmi.mode)](ctx->hbd_md, ctx, pcs, cand_bf);
        uint32_t chroma_fast_distortion;
        if (!ctx->hbd_md) {
            const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[plane_bsize_uv];
            unsigned int            sse;
            uint8_t*                pred_cb = cand_bf->pred->u_buffer + cu_chroma_origin_index;
            uint8_t*                src_cb  = input_pic->u_buffer + input_cb_origin_in_index;
            chroma_fast_distortion = fn_ptr->vf(pred_cb, cand_bf->pred->u_stride, src_cb, input_pic->u_stride, &sse);

            uint8_t* pred_cr = cand_bf->pred->v_buffer + cu_chroma_origin_index;
            uint8_t* src_cr  = input_pic->v_buffer + input_cr_origin_in_index;
            chroma_fast_distortion += fn_ptr->vf(pred_cr, cand_bf->pred->v_stride, src_cr, input_pic->v_stride, &sse);
        } else {
            const AomVarianceFnPtr* fn_ptr = &svt_aom_mefn_ptr[plane_bsize_uv];
            unsigned int            sse;
            uint16_t*               pred_cb = ((uint16_t*)cand_bf->pred->u_buffer) + cu_chroma_origin_index;
            uint16_t*               src_cb  = ((uint16_t*)input_pic->u_buffer) + input_cb_origin_in_index;
            chroma_fast_distortion          = fn_ptr->vf_hbd_10(CONVERT_TO_BYTEPTR(pred_cb),
                                                                cand_bf->pred->u_stride,
                                                                CONVERT_TO_BYTEPTR(src_cb),
                                                                input_pic->u_stride,
                                                                &sse);

            uint16_t* pred_cr = ((uint16_t*)cand_bf->pred->v_buffer) + cu_chroma_origin_index;
            uint16_t* src_cr  = ((uint16_t*)input_pic->v_buffer) + input_cr_origin_in_index;
            chroma_fast_distortion += fn_ptr->vf_hbd_10(CONVERT_TO_BYTEPTR(pred_cr),
                                                        cand_bf->pred->v_stride,
                                                        CONVERT_TO_BYTEPTR(src_cr),
                                                        input_pic->v_stride,
                                                        &sse);
        }
        // Do not consider rate @ this stage
        *(cand_bf->fast_cost) = chroma_fast_distortion;
    }

    // Sort uv_mode candidates (in terms of distortion only)
    uint32_t* uv_cand_buff_indices;
    SVT_MALLOC_ARRAY_NO_CHECK(uv_cand_buff_indices, ctx->max_nics_uv);
    memset(uv_cand_buff_indices, 0xFF, ctx->max_nics_uv * sizeof(*uv_cand_buff_indices));

    sort_fast_cost_based_candidates(
        ctx,
        start_full_buffer_index,
        uv_mode_total_count, //how many cand buffers to sort. one of the buffers can have max cost.
        uv_cand_buff_indices);

    // Reset *(cand_bf->fast_cost)
    for (unsigned int uv_mode_count = 0; uv_mode_count < uv_mode_total_count; uv_mode_count++) {
        ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[uv_mode_count + start_full_buffer_index];
        *(cand_bf->fast_cost)                = MAX_CU_COST;
    }

    // Set number of UV candidates to be tested in the full loop
    unsigned int uv_mode_nfl_count = pcs->scs->allintra ? ppcs->is_highest_layer ? 16 : 32
        : pcs->slice_type == I_SLICE                    ? 64
        : !ppcs->is_highest_layer                       ? 32
                                                        : 16;
    uv_mode_nfl_count              = MAX(1, DIVIDE_AND_ROUND(uv_mode_nfl_count * ctx->uv_ctrls.uv_nic_scaling_num, 16));
    uv_mode_nfl_count              = MIN(uv_mode_nfl_count, uv_mode_total_count);
    uv_mode_nfl_count              = MAX(uv_mode_nfl_count, 1);
    // Always test UV_DC_PRED in the full loop
    unsigned int uv_mode_count = 0;
    for (; uv_mode_count < MIN(uv_mode_total_count, uv_mode_nfl_count); uv_mode_count++) {
        ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[uv_cand_buff_indices[uv_mode_count]];
        ModeDecisionCandidate*       cand    = cand_bf->cand =
            &ctx->fast_cand_array[uv_cand_buff_indices[uv_mode_count] - start_full_buffer_index +
                                  start_fast_buffer_index];
        if (cand->block_mi.uv_mode == UV_DC_PRED) {
            break;
        }
    }
    if (uv_mode_count == uv_mode_nfl_count) {
        // Add DC to be tested at fast loop
        uv_cand_buff_indices[uv_mode_nfl_count] = start_full_buffer_index; // DC candidate
        uv_mode_nfl_count += 1;
        assert(ctx->fast_cand_array[uv_cand_buff_indices[uv_mode_count] - start_full_buffer_index +
                                    start_fast_buffer_index]
                   .block_mi.uv_mode == UV_DC_PRED);
        // Re-check bounds of uv_mode_nfl_count
        uv_mode_nfl_count = MIN(uv_mode_nfl_count, uv_mode_total_count);
        uv_mode_nfl_count = MAX(uv_mode_nfl_count, 1);
    }
    // Full-loop search uv_mode
    for (uv_mode_count = 0; uv_mode_count < MIN(uv_mode_total_count, uv_mode_nfl_count); uv_mode_count++) {
        ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[uv_cand_buff_indices[uv_mode_count]];
        ModeDecisionCandidate*       cand    = cand_bf->cand =
            &ctx->fast_cand_array[uv_cand_buff_indices[uv_mode_count] - start_full_buffer_index +
                                  start_fast_buffer_index];
        uint16_t cb_qindex                                       = ctx->qp_index;
        uint64_t cb_coeff_bits                                   = 0;
        uint64_t cr_coeff_bits                                   = 0;
        uint64_t cb_full_distortion[DIST_TOTAL][DIST_CALC_TOTAL] = {{0}};
        uint64_t cr_full_distortion[DIST_TOTAL][DIST_CALC_TOTAL] = {{0}};

        //Cb Residual
        svt_aom_residual_kernel(input_pic->u_buffer,
                                input_cb_origin_in_index,
                                input_pic->u_stride,
                                cand_bf->pred->u_buffer,
                                cu_chroma_origin_index,
                                cand_bf->pred->u_stride,
                                (int16_t*)cand_bf->residual->u_buffer,
                                cu_chroma_origin_index,
                                cand_bf->residual->u_stride,
                                ctx->hbd_md,
                                block_size_wide[plane_bsize_uv],
                                block_size_high[plane_bsize_uv]);

        //Cr Residual
        svt_aom_residual_kernel(input_pic->v_buffer,
                                input_cr_origin_in_index,
                                input_pic->v_stride,
                                cand_bf->pred->v_buffer,
                                cu_chroma_origin_index,
                                cand_bf->pred->v_stride,
                                (int16_t*)cand_bf->residual->v_buffer,
                                cu_chroma_origin_index,
                                cand_bf->residual->v_stride,
                                ctx->hbd_md,
                                block_size_wide[plane_bsize_uv],
                                block_size_high[plane_bsize_uv]);
        svt_aom_full_loop_uv(pcs,
                             ctx,
                             cand_bf,
                             input_pic,
                             COMPONENT_CHROMA,
                             cb_qindex,
                             cb_full_distortion,
                             cr_full_distortion,
                             &cb_coeff_bits,
                             &cr_coeff_bits,
                             1);

        coeff_rate[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]] =
            cb_coeff_bits + cr_coeff_bits;
        distortion[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]] =
            cb_full_distortion[DIST_SSD][DIST_CALC_RESIDUAL] + cr_full_distortion[DIST_SSD][DIST_CALC_RESIDUAL];
    }

    // Loop over all intra modes, then loop over all uv_modes to derive the best uv_mode for a given intra mode (in term of rate)
    uint8_t intra_mode_end = ctx->intra_ctrls.intra_mode_end;
    // intra_mode loop (luma mode loop)
    for (PredictionMode intra_mode = SV1_DC_PRED; intra_mode <= intra_mode_end; ++intra_mode) {
        // If mode is not directional, or is enabled directional mode, proceed with injection
        if (av1_is_directional_mode(intra_mode) &&
            (disable_angle_prediction || directional_mode_skip_mask[intra_mode])) {
            continue;
        }

        // uv mode loop
        ctx->best_uv_cost[intra_mode] = (uint64_t)~0;
        for (uv_mode_count = 0; uv_mode_count < MIN(uv_mode_total_count, uv_mode_nfl_count); uv_mode_count++) {
            ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[uv_cand_buff_indices[uv_mode_count]];
            ModeDecisionCandidate* cand = &(ctx->fast_cand_array[uv_cand_buff_indices[uv_mode_count] -
                                                                 start_full_buffer_index + start_fast_buffer_index]);
            // Update the luma intra mode, as it affects the chroma mode rate
            cand->block_mi.mode       = intra_mode;
            cand_bf->fast_chroma_rate = svt_aom_get_intra_uv_fast_rate(pcs, ctx, cand_bf, 0);

            const uint64_t rate =
                coeff_rate[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]] +
                cand_bf->fast_chroma_rate;

            const uint64_t uv_cost = RDCOST(
                full_lambda,
                rate,
                distortion[cand->block_mi.uv_mode][MAX_ANGLE_DELTA + cand->block_mi.angle_delta[PLANE_TYPE_UV]]);

            if (uv_cost < ctx->best_uv_cost[intra_mode]) {
                ctx->best_uv_mode[intra_mode]  = cand->block_mi.uv_mode;
                ctx->best_uv_angle[intra_mode] = cand->block_mi.angle_delta[PLANE_TYPE_UV];
                ctx->best_uv_cost[intra_mode]  = uv_cost;
            }
        }
    }
    SVT_FREE_ARRAY(uv_cand_buff_indices);
    ctx->ind_uv_avail = 1;
}

// avm motion_mode_for_winner_cand: the deferred warp delta search, for the best MDS0 survivors only
static void warp_delta_winner_search(PictureControlSet* pcs, ModeDecisionContext* ctx, PictureBufferDesc* input_pic,
                                     BlockLocation* loc, uint64_t* best_md_stage_cost) {
    uint32_t winner_cnt = 0;
    bool     re_costed  = false;
    for (CandClass cidx = CAND_CLASS_1; cidx <= CAND_CLASS_2; cidx++) {
        bool class_re_costed = false;
        for (uint32_t i = 0; i < ctx->md_stage_1_count[cidx] && winner_cnt < ctx->wm_ctrls.max_winner_cands; i++) {
            ModeDecisionCandidateBuffer* cand_bf = ctx->cand_bf_ptr_array[ctx->cand_buff_indices[cidx][i]];
            if (!svt_aom_is_warp_delta_winner_cand(ctx, pcs, &cand_bf->cand->mbmi)) {
                continue;
            }
            winner_cnt++;
            if (!svt_aom_warp_delta_winner_search(pcs, ctx, cand_bf->cand)) {
                continue;
            }
            // Re-predict and re-cost with the searched model, without the MDS0 early-out
            const uint8_t  pruning_method_th  = ctx->mds0_ctrls.pruning_method_th;
            const uint16_t dist_to_cost_th    = ctx->mds0_ctrls.dist_to_cost_th;
            ctx->mds0_ctrls.pruning_method_th = 0;
            ctx->mds0_ctrls.dist_to_cost_th   = (uint16_t)~0;
            fast_loop_core(cand_bf, pcs, ctx, input_pic, loc);
            ctx->mds0_ctrls.pruning_method_th = pruning_method_th;
            ctx->mds0_ctrls.dist_to_cost_th   = dist_to_cost_th;
            class_re_costed                   = true;
        }
        if (!class_re_costed) {
            continue;
        }
        re_costed = true;
        // Re-sort the class by the updated MDS0 cost
        uint32_t* cand_buff = ctx->cand_buff_indices[cidx];
        for (uint32_t i = 1; i < ctx->md_stage_1_count[cidx]; i++) {
            const uint32_t idx = cand_buff[i];
            uint32_t       j   = i;
            while (j > 0 &&
                   *ctx->cand_bf_ptr_array[idx]->fast_cost < *ctx->cand_bf_ptr_array[cand_buff[j - 1]]->fast_cost) {
                cand_buff[j] = cand_buff[j - 1];
                j--;
            }
            cand_buff[j] = idx;
        }
    }
    if (!re_costed) {
        return;
    }
    // Update the MDS0 best, as a searched cand may now be the best (or no longer be)
    *best_md_stage_cost = (uint64_t)~0;
    for (CandClass cidx = CAND_CLASS_0; cidx < CAND_CLASS_TOTAL; cidx++) {
        if (ctx->md_stage_1_count[cidx] == 0) {
            continue;
        }
        const uint32_t best_idx = ctx->cand_buff_indices[cidx][0];
        if (*ctx->cand_bf_ptr_array[best_idx]->fast_cost < *best_md_stage_cost) {
            *best_md_stage_cost     = *ctx->cand_bf_ptr_array[best_idx]->fast_cost;
            ctx->mds0_best_idx      = best_idx;
            ctx->mds0_best_class_it = cidx;
        }
    }
}

// MDS1 class pruning TH: % deviation of the best MDS0 cost of a class from the best one, ~0 when OFF
static uint64_t get_mds1_class_th(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    const struct NicPruningCtrls* pruning_ctrls = &ctx->nic_ctrls.pruning_ctrls;
    if (pcs->slice_type == I_SLICE || pruning_ctrls->mds1_class_th == (uint64_t)~0) {
        return (uint64_t)~0;
    }
    uint32_t q_weight, q_weight_denom;
    svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.nic_pruning_qp_based_th_scaling,
                                            &q_weight,
                                            &q_weight_denom,
                                            pcs->ppcs->scs->static_config.qp,
                                            pcs->ppcs->scs->static_config.encoder_bit_depth);
    return DIVIDE_AND_ROUND(pruning_ctrls->mds1_class_th * q_weight, q_weight_denom);
}

// returns true if the MRLS candidates (CLASS_5) can be skipped: CLASS_0 is class pruned after MDS0, so would they be
static bool skip_mrl_class(PictureControlSet* pcs, ModeDecisionContext* ctx, uint64_t best_md_stage_cost) {
    const uint64_t th       = get_mds1_class_th(pcs, ctx);
    const uint64_t reg_cost = ctx->mds0_best_cost_per_class[CAND_CLASS_0];
    if (!ctx->mrls_ctrls.skip_if_reg_pruned || th == (uint64_t)~0 || !best_md_stage_cost || reg_cost == (uint64_t)~0 ||
        reg_cost <= best_md_stage_cost) {
        return false;
    }
    return th == 0 || ((reg_cost - best_md_stage_cost) * 100) / best_md_stage_cost >= th;
}

// Keep the first count candidates of CLASS_5 (sorted) that do not cost more than the last kept CLASS_0 one
static uint32_t mrl_rank_prune(ModeDecisionContext* ctx, uint32_t count, uint32_t reg_count, bool full_cost) {
    ModeDecisionCandidateBuffer**      cand_bf_arr = ctx->cand_bf_ptr_array;
    const ModeDecisionCandidateBuffer* reg_last    = cand_bf_arr[ctx->cand_buff_indices[CAND_CLASS_0][reg_count - 1]];
    const uint64_t                     reg_cost    = full_cost ? *reg_last->full_cost : *reg_last->fast_cost;
    uint32_t                           kept        = 0;
    while (kept < count) {
        const ModeDecisionCandidateBuffer* cand_bf = cand_bf_arr[ctx->cand_buff_indices[CAND_CLASS_5][kept]];
        if ((full_cost ? *cand_bf->full_cost : *cand_bf->fast_cost) > reg_cost) {
            break;
        }
        kept++;
    }
    return kept;
}

// Perform the NIC class pruning and candidate pruning after MSD0
static void post_mds0_nic_pruning(PictureControlSet* pcs, ModeDecisionContext* ctx, uint64_t best_md_stage_cost) {
    const struct NicPruningCtrls pruning_ctrls = ctx->nic_ctrls.pruning_ctrls;
    uint32_t                     q_weight, q_weight_denom;
    svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.nic_pruning_qp_based_th_scaling,
                                            &q_weight,
                                            &q_weight_denom,
                                            pcs->ppcs->scs->static_config.qp,
                                            pcs->ppcs->scs->static_config.encoder_bit_depth);
    uint64_t mds1_class_th            = get_mds1_class_th(pcs, ctx);
    uint8_t  mds1_band_cnt            = pruning_ctrls.mds1_band_cnt;
    uint16_t mds1_cand_th_rank_factor = pruning_ctrls.mds1_cand_th_rank_factor;

    uint64_t mds1_cand_base_th_intra = (pruning_ctrls.mds1_cand_base_th_intra == (uint64_t)~0)
        ? pruning_ctrls.mds1_cand_base_th_intra
        : DIVIDE_AND_ROUND(pruning_ctrls.mds1_cand_base_th_intra * q_weight, q_weight_denom);

    uint64_t                      mds1_cand_base_th_inter = (pruning_ctrls.mds1_cand_base_th_inter == (uint64_t)~0)
        ? pruning_ctrls.mds1_cand_base_th_inter
        : DIVIDE_AND_ROUND(pruning_ctrls.mds1_cand_base_th_inter * q_weight, q_weight_denom);
    ModeDecisionCandidateBuffer** cand_bf_arr             = ctx->cand_bf_ptr_array;
    for (CandClass cidx = CAND_CLASS_0; cidx < CAND_CLASS_TOTAL; cidx++) {
        const uint64_t mds1_cand_th = is_intra_class(cidx) ? mds1_cand_base_th_intra : mds1_cand_base_th_inter;
        // Inter frames: exempt CAND_CLASS_4 (IBC) from NIC pruning so it survives to full RD; its NIC budget caps the count.
        if (!(cidx == CAND_CLASS_4 && pcs->slice_type != I_SLICE && pcs->ppcs->av2_cm->features.allow_intrabc) &&
            (mds1_cand_th != (uint64_t)~0 || mds1_class_th != (uint64_t)~0) && ctx->md_stage_0_count[cidx] > 0 &&
            ctx->md_stage_1_count[cidx] > 0) {
            const uint32_t* cand_buff = ctx->cand_buff_indices[cidx];
            const uint64_t  best_cost = *cand_bf_arr[cand_buff[0]]->fast_cost;
            // inter class pruning
            if (best_cost && best_md_stage_cost && best_cost != best_md_stage_cost) {
                if (mds1_class_th == 0) {
                    ctx->md_stage_1_count[cidx] = 0;
                    continue;
                }
                uint64_t dev = ((best_cost - best_md_stage_cost) * 100) / best_md_stage_cost;
                if (dev) {
                    if (dev >= mds1_class_th) {
                        ctx->md_stage_1_count[cidx] = 0;
                        continue;
                    }
                    if (mds1_band_cnt >= 3 && ctx->md_stage_1_count[cidx] > 1) {
                        const uint8_t band_idx      = (uint8_t)(dev * (mds1_band_cnt - 1) / mds1_class_th);
                        ctx->md_stage_1_count[cidx] = DIVIDE_AND_ROUND(ctx->md_stage_1_count[cidx], band_idx + 1);
                    }
                }
            }
            // intra class pruning
            uint32_t cand_count = 1;
            if (best_cost) {
                while (cand_count < ctx->md_stage_1_count[cidx] &&
                       (*cand_bf_arr[cand_buff[cand_count]]->fast_cost - best_cost) * 100 / best_cost <
                           mds1_cand_th / (mds1_cand_th_rank_factor ? mds1_cand_th_rank_factor * cand_count : 1)) {
                    cand_count++;
                }
            }
            ctx->md_stage_1_count[cidx] = cand_count;
        }
        if (cidx == CAND_CLASS_5 && ctx->mrls_ctrls.rank_prune && ctx->md_stage_1_count[cidx] &&
            ctx->md_stage_1_count[CAND_CLASS_0]) {
            ctx->md_stage_1_count[cidx] = mrl_rank_prune(
                ctx, ctx->md_stage_1_count[cidx], ctx->md_stage_1_count[CAND_CLASS_0], false);
        }
        ctx->md_stage_1_total_count += ctx->md_stage_1_count[cidx];
    }

    // If enabled, skip MDS1 when we have only one candidate
    if (pruning_ctrls.enable_skipping_mds1 && ctx->md_stage_1_total_count == 1) {
        ctx->perform_mds1 = 0;
    }
}

// Perform the NIC class pruning and candidate pruning after MSD1
static void post_mds1_nic_pruning(PictureControlSet* pcs, ModeDecisionContext* ctx, uint64_t best_md_stage_cost) {
    const struct NicPruningCtrls pruning_ctrls = ctx->nic_ctrls.pruning_ctrls;

    uint32_t q_weight, q_weight_denom;
    svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.nic_pruning_qp_based_th_scaling,
                                            &q_weight,
                                            &q_weight_denom,
                                            pcs->ppcs->scs->static_config.qp,
                                            pcs->ppcs->scs->static_config.encoder_bit_depth);
    const uint64_t mds2_cand_th = (pruning_ctrls.mds2_cand_base_th == (uint64_t)~0)
        ? pruning_ctrls.mds2_cand_base_th
        : DIVIDE_AND_ROUND(pruning_ctrls.mds2_cand_base_th * q_weight, q_weight_denom);

    const uint64_t mds2_class_th        = (pcs->slice_type == I_SLICE || pruning_ctrls.mds2_class_th == (uint64_t)~0)
        ? (uint64_t)~0
        : DIVIDE_AND_ROUND(pruning_ctrls.mds2_class_th * q_weight, q_weight_denom);
    const uint8_t  mds2_band_cnt        = pruning_ctrls.mds2_band_cnt;
    const uint16_t mds2_relative_dev_th = pruning_ctrls.mds2_relative_dev_th;
    ModeDecisionCandidateBuffer** cand_bf_arr = ctx->cand_bf_ptr_array;
    for (CandClass cidx = CAND_CLASS_0; cidx < CAND_CLASS_TOTAL; cidx++) {
        // Inter frames: exempt CAND_CLASS_4 (IBC) from NIC pruning so it survives to full RD; its NIC budget caps the count.
        if (!(cidx == CAND_CLASS_4 && pcs->slice_type != I_SLICE && pcs->ppcs->av2_cm->features.allow_intrabc) &&
            (mds2_cand_th != (uint64_t)~0 || mds2_class_th != (uint64_t)~0) && ctx->md_stage_1_count[cidx] > 0 &&
            ctx->md_stage_2_count[cidx] > 0) {
            const uint32_t* cand_buff = ctx->cand_buff_indices[cidx];
            const uint64_t  best_cost = *cand_bf_arr[cand_buff[0]]->full_cost;

            // class pruning
            if (best_cost && best_md_stage_cost && best_cost != best_md_stage_cost) {
                if (mds2_class_th == 0) {
                    ctx->md_stage_2_count[cidx] = 0;
                    continue;
                }
                uint64_t dev = ((best_cost - best_md_stage_cost) * 100) / best_md_stage_cost;
                if (dev) {
                    if (dev >= mds2_class_th) {
                        ctx->md_stage_2_count[cidx] = 0;
                        continue;
                    }
                    if (mds2_band_cnt >= 3 && ctx->md_stage_2_count[cidx] > 1) {
                        uint8_t band_idx            = (uint8_t)(dev * (mds2_band_cnt - 1) / mds2_class_th);
                        ctx->md_stage_2_count[cidx] = DIVIDE_AND_ROUND(ctx->md_stage_2_count[cidx], band_idx + 1);
                    }
                }
            }
            // intra class pruning
            // candidate pruning
            if (ctx->md_stage_2_count[cidx] > 0) {
                uint32_t cand_count = 1;
                if (best_cost && cand_count < ctx->md_stage_2_count[cidx]) {
                    uint16_t mds2_cand_th_rank_factor = pruning_ctrls.mds2_cand_th_rank_factor;
                    // When enabled, modify the rank factor based on info from previous MD stages
                    if (mds2_cand_th_rank_factor) {
                        if (cidx != ctx->mds1_best_class_it) {
                            mds2_cand_th_rank_factor += 3;
                        } else if (ctx->mds0_best_idx == ctx->mds1_best_idx) {
                            mds2_cand_th_rank_factor += 2;
                        }
                    }
                    uint64_t dev      = (*cand_bf_arr[cand_buff[cand_count]]->full_cost - best_cost) * 100 / best_cost;
                    uint64_t prev_dev = dev;
                    while (
                        (!mds2_relative_dev_th || dev <= prev_dev + mds2_relative_dev_th) &&
                        (dev < mds2_cand_th / (mds2_cand_th_rank_factor ? mds2_cand_th_rank_factor * cand_count : 1))) {
                        cand_count++;
                        // Break out of loop if reached max cand_count to avoid accessing unallocated candidate buffer
                        if (cand_count >= ctx->md_stage_2_count[cidx]) {
                            break;
                        }
                        prev_dev = dev;
                        dev      = (*cand_bf_arr[cand_buff[cand_count]]->full_cost - best_cost) * 100 / best_cost;
                    }
                }
                ctx->md_stage_2_count[cidx] = cand_count;
            }
        }
        ctx->md_stage_2_total_count += ctx->md_stage_2_count[cidx];
    }
}

// Perform the NIC class pruning and candidate pruning after MSD2
static void post_mds2_nic_pruning(PictureControlSet* pcs, ModeDecisionContext* ctx, uint64_t best_md_stage_cost) {
    const struct NicPruningCtrls pruning_ctrls = ctx->nic_ctrls.pruning_ctrls;

    uint32_t q_weight, q_weight_denom;
    svt_aom_get_qp_based_th_scaling_factors(pcs->scs->qp_based_th_scaling_ctrls.nic_pruning_qp_based_th_scaling,
                                            &q_weight,
                                            &q_weight_denom,
                                            pcs->ppcs->scs->static_config.qp,
                                            pcs->ppcs->scs->static_config.encoder_bit_depth);
    const uint64_t mds3_cand_th = (pruning_ctrls.mds3_cand_base_th == (uint64_t)~0)
        ? pruning_ctrls.mds3_cand_base_th
        : DIVIDE_AND_ROUND(pruning_ctrls.mds3_cand_base_th * q_weight, q_weight_denom);

    uint64_t mds3_class_th = (pruning_ctrls.mds3_class_th == (uint64_t)~0)
        ? pruning_ctrls.mds3_class_th
        : DIVIDE_AND_ROUND(pruning_ctrls.mds3_class_th * q_weight, q_weight_denom);
    if (pcs->slice_type == I_SLICE && mds3_class_th != (uint64_t)~0) {
        mds3_class_th = MAX(25, mds3_class_th * pruning_ctrls.i_mds3_class_th_mult);
    }

    const uint8_t                 mds3_band_cnt = pruning_ctrls.mds3_band_cnt;
    ModeDecisionCandidateBuffer** cand_bf_arr   = ctx->cand_bf_ptr_array;
    ctx->md_stage_3_total_count                 = 0;
    for (CandClass cidx = CAND_CLASS_0; cidx < CAND_CLASS_TOTAL; cidx++) {
        // Inter frames: exempt CAND_CLASS_4 (IBC) from NIC pruning so it survives to full RD; its NIC budget caps the count.
        if (!(cidx == CAND_CLASS_4 && pcs->slice_type != I_SLICE && pcs->ppcs->av2_cm->features.allow_intrabc) &&
            (mds3_cand_th != (uint64_t)~0 || mds3_class_th != (uint64_t)~0) && ctx->md_stage_2_count[cidx] > 0 &&
            // Perform pruning with post-MDS2 THs to preserve the onion ring
            ctx->md_stage_3_count[cidx] > 0) {
            const uint32_t* cand_buff = ctx->cand_buff_indices[cidx];
            const uint64_t  best_cost = *cand_bf_arr[cand_buff[0]]->full_cost;

            // inter class pruning
            if (best_cost && best_md_stage_cost && best_cost != best_md_stage_cost) {
                if (mds3_class_th == 0) {
                    ctx->md_stage_3_count[cidx] = 0;
                    continue;
                }
                uint64_t dev = ((best_cost - best_md_stage_cost) * 100) / best_md_stage_cost;
                if (dev) {
                    if (dev >= mds3_class_th) {
                        ctx->md_stage_3_count[cidx] = 0;
                        continue;
                    }
                    if (mds3_band_cnt >= 3 && ctx->md_stage_3_count[cidx] > 1) {
                        const uint8_t band_idx      = (uint8_t)(dev * (mds3_band_cnt - 1) / mds3_class_th);
                        ctx->md_stage_3_count[cidx] = DIVIDE_AND_ROUND(ctx->md_stage_3_count[cidx], band_idx + 1);
                    }
                }
            }
            // intra class pruning
            uint32_t cand_count = 1;
            if (best_cost) {
                while (
                    cand_count < ctx->md_stage_3_count[cidx] &&
                    (((*cand_bf_arr[cand_buff[cand_count]]->full_cost - best_cost) * 100) / best_cost < mds3_cand_th)) {
                    cand_count++;
                }
            }
            ctx->md_stage_3_count[cidx] = cand_count;
        }
        if (cidx == CAND_CLASS_5 && ctx->mrls_ctrls.rank_prune && ctx->md_stage_3_count[cidx] &&
            ctx->md_stage_3_count[CAND_CLASS_0]) {
            ctx->md_stage_3_count[cidx] = mrl_rank_prune(
                ctx, ctx->md_stage_3_count[cidx], ctx->md_stage_3_count[CAND_CLASS_0], true);
        }
        ctx->md_stage_3_total_count += ctx->md_stage_3_count[cidx];
    }
}

#if !CONFIG_REMOVE_DIST_WTD_COMP
int svt_aom_get_comp_group_idx_context_enc(const MacroBlockD* xd);
#endif

// save the final recon samples to the blk_ptr neighbour arrays
static void save_recon_to_blk_na(PictureControlSet* pcs, ModeDecisionContext* ctx,
                                 ModeDecisionCandidateBuffer* cand_bf) {
    const BlockGeom* blk_geom       = ctx->blk_geom;
    const BLOCK_SIZE plane_bsize_uv = get_plane_block_size(cand_bf->cand->mbmi.chroma_ref_info.bsize_base, 1, 1);
    const int        uv_w           = block_size_wide[plane_bsize_uv];
    const int        uv_h           = block_size_high[plane_bsize_uv];
    //copy neigh recon data in blk_ptr
    PictureBufferDesc* recon_ptr       = cand_bf->recon;
    uint32_t           rec_luma_offset = 0;
    uint32_t           rec_cb_offset   = 0;
    uint32_t           rec_cr_offset   = 0;

    // If bypassing encdec, recon is stored in different buffer; need to update the buffer to copy from
    if (ctx->bypass_encdec) {
        // If using a fixed partition structure (only pred depth and no NSQ, can copy directly to final buffer
        // b/c no d1 or d2 decision
        if (ctx->fixed_partition) {
            svt_aom_get_recon_pic(pcs, &recon_ptr, ctx->hbd_md);
            rec_luma_offset                     = (ctx->blk_org_y) * recon_ptr->y_stride + (ctx->blk_org_x);
            const CHROMA_REF_INFO* cri          = &cand_bf->cand->mbmi.chroma_ref_info;
            uint32_t               chroma_org_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
            uint32_t               chroma_org_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
            rec_cb_offset = rec_cr_offset = ((chroma_org_x + (chroma_org_y)*recon_ptr->u_stride) >> 1);
        } else {
            recon_ptr       = ctx->blk_ptr->recon_tmp;
            rec_luma_offset = rec_cb_offset = rec_cr_offset = 0;
        }
    }
    // if using 8bit MD and bypassing encdec, need to save 8bit and 10bit recon
    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec && !ctx->hbd_md) {
        // copy 16bit recon
        if (ctx->fixed_partition) {
            svt_aom_get_recon_pic(pcs, &recon_ptr, 1);
        } else {
            recon_ptr = ctx->blk_ptr->recon_tmp;
        }
        uint16_t sz = sizeof(uint16_t);
        // Copy bottom row (used for intra pred of the below block)
        svt_memcpy(ctx->blk_ptr->neigh_top_recon_16bit[0],
                   recon_ptr->y_buffer + sz * (rec_luma_offset + (blk_geom->bheight - 1) * recon_ptr->y_stride),
                   sz * blk_geom->bwidth);

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_memcpy(ctx->blk_ptr->neigh_top_recon_16bit[1],
                       recon_ptr->u_buffer + sz * (rec_cb_offset + (uv_h - 1) * recon_ptr->u_stride),
                       sz * uv_w);

            svt_memcpy(ctx->blk_ptr->neigh_top_recon_16bit[2],
                       recon_ptr->v_buffer + sz * (rec_cr_offset + (uv_h - 1) * recon_ptr->v_stride),
                       sz * uv_w);
        }

        // Copy right column (used for intra pred of the right block)
        for (uint32_t j = 0; j < blk_geom->bheight; ++j) {
            ctx->blk_ptr->neigh_left_recon_16bit[0][j] =
                ((uint16_t*)recon_ptr->y_buffer)[rec_luma_offset + blk_geom->bwidth - 1 + j * recon_ptr->y_stride];
        }

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            for (uint32_t j = 0; j < (uint32_t)uv_h; ++j) {
                ctx->blk_ptr->neigh_left_recon_16bit[1][j] =
                    ((uint16_t*)recon_ptr->u_buffer)[rec_cb_offset + uv_w - 1 + j * recon_ptr->u_stride];
                ctx->blk_ptr->neigh_left_recon_16bit[2][j] =
                    ((uint16_t*)recon_ptr->v_buffer)[rec_cr_offset + uv_w - 1 + j * recon_ptr->v_stride];
            }
        }

        // Copy 8bit recon
        // 8bit recon must be stored in the pic buffers, because the blk_ptr->recon_tmp contains the 10bit recon
        svt_aom_get_recon_pic(pcs, &recon_ptr, 0);
        rec_luma_offset = (ctx->blk_org_y) * recon_ptr->y_stride + (ctx->blk_org_x);
        // Use the chroma reference group's own origin (chroma_ref_info) rather than rounding this
        // block's own origin - see comment above / in mode_decision.c's TEMP_NO_RECON commit block.
        const CHROMA_REF_INFO* cri          = &cand_bf->cand->mbmi.chroma_ref_info;
        uint32_t               chroma_org_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
        uint32_t               chroma_org_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
        rec_cb_offset = rec_cr_offset = ((chroma_org_x + (chroma_org_y)*recon_ptr->u_stride) >> 1);

        // Copy bottom row (used for intra pred of the below block)
        svt_memcpy(ctx->blk_ptr->neigh_top_recon[0],
                   recon_ptr->y_buffer + rec_luma_offset + (blk_geom->bheight - 1) * recon_ptr->y_stride,
                   blk_geom->bwidth);

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_memcpy(ctx->blk_ptr->neigh_top_recon[1],
                       recon_ptr->u_buffer + rec_cb_offset + (uv_h - 1) * recon_ptr->u_stride,
                       uv_w);
            svt_memcpy(ctx->blk_ptr->neigh_top_recon[2],
                       recon_ptr->v_buffer + rec_cr_offset + (uv_h - 1) * recon_ptr->v_stride,
                       uv_w);
        }

        // Copy right column (used for intra pred of the right block)
        for (uint32_t j = 0; j < blk_geom->bheight; ++j) {
            ctx->blk_ptr->neigh_left_recon[0][j] =
                recon_ptr->y_buffer[rec_luma_offset + blk_geom->bwidth - 1 + j * recon_ptr->y_stride];
        }

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            for (uint32_t j = 0; j < (uint32_t)uv_h; ++j) {
                ctx->blk_ptr->neigh_left_recon[1][j] =
                    recon_ptr->u_buffer[rec_cb_offset + uv_w - 1 + j * recon_ptr->u_stride];
                ctx->blk_ptr->neigh_left_recon[2][j] =
                    recon_ptr->v_buffer[rec_cr_offset + uv_w - 1 + j * recon_ptr->v_stride];
            }
        }
    } else if (!ctx->hbd_md) {
        // Copy 8bit recon
        // Copy bottom row (used for intra pred of the below block)
        svt_memcpy(ctx->blk_ptr->neigh_top_recon[0],
                   recon_ptr->y_buffer + rec_luma_offset + (blk_geom->bheight - 1) * recon_ptr->y_stride,
                   blk_geom->bwidth);

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_memcpy(ctx->blk_ptr->neigh_top_recon[1],
                       recon_ptr->u_buffer + rec_cb_offset + (uv_h - 1) * recon_ptr->u_stride,
                       uv_w);
            svt_memcpy(ctx->blk_ptr->neigh_top_recon[2],
                       recon_ptr->v_buffer + rec_cr_offset + (uv_h - 1) * recon_ptr->v_stride,
                       uv_w);
        }

        // Copy right column (used for intra pred of the right block)
        for (uint32_t j = 0; j < blk_geom->bheight; ++j) {
            ctx->blk_ptr->neigh_left_recon[0][j] =
                recon_ptr->y_buffer[rec_luma_offset + blk_geom->bwidth - 1 + j * recon_ptr->y_stride];
        }

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            for (uint32_t j = 0; j < (uint32_t)uv_h; ++j) {
                ctx->blk_ptr->neigh_left_recon[1][j] =
                    recon_ptr->u_buffer[rec_cb_offset + uv_w - 1 + j * recon_ptr->u_stride];
                ctx->blk_ptr->neigh_left_recon[2][j] =
                    recon_ptr->v_buffer[rec_cr_offset + uv_w - 1 + j * recon_ptr->v_stride];
            }
        }
    } else {
        // Copy 16bit recon
        uint16_t sz = sizeof(uint16_t);

        // Copy bottom row (used for intra pred of the below block)
        svt_memcpy(ctx->blk_ptr->neigh_top_recon_16bit[0],
                   recon_ptr->y_buffer + sz * (rec_luma_offset + (blk_geom->bheight - 1) * recon_ptr->y_stride),
                   sz * blk_geom->bwidth);

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            svt_memcpy(ctx->blk_ptr->neigh_top_recon_16bit[1],
                       recon_ptr->u_buffer + sz * (rec_cb_offset + (uv_h - 1) * recon_ptr->u_stride),
                       sz * uv_w);
            svt_memcpy(ctx->blk_ptr->neigh_top_recon_16bit[2],
                       recon_ptr->v_buffer + sz * (rec_cr_offset + (uv_h - 1) * recon_ptr->v_stride),
                       sz * uv_w);
        }

        // Copy right column (used for intra pred of the right block)
        for (uint32_t j = 0; j < blk_geom->bheight; ++j) {
            ctx->blk_ptr->neigh_left_recon_16bit[0][j] =
                ((uint16_t*)recon_ptr->y_buffer)[rec_luma_offset + blk_geom->bwidth - 1 + j * recon_ptr->y_stride];
        }

        if (ctx->has_uv && ctx->uv_ctrls.uv_mode <= CHROMA_MODE_1) {
            for (uint32_t j = 0; j < (uint32_t)uv_h; ++j) {
                ctx->blk_ptr->neigh_left_recon_16bit[1][j] =
                    ((uint16_t*)recon_ptr->u_buffer)[rec_cb_offset + uv_w - 1 + j * recon_ptr->u_stride];
                ctx->blk_ptr->neigh_left_recon_16bit[2][j] =
                    ((uint16_t*)recon_ptr->v_buffer)[rec_cr_offset + uv_w - 1 + j * recon_ptr->v_stride];
            }
        }
    } // END RECON COPIES
}

/*
 * Convert the recon picture from 16bit to 8bit when bypassing EncDec.
 */
static void convert_md_recon_16bit_to_8bit(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    PictureBufferDesc* recon_buffer_16bit;
    PictureBufferDesc* recon_buffer_8bit;
    uint32_t           pred_buf_x_offest_16bit;
    uint32_t           pred_buf_y_offest_16bit;
    uint32_t           pred_buf_x_offest_16bit_uv;
    uint32_t           pred_buf_y_offest_16bit_uv;

    const CHROMA_REF_INFO* cri            = &ctx->blk_ptr->mbmi.chroma_ref_info;
    const uint32_t         chroma_org_x   = cri->mi_col_chroma_base << MI_SIZE_LOG2;
    const uint32_t         chroma_org_y   = cri->mi_row_chroma_base << MI_SIZE_LOG2;
    const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(cri->bsize_base, 1, 1);
    const int              uv_w           = block_size_wide[plane_bsize_uv];
    const int              uv_h           = block_size_high[plane_bsize_uv];

    // 8bit recon must be stored under the pcs because the temp storage in the blk_ptr is used by the 16bit recon.
    // The 8bit recon picture is only needed temporarily to copy the pixels for intra prediction.
    svt_aom_get_recon_pic(pcs, &recon_buffer_8bit, 0);
    uint32_t pred_buf_x_offest_8bit    = ctx->blk_org_x;
    uint32_t pred_buf_y_offest_8bit    = ctx->blk_org_y;
    uint32_t pred_buf_x_offest_8bit_uv = chroma_org_x >> 1;
    uint32_t pred_buf_y_offest_8bit_uv = chroma_org_y >> 1;

    if (ctx->fixed_partition) {
        svt_aom_get_recon_pic(pcs, &recon_buffer_16bit, 1);
        pred_buf_x_offest_16bit    = ctx->blk_org_x;
        pred_buf_y_offest_16bit    = ctx->blk_org_y;
        pred_buf_x_offest_16bit_uv = chroma_org_x >> 1;
        pred_buf_y_offest_16bit_uv = chroma_org_y >> 1;
    } else {
        recon_buffer_16bit         = ctx->blk_ptr->recon_tmp;
        pred_buf_x_offest_16bit    = 0;
        pred_buf_y_offest_16bit    = 0;
        pred_buf_x_offest_16bit_uv = 0;
        pred_buf_y_offest_16bit_uv = 0;
    }

    // Y
    uint16_t* dst_16bit = (uint16_t*)(recon_buffer_16bit->y_buffer) + pred_buf_x_offest_16bit +
        (pred_buf_y_offest_16bit)*recon_buffer_16bit->y_stride;

    int32_t dst_stride_16bit = recon_buffer_16bit->y_stride;

    uint8_t* dst;
    int32_t  dst_stride;

    dst = recon_buffer_8bit->y_buffer + pred_buf_x_offest_8bit + (pred_buf_y_offest_8bit)*recon_buffer_8bit->y_stride;
    dst_stride = recon_buffer_8bit->y_stride;

    uint8_t* dst_nbit        = recon_buffer_8bit->y_buffer_bit_inc ? recon_buffer_8bit->y_buffer_bit_inc +
            pred_buf_x_offest_8bit + (pred_buf_y_offest_8bit)*recon_buffer_8bit->y_stride
                                                            : recon_buffer_8bit->y_buffer_bit_inc;
    int32_t  dst_nbit_stride = recon_buffer_8bit->y_stride_bit_inc;

    svt_aom_un_pack2d(dst_16bit,
                      dst_stride_16bit,
                      dst,
                      dst_stride,
                      dst_nbit,
                      dst_nbit_stride,
                      ctx->blk_geom->bwidth,
                      ctx->blk_geom->bheight);
    // CB
    dst_16bit = (uint16_t*)(recon_buffer_16bit->u_buffer) + pred_buf_x_offest_16bit_uv +
        (pred_buf_y_offest_16bit_uv)*recon_buffer_16bit->u_stride;
    dst_stride_16bit = recon_buffer_16bit->u_stride;

    dst = recon_buffer_8bit->u_buffer + pred_buf_x_offest_8bit_uv +
        (pred_buf_y_offest_8bit_uv)*recon_buffer_8bit->u_stride;
    dst_stride = recon_buffer_8bit->u_stride;

    dst_nbit = recon_buffer_8bit->u_buffer_bit_inc ? recon_buffer_8bit->u_buffer_bit_inc + pred_buf_x_offest_8bit_uv +
            (pred_buf_y_offest_8bit_uv)*recon_buffer_8bit->u_stride
                                                   : recon_buffer_8bit->u_buffer_bit_inc;
    dst_nbit_stride = recon_buffer_8bit->u_stride_bit_inc;

    svt_aom_un_pack2d(dst_16bit, dst_stride_16bit, dst, dst_stride, dst_nbit, dst_nbit_stride, uv_w, uv_h);

    // CR
    dst_16bit = (uint16_t*)(recon_buffer_16bit->v_buffer) +
        (pred_buf_x_offest_16bit_uv + (pred_buf_y_offest_16bit_uv)*recon_buffer_16bit->v_stride);
    dst_stride_16bit = recon_buffer_16bit->v_stride;

    dst = recon_buffer_8bit->v_buffer + pred_buf_x_offest_8bit_uv +
        (pred_buf_y_offest_8bit_uv)*recon_buffer_8bit->v_stride;
    dst_stride = recon_buffer_8bit->v_stride;

    dst_nbit = recon_buffer_8bit->v_buffer_bit_inc ? recon_buffer_8bit->v_buffer_bit_inc + pred_buf_x_offest_8bit_uv +
            (pred_buf_y_offest_8bit_uv)*recon_buffer_8bit->v_stride
                                                   : recon_buffer_8bit->v_buffer_bit_inc;
    dst_nbit_stride = recon_buffer_8bit->v_stride_bit_inc;

    svt_aom_un_pack2d(dst_16bit, dst_stride_16bit, dst, dst_stride, dst_nbit, dst_nbit_stride, uv_w, uv_h);
}

void svt2_generate_mvp_table(ModeDecisionContext* ctx, PictureControlSet* pcs) {
    //CHKN TODO Update function for  Global , WRL, Skip-mode, RefMV Bank, TMVP
    const AV2_COMMON* const cm = pcs->ppcs->av2_cm;
    MACROBLOCK* const       x  = ctx->av2x;
    MACROBLOCKD* const      xd = &x->e_mbd;

    //each blk takes a clean snapshot of the ref_mv_bank and warp_param_bank at the start of the block before being updated below
    ctx->blk_ptr->initial_ref_mv_bank     = xd->ref_mv_bank;
    ctx->blk_ptr->initial_warp_param_bank = xd->warp_param_bank;

    MB_MODE_INFO* mbmi = xd->mi[0];
    mbmi->mode         = NEWMV; //intentially to not triggering second_drl
    mbmi->skip_mode    = 0; //intentially to not form skip mode table.

    int is_tip = is_tip_allowed(cm, xd) ? 1 : 0;

    for (int ref_it = 0; ref_it < ctx->av2_tot_ref_frame_types + is_tip; ++ref_it) {
        MV_REFERENCE_FRAME ref_frame = (ref_it == ctx->av2_tot_ref_frame_types) ? TIP_FRAME
                                                                                : ctx->av2_ref_frame_type_arr[ref_it];

        av2_find_mv_refs(pcs->ppcs->av2_cm,
                         xd,
                         mbmi,
                         ref_frame,
                         xd->ref_mv_count,
                         xd->ref_mv_stack,
                         xd->weight,
                         NULL,
                         xd->global_mvs,
                         xd->warp_param_stack,
                         ref_frame < SINGLE_REF_FRAMES ? MAX_WARP_REF_CANDIDATES : 0,
                         xd->valid_num_warp_candidates);
        //TODO: CHKN generate WRL only when warp is ON.

        av2_find_mode_ctx(pcs->ppcs->av2_cm, xd, ctx->mode_context, ref_frame);
    }
}

double av2_convert_qindex_to_q(int qindex, avm_bit_depth_t bit_depth);

static void md_encode_block(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* const pc_tree,
                            PictureBufferDesc* input_pic) {
    ModeDecisionCandidateBuffer** cand_bf_ptr_array_base = ctx->cand_bf_ptr_array;
    ModeDecisionCandidateBuffer** cand_bf_ptr_array;
    const BlockGeom*              blk_geom = ctx->blk_geom;
    BlockLocation                 loc;
    loc.input_origin_index       = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);
    loc.input_cb_origin_in_index = ((ctx->round_origin_y >> 1)) * input_pic->u_stride + ((ctx->round_origin_x >> 1));
    BlkStruct* blk_ptr           = ctx->blk_ptr;
    cand_bf_ptr_array            = &(cand_bf_ptr_array_base[0]);
    ctx->blk_lambda_tuning       = pcs->ppcs->blk_lambda_tuning;
    ctx->tune_ssim_level         = SSIM_LVL_0;
    ctx->ref_costs_initialized   = 0;

    ctx->mrl_nbr_staged_hbd = -1;
    ctx->mrl_nbr_staged_lbd = false;
    // Blocks larger than 64 always predict luma per 64x64 TX unit in the window. 8-bit encodes (intra_win_luma8)
    // code the luma of every intra block at 8 bits (av2_full_loop_core()): they only read the 8-bit window.
    if (ctx->txs_ctrls.intra_enabled || coding_block_disallows_tx_partitioning(blk_geom->bsize)) {
        if (ctx->intra_win_luma8) {
            assert(!ctx->hbd_md);
            svt_aom_intra_win_stage_luma_lbd(ctx);
        } else {
            svt_aom_intra_win_stage_luma(ctx);
        }
    }

    if (pcs->ppcs->frm_hdr.segmentation_params.segmentation_enabled) {
        SuperBlock*    sb_ptr  = ctx->sb_ptr;
        const Position blk_org = {.x = ctx->blk_org_x - ctx->sb_origin_x, .y = ctx->blk_org_y - ctx->sb_origin_y};
        svt_aom_apply_segmentation_based_quantization(pcs, sb_ptr, blk_ptr, blk_geom->bsize, blk_org.x, blk_org.y);
    }
    //Get the new lambda for current block
    if (pcs->ppcs->blk_lambda_tuning) {
        svt_aom_set_tuned_blk_lambda(ctx, pcs);
    } else if (pcs->ppcs->scs->static_config.tune == TUNE_SSIM || pcs->ppcs->scs->static_config.tune == TUNE_IQ ||
               pcs->ppcs->scs->static_config.tune == TUNE_MS_SSIM) {
        int mi_row = ctx->blk_org_y / 4;
        int mi_col = ctx->blk_org_x / 4;
        aom_av1_set_ssim_rdmult(ctx, pcs, mi_row, mi_col);
    }

    derive_me_offsets(pcs->ppcs->scs, pcs, ctx);

    svt_aom_init_xd(pcs, ctx, pc_tree);
    av2_set_error_per_bit(&ctx->md_rate_est_ctx->mv_costs,
                          ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD]);
    ctx->md_rate_est_ctx->mv_costs.sadperbit =
        (int)(0.0836 * av2_convert_qindex_to_q(ctx->qp_index, (avm_bit_depth_t)ctx->encoder_bit_depth) + 2.4107);

    // Extended SDP: a block of an intra region has no inter candidates, so no use for the MV references, ME and PME
    // (but IntraBC reads the MV references of INTRA_FRAME)
    const bool intra_region_blk = !frame_is_intra_only(pcs->ppcs->av2_cm) && pc_tree->region_type == INTRA_REGION &&
        !ctx->md_allow_intrabc;
    if (!ctx->shut_fast_rate) {
        if (intra_region_blk) {
            // the MV bank snapshot and mode info of svt2_generate_mvp_table(), without the MV references
            MACROBLOCKD* const blk_xd        = &ctx->av2x->e_mbd;
            blk_ptr->initial_ref_mv_bank     = blk_xd->ref_mv_bank;
            blk_ptr->initial_warp_param_bank = blk_xd->warp_param_bank;
            blk_xd->mi[0]->mode              = NEWMV;
            blk_xd->mi[0]->skip_mode         = 0;
        } else {
            svt2_generate_mvp_table(ctx, pcs);
        }
    }
    product_coding_loop_init_fast_loop(pcs, ctx);

    ctx->ind_uv_avail = 0;
    // Search for the best independent intra chroma mode if search is enabled to be done before MDS0
    if (ctx->uv_ctrls.uv_mode == CHROMA_MODE_0 && !ctx->uv_ctrls.ind_uv_last_mds && ctx->has_uv) {
        // Set MD stage to 0 to avoid using TX shortcuts in chroma transform path that are
        // meant to be based on luma TX data, which is not available
        ctx->md_stage = MD_STAGE_0;
        search_best_independent_uv_mode(
            pcs, input_pic, loc.input_cb_origin_in_index, loc.input_cb_origin_in_index, 0, ctx);
    }
    // the ME / PME distortions are only read by the MDS0 pruning method (and the IntraBC gate)
    const bool skip_me = intra_region_blk &&
        (ctx->mds0_ctrls.pruning_method_th == 0 || ctx->mds0_ctrls.pruning_method_th == (uint8_t)~0);
    if (skip_me) {
        ctx->md_me_dist  = (uint32_t)~0;
        ctx->md_pme_dist = (uint32_t)~0;
    }
    if (pcs->slice_type != I_SLICE && !skip_me) {
        ctx->updated_enable_pme = ctx->md_pme_ctrls.enabled;

        // Read MVPs (rounded-up to the closest integer) for use in predictive_me_search() and/or perform_md_reference_pruning()
        if (ctx->updated_enable_pme || ctx->ref_pruning_ctrls.enabled) {
            build_single_ref_mvp_array(pcs, ctx);
        }
        // Read and (if needed) perform 1/8 Pel ME MVs refinement
        read_refine_me_mvs(pcs, ctx);

        ctx->md_pme_dist = (uint32_t)~0;
        for (int ref = 0; ref < ctx->num_total_refs_md; ref++) {
            ctx->pme_res[ref].dist = (uint32_t)~0;
        }
        // Perform md reference pruning
        if (ctx->ref_pruning_ctrls.enabled) {
            perform_md_reference_pruning(pcs, ctx);
        }
        // Perform ME search around the best MVP
        if (ctx->updated_enable_pme) {
            pme_search(pcs, ctx, input_pic);
        }
    }
    uint32_t fast_candidate_total_count;
    ctx->md_stage = MD_STAGE_0;
    generate_md_stage_0_cand(pcs, ctx, pc_tree, &fast_candidate_total_count);
    CandClass cand_class_it;
    uint32_t  buffer_start_idx = 0;
    uint32_t  buffer_count_for_curr_class;
    uint32_t  buffer_total_count = 0;
    ctx->md_stage_1_total_count  = 0;
    ctx->md_stage_2_total_count  = 0;
    ctx->md_stage_3_total_count  = 0;
    // Derive NIC(s)
    set_md_stage_counts(pcs, ctx);
    uint64_t best_md_stage_cost = (uint64_t)~0;
    ctx->mds0_best_idx          = 0;
    ctx->mds0_best_class_it     = 0;
    ctx->mds1_best_idx          = 0;
    ctx->mds1_best_class_it     = 0;
    ctx->perform_mds1           = 1;
    ctx->use_tx_shortcuts_mds3  = 0;
    for (cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        ctx->mds0_best_cost_per_class[cand_class_it] = (uint64_t)~0;
    }
    ctx->mds0_best_cost        = (uint64_t)~0;
    ctx->mds0_best_intra_dist  = UINT64_MAX;
    ctx->mds0_best_inter_dist  = UINT64_MAX;
    ctx->mds0_best_class       = 0;
    ctx->mds0_best_class0_cost = (uint64_t)~0;
    ctx->mds0_reg_intra_cutoff = (uint64_t)~0;
    for (cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        if (cand_class_it == CAND_CLASS_5 && ctx->mrls_ctrls.enabled) {
            if (skip_mrl_class(pcs, ctx, best_md_stage_cost)) {
                ctx->md_stage_1_count[cand_class_it] = 0;
            } else {
                inject_pruned_mrl_candidates(pcs, ctx, &fast_candidate_total_count);
            }
        }
        //number of next level candidates could not exceed number of curr level candidates
        ctx->md_stage_1_count[cand_class_it] = MIN(ctx->md_stage_0_count[cand_class_it],
                                                   ctx->md_stage_1_count[cand_class_it]);

        if (ctx->md_stage_0_count[cand_class_it] > 0 && ctx->md_stage_1_count[cand_class_it] > 0) {
            buffer_count_for_curr_class = ctx->md_stage_1_count[cand_class_it] + 1;
            buffer_total_count += buffer_count_for_curr_class;
            svt_aom_assert_err(buffer_total_count <= ctx->max_nics, "not enough cand buffers");
            //Input: md_stage_0_count[cand_class_it]  Output:  md_stage_1_count[cand_class_it]
            ctx->target_class = cand_class_it;
            md_stage_0(pcs,
                       ctx,
                       cand_bf_ptr_array_base,
                       ctx->fast_cand_array,
                       fast_candidate_total_count,
                       input_pic,
                       &loc,
                       buffer_start_idx,
                       buffer_count_for_curr_class);
            //Sort:  md_stage_1_count[cand_class_it]
            uint32_t* cand_buff_indices = ctx->cand_buff_indices[cand_class_it];
            if (ctx->md_stage_1_count[cand_class_it] == 1) {
                cand_buff_indices[0] = *(cand_bf_ptr_array[buffer_start_idx]->fast_cost) <
                        *(cand_bf_ptr_array[buffer_start_idx + 1]->fast_cost)
                    ? buffer_start_idx
                    : buffer_start_idx + 1;
            } else {
                sort_fast_cost_based_candidates(
                    ctx,
                    buffer_start_idx,
                    ctx->md_stage_1_count[cand_class_it] +
                        1, // # cands to sort. buffer_count_for_curr_class may be wrong when multiple iterations used at MDS0
                    ctx->cand_buff_indices[cand_class_it]);
            }

            if (cand_class_it == CAND_CLASS_0) {
                ctx->mds0_reg_intra_cutoff = *(
                    ctx->cand_bf_ptr_array[cand_buff_indices[ctx->md_stage_1_count[CAND_CLASS_0] - 1]]->fast_cost);
                if (ctx->mrls_ctrls.mode_survived) {
                    memset(ctx->mrl0_mode_survived, 0, sizeof(ctx->mrl0_mode_survived));
                    for (uint32_t i = 0; i < ctx->md_stage_1_count[CAND_CLASS_0]; i++) {
                        const ModeDecisionCandidate* reg = ctx->cand_bf_ptr_array[cand_buff_indices[i]]->cand;
                        if (!reg->mbmi.use_intra_dip && av2_is_directional_mode(reg->mbmi.mode)) {
                            ctx->mrl0_mode_survived[reg->mbmi.mode] = true;
                        }
                    }
                }
            }
            if (*(ctx->cand_bf_ptr_array[cand_buff_indices[0]]->fast_cost) < best_md_stage_cost) {
                best_md_stage_cost      = *(ctx->cand_bf_ptr_array[cand_buff_indices[0]]->fast_cost);
                ctx->mds0_best_idx      = cand_buff_indices[0];
                ctx->mds0_best_class_it = cand_class_it;
            }

            buffer_start_idx += buffer_count_for_curr_class; //for next iteration.
        }
    }

    post_mds0_nic_pruning(pcs, ctx, best_md_stage_cost);
    if (ctx->wm_ctrls.six_param_winner_min_pyr || ctx->wm_ctrls.four_param_winner_min_pyr) {
        warp_delta_winner_search(pcs, ctx, input_pic, &loc, &best_md_stage_cost);
    }

    // 1st Full-Loop
    assert(IMPLIES(!ctx->perform_mds1, ctx->md_stage_1_total_count == 1));
    // If MDS1 is bypassed, don't update the best MD stage cost because the cost will be used in
    // the post-mds1 pruning, which relies on the cost.  Pruning is done on the full_cost, but if
    // MDS1 is bypassed the full_cost will be set to the fast_cost in MDS0.
    if (ctx->bypass_md_stage_1 == false) {
        best_md_stage_cost = (uint64_t)~0;
    }
    ctx->md_stage = MD_STAGE_1;
    init_txs_stage_history(ctx);
    for (cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        //number of next level candidates could not exceed number of curr level candidates
        ctx->md_stage_2_count[cand_class_it] = MIN(ctx->md_stage_1_count[cand_class_it],
                                                   ctx->md_stage_2_count[cand_class_it]);
        if (ctx->perform_mds1) {
            if (ctx->bypass_md_stage_1 == false && ctx->md_stage_1_count[cand_class_it] > 0 &&
                ctx->md_stage_2_count[cand_class_it] > 0) {
                ctx->target_class = cand_class_it;
                md_stage_1(pcs, ctx, input_pic, &loc);

                // Sort the candidates of the target class based on the 1st full loop cost

                //sort the new set of candidates
                if (ctx->md_stage_1_count[cand_class_it]) {
                    sort_full_cost_based_candidates(
                        ctx, ctx->md_stage_1_count[cand_class_it], ctx->cand_buff_indices[cand_class_it]);
                }
                uint32_t* cand_buff_indices = ctx->cand_buff_indices[cand_class_it];
                if (*(ctx->cand_bf_ptr_array[cand_buff_indices[0]]->full_cost) < best_md_stage_cost) {
                    best_md_stage_cost      = *(ctx->cand_bf_ptr_array[cand_buff_indices[0]]->full_cost);
                    ctx->mds1_best_idx      = cand_buff_indices[0];
                    ctx->mds1_best_class_it = cand_class_it;
                }
            }
        } else {
            ctx->mds1_best_idx      = ctx->mds0_best_idx;
            ctx->mds1_best_class_it = ctx->mds0_best_class_it;
        }
    }
    if (ctx->perform_mds1) {
        post_mds1_nic_pruning(pcs, ctx, best_md_stage_cost);
    }
    // 2nd Full-Loop
    ctx->md_stage = MD_STAGE_2;
    init_txs_stage_history(ctx);
    // If MDS2 is bypassed, don't update the best MD stage cost because the cost will be used in
    // the post-mds2 pruning, which relies on the cost.  Pruning is done on the full_cost, which
    // is available from MDS1 even in MDS2 is bypassed.
    if (ctx->bypass_md_stage_2 == false) {
        best_md_stage_cost = (uint64_t)~0;
    }
    for (cand_class_it = CAND_CLASS_0; cand_class_it < CAND_CLASS_TOTAL; cand_class_it++) {
        //number of next level candidates could not exceed number of curr level candidates
        ctx->md_stage_3_count[cand_class_it] = MIN(ctx->md_stage_2_count[cand_class_it],
                                                   ctx->md_stage_3_count[cand_class_it]);
        // Perform mds1 may be true when there is one candidate after MDS0, in which case, we should skip directly
        // to the final MD stage. The variable was named when MDS2 was not available.
        if (ctx->perform_mds1) {
            if (ctx->bypass_md_stage_2 == false && ctx->md_stage_2_count[cand_class_it] > 0 &&
                ctx->md_stage_3_count[cand_class_it] > 0) {
                ctx->target_class = cand_class_it;

                md_stage_2(pcs, ctx, input_pic, &loc);
                // Sort the candidates of the target class based on the 1st full loop cost

                //sort the new set of candidates
                if (ctx->md_stage_2_count[cand_class_it]) {
                    sort_full_cost_based_candidates(
                        ctx, ctx->md_stage_2_count[cand_class_it], ctx->cand_buff_indices[cand_class_it]);
                }

                uint32_t* cand_buff_indices = ctx->cand_buff_indices[cand_class_it];
                best_md_stage_cost          = MIN((*(ctx->cand_bf_ptr_array[cand_buff_indices[0]]->full_cost)),
                                                  best_md_stage_cost);
            }
        }
    }

    if (ctx->perform_mds1) {
        post_mds2_nic_pruning(pcs, ctx, best_md_stage_cost);
        construct_best_sorted_arrays_md_stage_3(ctx, ctx->best_candidate_index_array);
    } else {
        ctx->md_stage_3_total_count        = 1;
        ctx->best_candidate_index_array[0] = ctx->cand_buff_indices[ctx->mds1_best_class_it][0];
    }
    assert(ctx->md_stage_3_total_count > 0);

    // Search the best independent intra chroma mode if search is to be performed before the last MD stage
    // and if the search is allowed (if there are intra candidates remaining or based on speed features).
    if (ctx->uv_ctrls.uv_mode == CHROMA_MODE_0 && ctx->uv_ctrls.ind_uv_last_mds && ctx->has_uv &&
        perform_ind_uv_search_last_mds(ctx, cand_bf_ptr_array, ctx->best_candidate_index_array)) {
        if (ctx->uv_ctrls.ind_uv_last_mds == 2) {
            search_best_mds3_uv_mode(pcs,
                                     input_pic,
                                     loc.input_cb_origin_in_index,
                                     loc.input_cb_origin_in_index,
                                     0,
                                     ctx,
                                     ctx->md_stage_3_total_count);
        } else {
            search_best_independent_uv_mode(
                pcs, input_pic, loc.input_cb_origin_in_index, loc.input_cb_origin_in_index, 0, ctx);
        }
    }

    const uint8_t org_hbd          = ctx->hbd_md;
    const uint8_t perform_md_recon = svt_aom_do_md_recon(pcs->ppcs, ctx);

    // For 10bit content, when recon is not needed, hbd_md can stay =0,
    // and the 8bit prediction is used to produce the residual (with 8bit source).
    // When recon is needed, the prediction must be re-done in 10bit,
    // and the residual will be generated with the 10bit pred and 10bit source

    // Using the 8bit residual for the TX will cause different streams compared to using the 10bit residual.
    // To generate the same streams, compute the 10bit prediction before computing the recon

    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec && !ctx->hbd_md && perform_md_recon) {
        ctx->hbd_md             = 2;
        ctx->need_hbd_comp_mds3 = 1;
        // Set the new input picture and offsets
        input_pic                    = pcs->input_frame16bit;
        loc.input_cb_origin_in_index = ((ctx->round_origin_y >> 1)) * input_pic->u_stride +
            ((ctx->round_origin_x >> 1));
        loc.input_origin_index = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);
    }
    // 3rd Full-Loop
    ctx->md_stage        = MD_STAGE_3;
    ctx->tune_ssim_level = ((pcs->scs->static_config.tune == TUNE_SSIM || pcs->scs->static_config.tune == TUNE_IQ) &&
                            pcs->slice_type != I_SLICE)
        ? SSIM_LVL_3
        : SSIM_LVL_0;

    //if(pcs->picture_number==2  && ctx->blk_geom->bsize == BLOCK_16X16/*&& ctx->blk_org_x==56 && ctx->blk_org_y==200*/){
    //    SVT_LOG("");
    //}

    // MDS3 adds the chroma cost, so the MDS2 best cost is a lower bound for MDS3, not an upper
    // bound: it cannot seed the TXS budget
    init_txs_stage_history(ctx);
    md_stage_3(pcs, ctx, input_pic, &loc, ctx->md_stage_3_total_count);

    // Full Mode Decision (choose the best mode)
    uint32_t candidate_index = svt_aom_product_full_mode_decision(
        pcs, ctx, cand_bf_ptr_array, ctx->md_stage_3_total_count, ctx->best_candidate_index_array);
    ModeDecisionCandidateBuffer* cand_bf = cand_bf_ptr_array[candidate_index];
    blk_ptr->mds0_intra_dist             = ctx->mds0_best_intra_dist;
    blk_ptr->mds0_inter_dist             = ctx->mds0_best_inter_dist;
    // The winner holds the best TX output set
    assert(!ctx->share_cand_tx_sets || cand_bf->quant == &ctx->cand_quant_pool.descs[1 - ctx->cand_tx_scratch_set]);
#if !TEMP_NO_RECON
    //perform inverse transform recon when needed
    //if (perform_md_recon) {
    //    av1_perform_inverse_transform_recon(pcs, ctx, cand_bf, ctx->blk_geom);
    //}
#endif
    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec && !org_hbd && ctx->hbd_md) {
        if (!ctx->skip_intra || ctx->inter_intra_comp_ctrls.enabled) {
            convert_md_recon_16bit_to_8bit(pcs, ctx);
        }
        ctx->hbd_md             = 0;
        ctx->need_hbd_comp_mds3 = 0;
    }

    if (!ctx->skip_intra || ctx->inter_intra_comp_ctrls.enabled) {
        save_recon_to_blk_na(pcs, ctx, cand_bf);
    }
}

/*
SDP chroma tree (key frames): mode decision of one chroma-tree block (the counterpart of md_encode_block() for
CHROMA_PART nodes). The block codes chroma only; Fills ctx->blk_ptr like svt_aom_product_full_mode_decision().
*/
static void md_encode_chroma_block(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* const pc_tree,
                                   PictureBufferDesc* input_pic, CFL_ALLOWED_FOR_SDP_TYPE cfl_allowed) {
    const AV2_COMMON* const cm      = pcs->ppcs->av2_cm;
    MACROBLOCKD* const      xd      = &ctx->av2x->e_mbd;
    BlkStruct* const        blk_ptr = ctx->blk_ptr;
    BlockLocation           loc;
    loc.input_origin_index       = (ctx->blk_org_y) * input_pic->y_stride + (ctx->blk_org_x);
    loc.input_cb_origin_in_index = ((ctx->round_origin_y >> 1)) * input_pic->u_stride + ((ctx->round_origin_x >> 1));
    ctx->blk_lambda_tuning       = pcs->ppcs->blk_lambda_tuning;
    ctx->tune_ssim_level         = SSIM_LVL_0;
    ctx->ref_costs_initialized   = 0;
    ctx->need_hbd_comp_mds3      = 0;
    assert(pc_tree->tree_type == CHROMA_PART && ctx->has_uv);

    // Lambda of the block, as in md_encode_block()
    if (pcs->ppcs->blk_lambda_tuning) {
        svt_aom_set_tuned_blk_lambda(ctx, pcs);
    } else if (pcs->ppcs->scs->static_config.tune == TUNE_SSIM || pcs->ppcs->scs->static_config.tune == TUNE_IQ ||
               pcs->ppcs->scs->static_config.tune == TUNE_MS_SSIM) {
        aom_av1_set_ssim_rdmult(ctx, pcs, ctx->blk_org_y / 4, ctx->blk_org_x / 4);
    }

    svt_aom_init_xd(pcs, ctx, pc_tree);
    xd->is_cfl_allowed_in_sdp = cm->seq_params.enable_cfl_intra || cm->seq_params.enable_mhccp
        ? cfl_allowed
        : CFL_DISALLOWED_FOR_CHROMA;

    // Final-stage (MDS3) transform settings, as md_stage_3() sets them
    ctx->md_stage = MD_STAGE_3;
    if (ctx->bypass_encdec) {
        ctx->pf_ctrls.pf_shape       = DEFAULT_SHAPE;
        ctx->rdoq_ctrls.skip_uv      = 0;
        ctx->rdoq_ctrls.dct_dct_only = 0;
    }
    const bool lossless               = svt_av2_is_lossless_segment(pcs, blk_ptr->segment_id);
    ctx->mds_do_ifs                   = false;
    disable_mds_txs(ctx);
    ctx->mds_do_rdoq                  = lossless ? false : ctx->rdoq_ctrls.enabled;
    ctx->mds_do_tcq                   = ctx->mds_do_rdoq && ctx->tcq_ctrls.enabled;
    ctx->mds_disable_multiway_tx_part = 0;
    ctx->mds_do_chroma                = true;
    ctx->mds_do_txt                   = lossless ? 0 : ctx->txt_ctrls.enabled;

    // One candidate: the luma-tree mode info at the top-left of the block, whose chroma fields are searched
    ModeDecisionCandidate* const cand = &ctx->fast_cand_array[0];
    memset(&cand->block_mi, 0, sizeof(cand->block_mi));
    cand->block_mi.mode         = SV1_DC_PRED;
    cand->block_mi.uv_mode      = UV_DC_PRED;
    cand->block_mi.ref_frame[0] = SV1_INTRA_FRAME;
    cand->block_mi.ref_frame[1] = SV1_NONE_FRAME;
    cand->block_mi.motion_mode  = SV1_SIMPLE_TRANSLATION;
    cand->transform_type[0]     = MAKE_TX_TYPE_FROM_PRIMARY_TX_TYPE(DCT_DCT);
    cand->transform_type_uv     = DCT_DCT;
    cand->cand_class            = CAND_CLASS_0;
    cand->palette_map_idx       = 0;
    memset(cand->cctx_type, CCTX_NONE, sizeof(cand->cctx_type));
    svt_memcpy(&cand->mbmi, xd->mi[0], sizeof(MB_MODE_INFO));

    ModeDecisionCandidateBuffer* const cand_bf = ctx->cand_bf_ptr_array[0];
    cand_bf->cand                              = cand;
    cand_bf->valid_luma_pred                   = 0;
    cand_bf->valid_tx_part                     = false;
    cand_bf->prev_luma_no_coeff                = false;
    svt_av2_sdp_chroma_search(pcs, ctx, cand_bf, input_pic, &loc);
    ctx->uv_intra_comp_only = false;

    // Store the decision (svt_aom_product_full_mode_decision(), chroma planes)
    const uint32_t full_lambda = ctx->hbd_md ? ctx->rdmult_sb[SVT_10_BIT_MD] : ctx->rdmult_sb[SVT_8_BIT_MD];
    blk_ptr->total_rate        = cand_bf->total_rate;
    blk_ptr->cost              = RDCOST(full_lambda, cand_bf->total_rate, cand_bf->full_dist);
    blk_ptr->full_dist         = cand_bf->full_dist;
    svt_memcpy(&blk_ptr->block_mi, &cand->block_mi, sizeof(BlockModeInfo));
    svt_memcpy(&blk_ptr->mbmi, &cand->mbmi, sizeof(MB_MODE_INFO));
    blk_ptr->block_has_coeff = cand_bf->block_has_coeff;
    svt_memcpy(blk_ptr->cctx_type, cand->cctx_type, sizeof(blk_ptr->cctx_type[0]) * MAX_TXB_COUNT_UV);
    svt_memcpy(blk_ptr->eob_per_tx, cand_bf->eob_per_tx, sizeof(blk_ptr->eob_per_tx));
    svt_memcpy(&blk_ptr->ent_ctx, &cand_bf->ent_ctx, sizeof(EntropyCtxData));

    if (ctx->bypass_encdec) {
        const BLOCK_SIZE plane_bsize_uv = get_plane_block_size(blk_ptr->mbmi.chroma_ref_info.bsize_base, 1, 1);
        const int        uv_w           = block_size_wide[plane_bsize_uv];
        const int        uv_h           = block_size_high[plane_bsize_uv];
        const uint32_t   uv_area        = (uint32_t)uv_w * (uint32_t)uv_h;
        svt_memcpy(blk_ptr->coeff_tmp->u_buffer, cand_bf->quant->u_buffer, uv_area * sizeof(int32_t));
        svt_memcpy(blk_ptr->coeff_tmp->v_buffer, cand_bf->quant->v_buffer, uv_area * sizeof(int32_t));
        if (!ctx->fixed_partition) {
            // recon_tmp and cand_bf->recon are both at the MD bit depth
            PictureBufferDesc* const dst = blk_ptr->recon_tmp;
            const size_t             bps = ctx->hbd_md ? sizeof(uint16_t) : sizeof(uint8_t);
            for (int row = 0; row < uv_h; ++row) {
                svt_memcpy(dst->u_buffer + (size_t)row * dst->u_stride * bps,
                           cand_bf->recon->u_buffer + (size_t)row * cand_bf->recon->u_stride * bps,
                           (size_t)uv_w * bps);
                svt_memcpy(dst->v_buffer + (size_t)row * dst->v_stride * bps,
                           cand_bf->recon->v_buffer + (size_t)row * cand_bf->recon->v_stride * bps,
                           (size_t)uv_w * bps);
            }
        }
    }

    save_recon_to_blk_na(pcs, ctx, cand_bf);
}

/*
 * Pad high bit depth pictures.
 *
 * Returns pointer to padded data.
 */
static PictureBufferDesc* pad_hbd_pictures(SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx,
                                           PictureBufferDesc* in_pic) {
    (void)scs;
    (void)ctx;
    (void)in_pic;
    // NOTE: pcs->input_frame16bit is now constructed once per picture in prepare_input_picture16b()
    // (md_config_process.c), packing the true high-bit-depth samples for the whole frame. The per-SB
    // packing below is therefore redundant and disabled; kept here (under #if 0) for reference.
#if 0
    uint32_t sb_org_x = ctx->sb_origin_x;
    uint32_t sb_org_y = ctx->sb_origin_y;
    //perform the packing of 10bit if not done in previous PD passes
    if (!ctx->hbd_pack_done) {
        const uint32_t input_luma_offset = ((sb_org_y)*in_pic->y_stride) + (sb_org_x);
        const uint32_t input_cb_offset   = (((sb_org_y) >> 1) * in_pic->u_stride) + ((sb_org_x) >> 1);
        const uint32_t input_cr_offset   = (((sb_org_y) >> 1) * in_pic->v_stride) + ((sb_org_x) >> 1);

        uint32_t sb_size   = block_size_wide[pcs->ppcs->av2_cm->sb_size];
        uint32_t sb_width  = MIN(sb_size, pcs->ppcs->aligned_width - sb_org_x);
        uint32_t sb_height = MIN(sb_size, pcs->ppcs->aligned_height - sb_org_y);

        //sb_width is n*8 so the 2bit-decompression kernel works properly
        uint32_t comp_stride_y           = in_pic->y_stride / 4;
        uint32_t comp_luma_buffer_offset = sb_org_x / 4 + sb_org_y * comp_stride_y;
        svt_aom_compressed_pack_sb(in_pic->y_buffer + input_luma_offset,
                                   in_pic->y_stride,
                                   in_pic->y_buffer_bit_inc + comp_luma_buffer_offset,
                                   comp_stride_y,
                                   (uint16_t*)ctx->input_sample16bit_buffer->y_buffer,
                                   ctx->input_sample16bit_buffer->y_stride,
                                   sb_width,
                                   sb_height);

        uint32_t comp_stride_uv            = in_pic->u_stride / 4;
        uint32_t comp_chroma_buffer_offset = sb_org_x / 4 / 2 + sb_org_y / 2 * comp_stride_uv;

        svt_aom_compressed_pack_sb(in_pic->u_buffer + input_cb_offset,
                                   in_pic->u_stride,
                                   in_pic->u_buffer_bit_inc + comp_chroma_buffer_offset,
                                   comp_stride_uv,
                                   (uint16_t*)ctx->input_sample16bit_buffer->u_buffer,
                                   ctx->input_sample16bit_buffer->u_stride,
                                   sb_width / 2,
                                   sb_height / 2);

        svt_aom_compressed_pack_sb(in_pic->v_buffer + input_cr_offset,
                                   in_pic->v_stride,
                                   in_pic->v_buffer_bit_inc + comp_chroma_buffer_offset,
                                   comp_stride_uv,
                                   (uint16_t*)ctx->input_sample16bit_buffer->v_buffer,
                                   ctx->input_sample16bit_buffer->v_stride,
                                   sb_width / 2,
                                   sb_height / 2);

        // PAD the packed source in incomplete sb up to max SB size
        svt_aom_pad_input_picture_16bit((uint16_t*)ctx->input_sample16bit_buffer->y_buffer,
                                        ctx->input_sample16bit_buffer->y_stride,
                                        sb_width,
                                        sb_height,
                                        sb_size - sb_width,
                                        sb_size - sb_height);

        uint32_t chroma_pad_width  = (sb_size - sb_width) >> 1;
        uint32_t chroma_pad_height = (sb_size - sb_height) >> 1;

        svt_aom_pad_input_picture_16bit((uint16_t*)ctx->input_sample16bit_buffer->u_buffer,
                                        ctx->input_sample16bit_buffer->u_stride,
                                        sb_width >> 1,
                                        sb_height >> 1,
                                        chroma_pad_width,
                                        chroma_pad_height);

        svt_aom_pad_input_picture_16bit((uint16_t*)ctx->input_sample16bit_buffer->v_buffer,
                                        ctx->input_sample16bit_buffer->v_stride,
                                        sb_width >> 1,
                                        sb_height >> 1,
                                        chroma_pad_width,
                                        chroma_pad_height);
        svt_aom_store16bit_input_src(
            ctx->input_sample16bit_buffer, pcs, sb_org_x, sb_org_y, sb_size, sb_size);

        ctx->hbd_pack_done = 1;
    }
#endif
    return pcs->input_frame16bit;
}

/*
 * Initialize context neighbour array pointers from picture control set [0].
 */
static void init_ctx_na_ptrs_from_pcs(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    const uint16_t tile_idx = ctx->tile_index;
    ctx->leaf_partition_na  = pcs->mdleaf_partition_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    // Point xd partition context buffers to ctx->leaf_partition_na since xd's partition context buffers
    // are used in init_partition_costs
    ctx->av2x->e_mbd.above_partition_context[0] = (PARTITION_CONTEXT*)ctx->leaf_partition_na->top_array;
    ctx->av2x->e_mbd.left_partition_context[0]  = (PARTITION_CONTEXT*)ctx->leaf_partition_na->left_array +
        ((ctx->sb_origin_y >> MI_SIZE_LOG2) & ~MAX_MIB_MASK);
    // SDP: chroma-tree partition context
    ctx->leaf_partition_na_chroma               = pcs->mdleaf_partition_na_chroma[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    ctx->av2x->e_mbd.above_partition_context[1] = (PARTITION_CONTEXT*)ctx->leaf_partition_na_chroma->top_array;
    ctx->av2x->e_mbd.left_partition_context[1]  = (PARTITION_CONTEXT*)ctx->leaf_partition_na_chroma->left_array +
        ((ctx->sb_origin_y >> MI_SIZE_LOG2) & ~MAX_MIB_MASK);

    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec && !ctx->hbd_md) {
        ctx->recon_neigh_y  = pcs->md_luma_recon_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->recon_neigh_cb = pcs->md_cb_recon_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->recon_neigh_cr = pcs->md_cr_recon_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];

        ctx->luma_recon_na_16bit = pcs->md_luma_recon_na_16bit[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->cb_recon_na_16bit   = pcs->md_cb_recon_na_16bit[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->cr_recon_na_16bit   = pcs->md_cr_recon_na_16bit[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    } else if (!ctx->hbd_md) {
        ctx->recon_neigh_y  = pcs->md_luma_recon_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->recon_neigh_cb = pcs->md_cb_recon_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->recon_neigh_cr = pcs->md_cr_recon_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    } else {
        ctx->luma_recon_na_16bit = pcs->md_luma_recon_na_16bit[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->cb_recon_na_16bit   = pcs->md_cb_recon_na_16bit[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
        ctx->cr_recon_na_16bit   = pcs->md_cr_recon_na_16bit[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    }
    ctx->luma_dc_sign_level_coeff_na = pcs->md_y_dcs_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    ctx->cb_dc_sign_level_coeff_na   = pcs->md_cb_dc_sign_level_coeff_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    ctx->cr_dc_sign_level_coeff_na   = pcs->md_cr_dc_sign_level_coeff_na[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
    ctx->txfm_context_array          = pcs->md_txfm_context_array[MD_NEIGHBOR_ARRAY_INDEX][tile_idx];
}

/*
 * Initialize data needed for processing each block.  Update neighbour array if the block
 * is the first d1 block.  Called before process each block.
 */
static void init_block_data(ModeDecisionContext* ctx, PC_TREE* pc_tree) {
    const int  mi_row   = pc_tree->mi_row;
    const int  mi_col   = pc_tree->mi_col;
    BlkStruct* blk_ptr  = ctx->blk_ptr;
    ctx->blk_org_x      = mi_col << MI_SIZE_LOG2;
    ctx->blk_org_y      = mi_row << MI_SIZE_LOG2;
    ctx->round_origin_x = pc_tree->chroma_ref_info.mi_col_chroma_base << MI_SIZE_LOG2;
    ctx->round_origin_y = pc_tree->chroma_ref_info.mi_row_chroma_base << MI_SIZE_LOG2;
    ctx->has_uv         = pc_tree->chroma_ref_info.is_chroma_ref;

    blk_ptr->qindex = ctx->qp_index;

    MACROBLOCKD* const xd         = &ctx->av2x->e_mbd;
    xd->plane[0].color_index_map  = blk_ptr->color_index_map;
    xd->color_index_map_offset[0] = 0;
}

void av2_reset_is_mi_coded_map_sb(ModeDecisionContext* ctx, int stride) {
    av2_zero(ctx->is_mi_coded);
    ctx->is_mi_coded_stride = stride;
}

void svt_aom_init_sb_data(SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx) {
    av2_reset_is_mi_coded_map_sb(ctx, pcs->ppcs->av2_cm->mib_size);
    MACROBLOCKD* xd        = &ctx->av2x->e_mbd;
    xd->is_mi_coded[0]     = ctx->is_mi_coded[0];
    xd->is_mi_coded[1]     = ctx->is_mi_coded[1];
    xd->is_mi_coded_stride = ctx->is_mi_coded_stride;

    // Update neighbour arrays for the SB
    init_ctx_na_ptrs_from_pcs(pcs, ctx);

    // If high bit-depth, pad the input pic. Done once for SB.
    // If using 8bit MD but bypassing EncDec, will need the 16bit pic for MDS3.
    if (ctx->hbd_md || (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec)) {
        pad_hbd_pictures(scs, pcs, ctx, pcs->ppcs->enhanced_pic);
    }

    ctx->copied_neigh_arrays = 0;

    // An SB may use fewer ref frames than the allowed by the frame level signals (as a shortcut or for lighter PD passes).
    // Generate the ref list to use in the current MD pass, keeping only the ref types built from the num_total_refs_md highest-ranked refs.
    ctx->num_total_refs_md       = MIN((int)ctx->max_refs, pcs->ppcs->av2_cm->ref_frames_info.num_total_refs);
    ctx->av2_tot_ref_frame_types = 0;
    for (int ref_it = 0; ref_it < pcs->ppcs->av2_tot_ref_frame_types; ref_it++) {
        const MV_REFERENCE_FRAME ref_frame_type = pcs->ppcs->av2_ref_frame_type_arr[ref_it];
        MV_REFERENCE_FRAME       rf[2];
        av2_set_ref_frame(rf, ref_frame_type);
        if (rf[0] >= ctx->num_total_refs_md || (is_inter_ref_frame(rf[1]) && rf[1] >= ctx->num_total_refs_md)) {
            continue;
        }
        ctx->av2_ref_frame_type_arr[ctx->av2_tot_ref_frame_types++] = ref_frame_type;
    }

    // resets prev_partition per SB and between search passes (av2_init_sms_data_bufs/av2_reset_sms_cross_pass_state)
    if (ctx->part_ctrls.reuse_prev_partition) {
        memset(ctx->prev_partition, PARTITION_INVALID, sizeof(ctx->prev_partition));
    }
    if (ctx->part_ctrls.skip_revisit_by_rd_bound) {
        memset(ctx->prev_rd_bound_state, 0, sizeof(ctx->prev_rd_bound_state));
    }
}

/*
 * Compute the block size and mi-unit offset of the `index`-th sub-block produced when a block of
 * size `bsize` is divided using the AV2-native `partition`.
 *
 * subsize is set to the BLOCK_SIZE of the sub-block.
 * mi_row_offset/mi_col_offset are set to the sub-block's mi-unit offset relative to the parent
 * block's own origin (NOT an absolute frame position) - add these to the parent's (mi_row, mi_col)
 * to get the sub-block's absolute position.
 *
 * index is in [0, 1] for PARTITION_HORZ/VERT, [0, 3] for PARTITION_SPLIT/HORZ_3/VERT_3/HORZ_4A/
 * HORZ_4B/VERT_4A/VERT_4B, and must be 0 for PARTITION_NONE.
 *
 * Mirrors the recursion performed by svt_avm_write_modes_sb() (entropy_coding.c) so that MD's
 * traversal of a block's sub-partitions matches the bitstream writer's geometry exactly.
 */
void svt_aom_get_av2_partition_subblock_info(int index, BLOCK_SIZE bsize, PARTITION_TYPE partition, int* mi_row_offset,
                                             int* mi_col_offset, BLOCK_SIZE* subsize) {
    const int hbs_w = mi_size_wide[bsize] / 2;
    const int hbs_h = mi_size_high[bsize] / 2;
    const int ebs_w = mi_size_wide[bsize] / 8;
    const int ebs_h = mi_size_high[bsize] / 8;

    *mi_row_offset = 0;
    *mi_col_offset = 0;
    *subsize       = BLOCK_INVALID;

    switch (partition) {
    case PARTITION_NONE:
        assert(index == 0);
        *subsize = bsize;
        break;
    case PARTITION_HORZ:
        assert(index >= 0 && index < 2);
        *subsize = get_partition_subsize(bsize, partition);
        if (index == 1) {
            *mi_row_offset = hbs_h;
        }
        break;
    case PARTITION_VERT:
        assert(index >= 0 && index < 2);
        *subsize = get_partition_subsize(bsize, partition);
        if (index == 1) {
            *mi_col_offset = hbs_w;
        }
        break;
    case PARTITION_HORZ_4A: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_HORZ);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_HORZ][bsize_big];
        switch (index) {
        case 0:
            *subsize = get_partition_subsize(bsize, partition);
            break;
        case 1:
            *mi_row_offset = ebs_h;
            *subsize       = bsize_med;
            break;
        case 2:
            *mi_row_offset = 3 * ebs_h;
            *subsize       = bsize_big;
            break;
        case 3:
            *mi_row_offset = 7 * ebs_h;
            *subsize       = get_partition_subsize(bsize, partition);
            break;
        default:
            assert(0);
            break;
        }
        break;
    }
    case PARTITION_HORZ_4B: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_HORZ);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_HORZ][bsize_big];
        switch (index) {
        case 0:
            *subsize = get_partition_subsize(bsize, partition);
            break;
        case 1:
            *mi_row_offset = ebs_h;
            *subsize       = bsize_big;
            break;
        case 2:
            *mi_row_offset = 5 * ebs_h;
            *subsize       = bsize_med;
            break;
        case 3:
            *mi_row_offset = 7 * ebs_h;
            *subsize       = get_partition_subsize(bsize, partition);
            break;
        default:
            assert(0);
            break;
        }
        break;
    }
    case PARTITION_VERT_4A: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_VERT);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_VERT][bsize_big];
        switch (index) {
        case 0:
            *subsize = get_partition_subsize(bsize, partition);
            break;
        case 1:
            *mi_col_offset = ebs_w;
            *subsize       = bsize_med;
            break;
        case 2:
            *mi_col_offset = 3 * ebs_w;
            *subsize       = bsize_big;
            break;
        case 3:
            *mi_col_offset = 7 * ebs_w;
            *subsize       = get_partition_subsize(bsize, partition);
            break;
        default:
            assert(0);
            break;
        }
        break;
    }
    case PARTITION_VERT_4B: {
        const BLOCK_SIZE bsize_big = get_partition_subsize(bsize, PARTITION_VERT);
        const BLOCK_SIZE bsize_med = subsize_lookup[PARTITION_VERT][bsize_big];
        switch (index) {
        case 0:
            *subsize = get_partition_subsize(bsize, partition);
            break;
        case 1:
            *mi_col_offset = ebs_w;
            *subsize       = bsize_big;
            break;
        case 2:
            *mi_col_offset = 5 * ebs_w;
            *subsize       = bsize_med;
            break;
        case 3:
            *mi_col_offset = 7 * ebs_w;
            *subsize       = get_partition_subsize(bsize, partition);
            break;
        default:
            assert(0);
            break;
        }
        break;
    }
    case PARTITION_HORZ_3:
    case PARTITION_VERT_3:
        *subsize       = get_h_partition_subsize(bsize, index, partition);
        *mi_row_offset = get_h_partition_offset_mi_row(bsize, index, partition);
        *mi_col_offset = get_h_partition_offset_mi_col(bsize, index, partition);
        break;
    case PARTITION_SPLIT:
        assert(index >= 0 && index < 4);
        *subsize = get_partition_subsize(bsize, partition);
        if (index & 1) {
            *mi_col_offset = hbs_w;
        }
        if (index >> 1) {
            *mi_row_offset = hbs_h;
        }
        break;
    default:
        assert(0 && "invalid partition");
        break;
    }
}

// Returns the number of sub-blocks in the passed AV2 partition type
int svt_aom_num_av2_partition_subblocks(PARTITION_TYPE partition) {
    return partition == PARTITION_NONE ? 1 : partition <= PARTITION_VERT ? 2 : 4;
}

/*
 * Multi-Pass PD:
 *
 * PD_PASS_0 outputs a per-4x4 map of the blocks it selected in the SB.
 * PD_PASS_1 uses this map to limit its partition search.
 *
 * For each node, PD_PASS_1 compares its width and height against the largest
 * PD_PASS_0 block covering the same picture area. If a dimension is too large,
 * PD_PASS_1 must choose a partition that reduces it. Without refinement, this
 * reproduces the PD_PASS_0 partition path.
 *
 * Refinement expands the allowed search window around the PD_PASS_0 block:
 * - refine_up allows larger square blocks
 * - refine_down allows smaller square blocks
 *
 * Outside the window, PD_PASS_1 is forced toward it.
 * At the bottom of the window, PD_PASS_1 codes the block whole.
 * Inside the window, PD_PASS_1 searches normally.
 *
 * The refine_up/refine_down levels are stored per block in the PD_PASS_0 map.
 * They are derived from how close PD_PASS_0's split vs. no-split decisions were.
 *
 * The comparison is based on picture area, not search path, so the rule also
 * works when PD_PASS_1 reaches a node PD_PASS_0 did not visit directly.
 *
 * PD_PASS_1 is always left with at least one legal partition, except where
 * bitstream or picture-boundary rules further restrict the choice.
 */

// Index of a 4x4 unit in ctx->pd0_info.
static int pd0_decision_index(const ModeDecisionContext* ctx, int mi_row, int mi_col) {
    const int row_in_sb = mi_row - (int)(ctx->sb_origin_y >> MI_SIZE_LOG2);
    const int col_in_sb = mi_col - (int)(ctx->sb_origin_x >> MI_SIZE_LOG2);
    assert(row_in_sb >= 0 && row_in_sb < MAX_MIB_SIZE && col_in_sb >= 0 && col_in_sb < MAX_MIB_SIZE);
    return row_in_sb * MAX_MIB_SIZE + col_in_sb;
}

// Returns the deviation of mod_rdc from ref_rdc, in percent of ref_rdc cost; REFINE_DEVIATION_UNKNOWN_PCT if either input is invalid.
static int get_refine_deviation_pct(RD_INFO ref_rdc, RD_INFO mod_rdc) {
    if (!ref_rdc.valid || ref_rdc.rd_cost <= 0 || !mod_rdc.valid) {
        return REFINE_DEVIATION_UNKNOWN_PCT;
    }

    return (int)MIN(MAX(((mod_rdc.rd_cost - ref_rdc.rd_cost) * 100) / ref_rdc.rd_cost, 0), REFINE_DEVIATION_MAX_PCT);
}

// Returns true if the deviation is too large for this refinement level; unknown deviation does not block refinement.
static bool is_refinement_level_too_far(int deviation_pct, uint16_t max_deviation_pct) {
    return deviation_pct != REFINE_DEVIATION_UNKNOWN_PCT && deviation_pct >= max_deviation_pct;
}

// Returns the nearest square parent.
static const PC_TREE* get_nearest_square_parent(const PC_TREE* pc_tree) {
    const PC_TREE* node = pc_tree->parent;

    while (node != NULL) {
        if (block_size_wide[node->bsize] == block_size_high[node->bsize]) {
            return node;
        }

        node = node->parent;
    }

    // The block is already the largest square here.
    return NULL;
}

// Returns how many levels PD_PASS_1 may refine upward from this block.
static uint8_t get_refine_up_level(const PC_TREE* pc_tree, const DepthRefinementCtrls* ctrls) {
    const PC_TREE* const parent = ctrls->max_up ? get_nearest_square_parent(pc_tree) : NULL;
    if (!parent ||
        is_refinement_level_too_far(get_refine_deviation_pct(parent->best_split_rdc, parent->no_split_rdc),
                                    ctrls->up_th_1)) {
        return 0;
    }
    if (ctrls->max_up == 1) {
        return 1;
    }

    const PC_TREE* const grand_parent = get_nearest_square_parent(parent);
    if (!grand_parent ||
        is_refinement_level_too_far(get_refine_deviation_pct(grand_parent->best_split_rdc, grand_parent->no_split_rdc),
                                    ctrls->up_th_2)) {
        return 1;
    }
    if (ctrls->max_up == 2) {
        return 2;
    }

    const PC_TREE* const great_grand_parent = get_nearest_square_parent(grand_parent);
    if (!great_grand_parent ||
        is_refinement_level_too_far(
            get_refine_deviation_pct(great_grand_parent->best_split_rdc, great_grand_parent->no_split_rdc),
            ctrls->up_th_3)) {
        return 2;
    }
    return 3;
}

// Returns how many levels PD_PASS_1 may refine downward from this block.
static uint8_t get_refine_down_level(const PC_TREE* pc_tree, const DepthRefinementCtrls* ctrls) {
    if (!ctrls->max_down) {
        return 0;
    }

    // best_split_rdc already includes the best split found anywhere below this
    // block, so this deviation reflects all lower depths.
    const int deviation = get_refine_deviation_pct(pc_tree->no_split_rdc, pc_tree->best_split_rdc);

    if (is_refinement_level_too_far(deviation, ctrls->down_th_1)) {
        return 0;
    }
    if (ctrls->max_down == 1 || is_refinement_level_too_far(deviation, ctrls->down_th_2)) {
        return 1;
    }
    if (ctrls->max_down == 2 || is_refinement_level_too_far(deviation, ctrls->down_th_3)) {
        return 2;
    }
    return 3;
}

static void svt_aom_record_pd0_info_recursive(const AV2_COMMON* const cm, ModeDecisionContext* ctx,
                                              const PC_TREE* pc_tree) {
    if (!pc_tree || pc_tree->partition == PARTITION_INVALID) {
        return;
    }

    if (pc_tree->partition == PARTITION_NONE) {
        // Store PD_PASS_0 decision info for each covered 4x4.
        const DepthRefinementCtrls* const ctrls = &ctx->depth_refinement_ctrls;

        Pd0Info pd0_info = {.bsize = pc_tree->bsize, .refine_up = ctrls->max_up, .refine_down = ctrls->max_down};

        pd0_info.refine_up   = get_refine_up_level(pc_tree, ctrls);
        pd0_info.refine_down = get_refine_down_level(pc_tree, ctrls);

        const int mi_row_end = MIN(pc_tree->mi_row + mi_size_high[pc_tree->bsize], cm->mi_params.mi_rows);
        const int mi_col_end = MIN(pc_tree->mi_col + mi_size_wide[pc_tree->bsize], cm->mi_params.mi_cols);

        for (int mi_row = pc_tree->mi_row; mi_row < mi_row_end; mi_row++) {
            for (int mi_col = pc_tree->mi_col; mi_col < mi_col_end; mi_col++) {
                ctx->pd0_info[pd0_decision_index(ctx, mi_row, mi_col)] = pd0_info;
            }
        }
        return;
    }

    for (int i = 0; i < svt_aom_num_av2_partition_subblocks(pc_tree->partition); i++) {
        svt_aom_record_pd0_info_recursive(cm, ctx, pc_tree->split[pc_tree->partition][i]);
    }
}

// Build the per-4x4 PD_PASS_0 decision map for the SB.
void svt_aom_record_pd0_info(const AV2_COMMON* const cm, ModeDecisionContext* ctx, const PC_TREE* pc_tree) {
    memset(ctx->pd0_info, BLOCK_INVALID, sizeof(ctx->pd0_info));
    svt_aom_record_pd0_info_recursive(cm, ctx, pc_tree);
}

// Update partition_allowed to be true for allowable partitions, false otherwise.
// Return the number of allowed partitions
// ptree_luma: with SDP, the co-located node of the luma tree while the chroma tree still shares the luma partitions
// (64x64 and above), else NULL
static int get_allowed_partitions(const AV2_COMMON* const cm, const PC_TREE* pc_tree, const PARTITION_TREE* ptree_luma,
                                  bool partition_allowed[ALL_PARTITION_TYPES]) {
    const BLOCK_SIZE bsize  = pc_tree->bsize;
    const int        mi_row = pc_tree->mi_row;
    const int        mi_col = pc_tree->mi_col;
    const int        ssx    = cm->seq_params.subsampling_x;
    const int        ssy    = cm->seq_params.subsampling_y;
    const TREE_TYPE  tree_type = pc_tree->tree_type;

    PARTITION_TYPE derived_partition = av2_get_normative_forced_partition_type(
        &cm->mi_params, tree_type, ssx, ssy, mi_row, mi_col, bsize, ptree_luma);

    init_allowed_partitions_for_signaling(partition_allowed,
                                          cm,
                                          tree_type,
                                          (pc_tree->parent ? pc_tree->parent->region_type : INTRA_REGION),
                                          mi_row,
                                          mi_col,
                                          ssx,
                                          ssy,
                                          bsize,
                                          &pc_tree->chroma_ref_info);
    if (derived_partition != PARTITION_INVALID && partition_allowed[derived_partition]) {
        memset(partition_allowed, 0, sizeof(*partition_allowed) * ALL_PARTITION_TYPES);
        partition_allowed[derived_partition] = 1;
        return 1;
    }
    derived_partition = only_allowed_partition(partition_allowed);
    if (derived_partition != PARTITION_INVALID) {
        memset(partition_allowed, 0, sizeof(*partition_allowed) * ALL_PARTITION_TYPES);
        partition_allowed[derived_partition] = 1;
        return 1;
    }
    int allowed_part_count = 0;
    for (PARTITION_TYPE part = 0; part < ALL_PARTITION_TYPES; part++) {
        allowed_part_count += partition_allowed[part];
    }
    return allowed_part_count;
}

// Use the per-4x4 records in ctx->pd0_info to build one PD_PASS_0 decision
// for the current block area.

typedef struct Pd0BlockInfo {
    uint16_t width;
    uint16_t height;
    uint8_t  refine_up;
    uint8_t  refine_down;
} Pd0BlockInfo;

// Returns false if the area has no PD0 record, e.g. out of picture.
static bool get_pd0_block_info(const AV2_COMMON* const cm, const ModeDecisionContext* ctx, int mi_row, int mi_col,
                               BLOCK_SIZE bsize, Pd0BlockInfo* block_info) {
    const int mi_row_end = MIN(mi_row + mi_size_high[bsize], cm->mi_params.mi_rows);
    const int mi_col_end = MIN(mi_col + mi_size_wide[bsize], cm->mi_params.mi_cols);

    // Initialize from the first valid PD0 record, then combine from there.
    bool found = false;

    for (int row = mi_row; row < mi_row_end; row++) {
        for (int col = mi_col; col < mi_col_end; col++) {
            const Pd0Info pd0_info = ctx->pd0_info[pd0_decision_index(ctx, row, col)];
            if (pd0_info.bsize == BLOCK_INVALID) {
                continue;
            }

            const uint16_t pd0_width  = block_size_wide[pd0_info.bsize];
            const uint16_t pd0_height = block_size_high[pd0_info.bsize];

            if (!found) {
                *block_info = (Pd0BlockInfo){
                    .width       = pd0_width,
                    .height      = pd0_height,
                    .refine_up   = pd0_info.refine_up,
                    .refine_down = pd0_info.refine_down,
                };
                found = true;
                continue;
            }

            // Track the largest PD0 block seen in the area so PD_PASS_1 can
            // still recurse from it. Keep only refinement levels that all
            // covered PD0 records agree on, since larger levels had worse
            // BD-rate/speed tradeoffs.
            block_info->width       = MAX(block_info->width, pd0_width);
            block_info->height      = MAX(block_info->height, pd0_height);
            block_info->refine_up   = MIN(block_info->refine_up, pd0_info.refine_up);
            block_info->refine_down = MIN(block_info->refine_down, pd0_info.refine_down);
        }
    }

    return found;
}

// Multi-Pass PD: derive the partitions allowed by PD_PASS_0's decision.
// Returns partition_allowed unchanged if no PD_PASS_0 constraint applies.
static int pd0_allowed_partitions(const PictureControlSet* pcs, const ModeDecisionContext* ctx, const PC_TREE* pc_tree,
                                  const bool partition_allowed[ALL_PARTITION_TYPES], int allowed_part_count,
                                  bool pd0_partition_allowed[ALL_PARTITION_TYPES]) {
    Pd0BlockInfo block_info;
    if (!get_pd0_block_info(pcs->ppcs->av2_cm, ctx, pc_tree->mi_row, pc_tree->mi_col, pc_tree->bsize, &block_info)) {
        svt_memcpy(pd0_partition_allowed, partition_allowed, sizeof(bool) * ALL_PARTITION_TYPES);
        return allowed_part_count;
    }

    // Compute the largest block PD_PASS_1 may test.
    int max_width  = block_info.width;
    int max_height = block_info.height;
    if (block_info.refine_up) {
        const int square =
            (block_info.width == block_info.height ? block_info.width << 1 : MAX(block_info.width, block_info.height))
            << (block_info.refine_up - 1);
        max_width = max_height = square;
    }

    // Compute the smallest block PD_PASS_1 may test.
    int min_width  = block_info.width;
    int min_height = block_info.height;
    if (block_info.refine_down) {
        const int square = (block_info.width == block_info.height ? block_info.width >> 1
                                                                  : MIN(block_info.width, block_info.height)) >>
            (block_info.refine_down - 1);
        min_width = min_height = MAX(square, MI_SIZE);
    }

    const int width  = block_size_wide[pc_tree->bsize];
    const int height = block_size_high[pc_tree->bsize];

    // Either force one partition, or allow splitting only in dimensions still
    // above the minimum size.
    PARTITION_TYPE forced_partition = PARTITION_INVALID;
    bool           can_split_width  = false;
    bool           can_split_height = false;

    if (width > max_width || height > max_height) {
        // The block is too large: move toward the allowed range.
        if (width <= max_width || height <= max_height) {
            forced_partition = width <= max_width ? PARTITION_HORZ : PARTITION_VERT;
        } else if (partition_allowed[PARTITION_SPLIT]) {
            forced_partition = PARTITION_SPLIT;
        } else {
            forced_partition = height >= width ? PARTITION_HORZ : PARTITION_VERT;
        }
    } else if (width <= min_width && height <= min_height) {
        // The block is already at or below the minimum size.
        forced_partition = PARTITION_NONE;
    } else {
        // Inside the allowed range: do not split below the minimum size.
        can_split_width  = width > min_width;
        can_split_height = height > min_height;
    }

    // Keep only partitions that match the PD0 width/height constraint.
    int count = 0;
    for (PARTITION_TYPE partition = PARTITION_NONE; partition < ALL_PARTITION_TYPES; partition++) {
        const BLOCK_SIZE subsize         = get_partition_subsize(pc_tree->bsize, partition);
        pd0_partition_allowed[partition] = partition_allowed[partition] && subsize != BLOCK_INVALID &&
            (forced_partition != PARTITION_INVALID ? partition == forced_partition
                                                   : (block_size_wide[subsize] == width || can_split_width) &&
                     (block_size_high[subsize] == height || can_split_height));
        count += pd0_partition_allowed[partition];
    }

    // Fall back to normative partition legality if the PD0 constraint would
    // make the search non-conformant. This can happen at picture boundaries.
    if (count == 0) {
        svt_memcpy(pd0_partition_allowed, partition_allowed, sizeof(bool) * ALL_PARTITION_TYPES);
        return allowed_part_count;
    }

    return count;
}

// Smallest and largest dimension over all sub-blocks of a partition. The first sub-block is not always both: the
// middle 4x16 blocks of an 8X32 HORZ_3 are thinner, the 16x32 block of a 16X64 HORZ_4A is longer.
static void get_subblock_dim_range(BLOCK_SIZE bsize, PARTITION_TYPE partition, int* min_dim, int* max_dim) {
    *min_dim = INT32_MAX;
    *max_dim = 0;
    for (int i = 0; i < svt_aom_num_av2_partition_subblocks(partition); i++) {
        int        mi_row_offset;
        int        mi_col_offset;
        BLOCK_SIZE subsize;
        svt_aom_get_av2_partition_subblock_info(i, bsize, partition, &mi_row_offset, &mi_col_offset, &subsize);
        *min_dim = MIN(*min_dim, MIN(block_size_wide[subsize], block_size_high[subsize]));
        *max_dim = MAX(*max_dim, MAX(block_size_wide[subsize], block_size_high[subsize]));
    }
}

// Extended-partition prunes decided from the shapes searched so far at this node, before is_valid_av2_split_partition
// reads prune_ext_part: both 3-way shapes when HORZ_3 is reached, the uneven 4-way shapes when HORZ_4A is reached,
// and each 4B from its 4A result.
static void update_ext_part_prunes(const ModeDecisionContext* ctx, const AV2_COMMON* cm, const PC_TREE* pc_tree,
                                   PARTITION_TYPE partition, int mi_row, int mi_col,
                                   const bool           partition_allowed[ALL_PARTITION_TYPES],
                                   const PARTITION_TYPE best_partition, const bool part_searched[ALL_PARTITION_TYPES],
                                   const bool    part_complete[ALL_PARTITION_TYPES],
                                   const int64_t part_cost[ALL_PARTITION_TYPES],
                                   bool          prune_ext_part[ALL_PARTITION_TYPES]) {
    // both 3-way prunes come from the best NONE/HORZ/VERT shape, before HORZ_3 is searched
    if (partition == PARTITION_HORZ_3 && ctx->part_ctrls.prune_ext_part_rect) {
        bool rect[2];
        svt_av2_prune_ext_part_rect(cm, pc_tree, best_partition, ctx->part_ctrls.prune_ext_part_rect, rect);
        prune_ext_part[PARTITION_HORZ_3] = rect[0];
        prune_ext_part[PARTITION_VERT_3] = rect[1];
    }
    if (partition == PARTITION_HORZ_4A && ctx->part_ctrls.prune_part_4_with_part_3) {
        bool part3[2];
        svt_av2_prune_part_4_with_part_3(pc_tree, best_partition, part3);
        prune_ext_part[PARTITION_HORZ_4A] = prune_ext_part[PARTITION_HORZ_4B] = part3[0];
        prune_ext_part[PARTITION_VERT_4A] = prune_ext_part[PARTITION_VERT_4B] = part3[1];
    }
    // keep a 4-way shape only if the best shape has an edge where it splits
    if (partition == PARTITION_HORZ_4A && ctx->part_ctrls.prune_4way_with_boundary &&
        best_partition != PARTITION_INVALID) {
        bool can_search[ALL_PARTITION_TYPES] = {false};
        for (PARTITION_TYPE p = PARTITION_HORZ_4A; p <= PARTITION_VERT_4B; p++) {
            can_search[p] = partition_allowed[p] && !prune_ext_part[p];
        }
        if (can_search[PARTITION_HORZ_4A] || can_search[PARTITION_HORZ_4B] || can_search[PARTITION_VERT_4A] ||
            can_search[PARTITION_VERT_4B]) {
            // the best shape's edges, traced per node (sub-blocks use deeper slots)
            uint8_t* const partition_boundaries = ctx->part_boundaries + pc_tree->depth * MAX_MIB_SQUARE;
            svt_av2_trace_partition_boundary(partition_boundaries, pc_tree, best_partition);
            svt_av2_prune_part_4_with_partition_boundary(
                partition_boundaries, pc_tree->bsize, mi_row, mi_col, can_search, prune_ext_part);
        }
    }
    // 4B is skipped once 4A was searched and lost
    if (ctx->part_ctrls.prune_part_4b_with_part_4a &&
        (partition == PARTITION_HORZ_4B || partition == PARTITION_VERT_4B)) {
        const PARTITION_TYPE part_4a = partition == PARTITION_HORZ_4B ? PARTITION_HORZ_4A : PARTITION_VERT_4A;
        // a 4A that was cut short or lost by at least prune_4b_cost_th is not worth a 4B search
        if (part_searched[part_4a] && best_partition != PARTITION_INVALID && best_partition != part_4a &&
            (!part_complete[part_4a] ||
             part_cost[part_4a] * 1000 >= pc_tree->rdc.rd_cost * (1000 + ctx->part_ctrls.prune_4b_cost_th))) {
            prune_ext_part[partition] = true;
        }
    }
}

static bool skip_breakout(const PictureControlSet* pcs, const ModeDecisionContext* ctx, const PC_TREE* pc_tree,
                          int none_partition_rate) {
    const BlkStruct* const  blk = pc_tree->blk_data;
    const AV2_COMMON* const cm  = pcs->ppcs->av2_cm;
    if (!ctx->part_ctrls.skip_breakout || blk->block_has_coeff || frame_is_intra_only(cm) ||
        ctx->av2x->e_mbd.lossless[blk->mbmi.segment_id] ||
        (ctx->part_ctrls.skip_breakout == 2 && blk->mbmi.ref_frame[0] != TIP_FRAME)) {
        return false;
    }
    const bool       is_720p_or_larger = AVMMIN(cm->width, cm->height) >= 720;
    const int64_t    dist_th_128       = (int64_t)1 << (is_720p_or_larger ? 26 + 4 : 24 + 4);
    const bool       top_layers        = pcs->temporal_layer_index + 2 > pcs->ppcs->hierarchical_levels;
    const uint64_t   rate_th           = (uint64_t)(is_720p_or_larger ? 100 : 60) << top_layers;
    const BLOCK_SIZE bsize             = pc_tree->bsize;
    const int        right_shift = 2 * BLOCK_128_MI_SIZE_LOG2 - (mi_size_wide_log2[bsize] + mi_size_high_log2[bsize]);
    const int64_t    dist_th     = right_shift >= 0 ? dist_th_128 >> right_shift : dist_th_128 << -right_shift;
    return (int64_t)blk->full_dist < dist_th &&
        blk->total_rate + none_partition_rate < rate_th * num_pels_log2_lookup[bsize];
}

/*
 * Returns true if partition at (mi_row, mi_col) for pc_tree (bsize/region_type/chroma_ref_info) is
 * valid. Considers normative restrictions, Multi-Pass PD and MD speed features.
 */
static bool is_valid_av2_split_partition(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* pc_tree,
                                         PARTITION_TYPE partition, int mi_row, int mi_col, int allowed_part_count,
                                         const bool           partition_allowed[ALL_PARTITION_TYPES],
                                         const PARTITION_TYPE best_partition,
                                         const bool           prune_ext_part[ALL_PARTITION_TYPES],
                                         const int partition_rates[ALL_PARTITION_TYPES], bool use_pd0_info,
                                         const bool pd0_partition_allowed[ALL_PARTITION_TYPES],
                                         int pd0_allowed_part_count, int max_recursion_depth,
                                         PARTITION_TYPE prev_partition) {
    if (!partition_allowed[partition]) {
        return false;
    }
    // a block with no recursion depth left may only be coded whole
    if (max_recursion_depth == 0 && partition != PARTITION_NONE) {
        return false;
    }

    const AV2_COMMON* const cm      = pcs->ppcs->av2_cm;
    const BLOCK_SIZE        bsize   = pc_tree->bsize;
    const BLOCK_SIZE        subsize = get_partition_subsize(bsize, partition);
    if (subsize == BLOCK_INVALID) {
        return false;
    }

    int min_dim;
    int max_dim;
    get_subblock_dim_range(bsize, partition, &min_dim, &max_dim);

    // Split an I-slice block to the maximum intra size
    const int intra_max_dim = svt_aom_get_intra_max_dim(pcs->intra_max_size_level);
    if (pcs->slice_type == I_SLICE && max_dim > intra_max_dim) {
        if (partition == PARTITION_NONE) {
            return false;
        }
        if (partition_allowed[PARTITION_SPLIT] && partition != PARTITION_SPLIT) {
            return false;
        }
    }

    if (!ctx->part_ctrls.enable_4xN_blocks && min_dim <= 4) {
        return false;
    }

    // Multi-Pass PD: hold the node to what PD_PASS_0's decision leaves it (pd0_allowed_partitions).
    if (use_pd0_info) {
        if (!pd0_partition_allowed[partition]) {
            return false;
        }
        if (pd0_allowed_part_count == 1) {
            return true;
        }
    }
    if (allowed_part_count == 1 && partition_allowed[partition]) {
        return true;
    }
    // a block already searched in this pass keeps the partition it chose then
    if (prev_partition != PARTITION_INVALID) {
        return partition == prev_partition;
    }

    // Shortcuts for 4xN blocks for inter frames
    if (min_dim <= 4 && max_dim <= 8 && pcs->slice_type != I_SLICE) {
        if (!ctx->part_ctrls.bslice_4xN_level) {
            return false;
        }
        if (ctx->part_ctrls.bslice_4xN_level == 2 && pc_tree->tested_blk) {
            if (is_inter_mode(pc_tree->blk_data->mbmi.mode)) {
                return false;
            }
        }
    }

    if (ctx->part_ctrls.use_sq_only) {
        // Only treat HORZ as an alternative if it is still allowed here.
        const bool horz_allowed = partition_allowed[PARTITION_HORZ] &&
            !(pc_tree->parent && pc_tree->parent->partition == PARTITION_HORZ);
        if ((partition == PARTITION_NONE && block_size_wide[subsize] != block_size_high[subsize]) ||
            (partition_allowed[PARTITION_SPLIT] && partition != PARTITION_SPLIT && partition != PARTITION_NONE) ||
            (partition > PARTITION_VERT && partition != PARTITION_SPLIT) ||
            (pc_tree->parent && partition == pc_tree->parent->partition && partition != PARTITION_SPLIT) ||
            ((horz_allowed && block_size_wide[subsize] == block_size_high[subsize] && partition == PARTITION_VERT) &&
             (mi_row + mi_size_high[bsize] < cm->mi_params.mi_rows) &&
             (mi_col + mi_size_wide[bsize] < cm->mi_params.mi_cols))) {
            return false;
        }
    }

    // Only skip on H/V rates if both shapes are allowed
    if (ctx->part_ctrls.H_vs_V_split_rate_th && (pcs->slice_type != I_SLICE || max_dim <= intra_max_dim) &&
        (partition_rates[PARTITION_HORZ] && partition_rates[PARTITION_VERT])) {
        // partition rates should only be non-zero when both partitions are allowed
        assert(partition_allowed[PARTITION_HORZ] && partition_allowed[PARTITION_VERT]);
        if (partition == PARTITION_HORZ &&
            partition_rates[PARTITION_HORZ] * ctx->part_ctrls.H_vs_V_split_rate_th >
                partition_rates[PARTITION_VERT] * 100) {
            return false;
        }

        if (partition == PARTITION_VERT &&
            partition_rates[PARTITION_VERT] * ctx->part_ctrls.H_vs_V_split_rate_th >
                partition_rates[PARTITION_HORZ] * 100) {
            return false;
        }
    }

    // When PARTITION_SPLIT is a valid partition, don't test other recursive partitions
    if (ctx->part_ctrls.use_split_only && partition_allowed[PARTITION_SPLIT] && partition != PARTITION_SPLIT &&
        partition != PARTITION_NONE) {
        return false;
    }

    // The two prunes below only ever skip extended (3-way and uneven 4-way) partitions, so the
    // square/H/V search is unchanged. Only NONE/H/V have been tested when an extended shape is
    // reached, so best_partition is the best of those and is used as the reference (libavm
    // prune_ext_partitions_3way/prune_ext_partitions_4way key off the same speed features).
    const bool is_ext_part = partition >= PARTITION_HORZ_3 && partition < PARTITION_SPLIT;
    // Skip extended shapes when the square is already winning the node
    if (ctx->part_ctrls.prune_ext_part_none && is_ext_part && best_partition == PARTITION_NONE) {
        return false;
    }
    // Skip an extended shape that costs much more to signal than the shape currently winning
    if (ctx->part_ctrls.ext_part_rate_th && is_ext_part && best_partition != PARTITION_INVALID) {
        // A partition that won the RD comparison was signalable, so its rate cannot be 0: the
        // all-zero-rate paths in svt_aom_init_partition_costs leave only one legal partition,
        // and reaching here means an extended shape and best_partition were both legal.
        assert(partition_rates[best_partition] != 0);
        if (partition_rates[partition] * ctx->part_ctrls.ext_part_rate_th > partition_rates[best_partition] * 100) {
            return false;
        }
    }
    // Skip an extended shape pruned by the avm prune_ext_partitions_3way/_4way rules
    if (prune_ext_part[partition]) {
        return false;
    }
    // the top temporal layer is coded without uneven 4-way shapes
    if (ctx->part_ctrls.skip_4way_top_layer && pcs->temporal_layer_index == pcs->ppcs->hierarchical_levels &&
        partition >= PARTITION_HORZ_4A && partition <= PARTITION_VERT_4B) {
        return false;
    }

    if (pc_tree->tested_blk && pc_tree->tree_type != CHROMA_PART) {
        if ((partition != PARTITION_SPLIT || ctx->part_ctrls.skip_breakout_split) &&
            skip_breakout(pcs, ctx, pc_tree, partition_rates[PARTITION_NONE])) {
            return false;
        }
        // distortion/rate are scaled by block size; distortion is shifted by 4 b/c blk_data->full_dist is shifted by 4 in MD
        if (pc_tree->blk_data->full_dist <
                (uint64_t)((ctx->part_ctrls.dist_exit_th * num_pels_log2_lookup[bsize]) << 4) &&
            pc_tree->blk_data->total_rate < (uint64_t)(ctx->part_ctrls.rate_exit_th * num_pels_log2_lookup[bsize])) {
            return false;
        }

        // TODO: applying part_rate_vs_none_rate_th to TIP blocks gives large BD-rate loss
        if (pc_tree->blk_data->mbmi.ref_frame[0] != TIP_FRAME &&
            (pc_tree->blk_data->total_rate * 100 <
             partition_rates[partition] * ctx->part_ctrls.part_rate_vs_none_rate_th)) {
            return false;
        }
        if (pc_tree->blk_data->mbmi.ref_frame[0] == TIP_FRAME &&
            (pc_tree->blk_data->total_rate * 100 <
             partition_rates[partition] * ctx->part_ctrls.part_rate_vs_none_rate_th_tip)) {
            return false;
        }
    }

    return partition_allowed[partition];
}

bool svt_av2_md_dlk_rd_recon(const PictureControlSet* pcs, const ModeDecisionContext* ctx) {
    return pcs->md_dlk_rd && ctx->pd_pass == PD_PASS_1 &&
        (ctx->hbd_md != 0) == (ctx->encoder_bit_depth > SVT_EIGHT_BIT);
}

static bool dlk_rd_allowed(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* pc_tree) {
    const AV2_COMMON* const cm = pcs->ppcs->av2_cm;
    return svt_av2_md_dlk_rd_recon(pcs, ctx) && !ctx->fixed_partition && !pcs->ppcs->sc_class1 &&
        cm->lf.apply_deblocking_filter[0] && pc_tree->blk_data && pc_tree->blk_data->recon_tmp;
}

// Index of pc_tree's 4x4 position in the SB, for the per bsize/position arrays (prev_partition, prev_rd_bound)
static int sb_mi_idx(const ModeDecisionContext* ctx, const PC_TREE* pc_tree) {
    const int mi_row_in_sb = pc_tree->mi_row - (int)(ctx->sb_origin_y >> MI_SIZE_LOG2);
    const int mi_col_in_sb = pc_tree->mi_col - (int)(ctx->sb_origin_x >> MI_SIZE_LOG2);
    assert(mi_row_in_sb >= 0 && mi_row_in_sb < MAX_MIB_SIZE && mi_col_in_sb >= 0 && mi_col_in_sb < MAX_MIB_SIZE);
    return mi_row_in_sb * MAX_MIB_SIZE + mi_col_in_sb;
}

// avm av2_get_sms_data_entry() counterpart for prev_partition: the entry of pc_tree's bsize and position in the SB
static uint8_t* prev_partition_entry(ModeDecisionContext* ctx, const PC_TREE* pc_tree) {
    return &ctx->prev_partition[pc_tree->bsize][sb_mi_idx(ctx, pc_tree)];
}

// skip_revisit_by_rd_bound applies to inter frames, PD_PASS_1, shared-tree blocks of mixed inter-intra regions
// that are not the SB and lie fully inside the picture (avm use_revisit_check)
static bool use_revisit_check(const PictureControlSet* pcs, const ModeDecisionContext* ctx, const PC_TREE* pc_tree) {
    const AV2_COMMON* const cm = pcs->ppcs->av2_cm;
    return ctx->part_ctrls.skip_revisit_by_rd_bound && ctx->pd_pass == PD_PASS_1 && !frame_is_intra_only(cm) &&
        pc_tree->parent && !pc_tree->is_region_root && pc_tree->tree_type == SHARED_PART &&
        pc_tree->region_type == MIXED_INTER_INTRA_REGION &&
        pc_tree->mi_row + mi_size_high[pc_tree->bsize] <= cm->mi_params.mi_rows &&
        pc_tree->mi_col + mi_size_wide[pc_tree->bsize] <= cm->mi_params.mi_cols;
}

// Update the rd bound of the block after its search (avm update_prev_rd_bound): the best rd cost across the searches
// that found a valid partition, else the largest budget under which none was found
static void update_prev_rd_bound(ModeDecisionContext* ctx, const PC_TREE* pc_tree, bool found, int64_t best_rd,
                                 int64_t rd_budget) {
    const int idx   = sb_mi_idx(ctx, pc_tree);
    int64_t*  bound = &ctx->prev_rd_bound[pc_tree->bsize][idx];
    uint8_t*  state = &ctx->prev_rd_bound_state[pc_tree->bsize][idx];
    if (found) {
        *bound = *state == 2 ? AVMMIN(best_rd, *bound) : best_rd;
        *state = 2;
    } else if (*state == 0) {
        *bound = rd_budget;
        *state = 1;
    } else if (*state == 1) {
        *bound = AVMMAX(*bound, rd_budget);
    }
}

// Extended SDP: The number of coded blocks, and of inter-coded blocks, in the chosen tree of a node
static void sdp_count_inter_blocks(const PC_TREE* pc_tree, uint32_t* total, uint32_t* inter) {
    if (!pc_tree || pc_tree->partition == PARTITION_INVALID) {
        return;
    }
    if (pc_tree->intra_region) {
        sdp_count_inter_blocks(pc_tree->region_luma, total, inter);
        return;
    }
    if (pc_tree->partition == PARTITION_NONE) {
        if (pc_tree->blk_data) {
            *total += 1;
            *inter += is_inter_mode(pc_tree->blk_data->mbmi.mode);
        }
        return;
    }
    for (int i = 0; i < svt_aom_num_av2_partition_subblocks(pc_tree->partition); i++) {
        sdp_count_inter_blocks(pc_tree->split[pc_tree->partition][i], total, inter);
    }
}

// Extended SDP: the MDS0 luma prediction distortions of the best intra and of the best inter candidates, summed over the
// intra blocks of the chosen tree of a node that have both
static void sdp_intra_inter_dist(const PC_TREE* pc_tree, uint64_t* intra, uint64_t* inter) {
    if (!pc_tree || pc_tree->partition == PARTITION_INVALID || pc_tree->intra_region) {
        return;
    }
    if (pc_tree->partition == PARTITION_NONE) {
        const BlkStruct* blk = pc_tree->blk_data;
        if (blk && !is_inter_mode(blk->mbmi.mode) && blk->mds0_intra_dist != UINT64_MAX &&
            blk->mds0_inter_dist != UINT64_MAX) {
            *intra += blk->mds0_intra_dist;
            *inter += blk->mds0_inter_dist;
        }
        return;
    }
    for (int i = 0; i < svt_aom_num_av2_partition_subblocks(pc_tree->partition); i++) {
        sdp_intra_inter_dist(pc_tree->split[pc_tree->partition][i], intra, inter);
    }
}

/*
Extended SDP : In inter frames after the normal search of pc_tree, try coding the
node as an intra region and keep it if cheaper. The region is coded as: the node's partition (in the shared tree), then
region_type = INTRA_REGION, then a luma-only intra partition tree under the node, then one chroma block for the whole
node. Only partitions that code region_type at the node can be used (thus PARTITION_NONE is not allowed).
*/
static void sdp_search_intra_region(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree,
                                    const bool partition_allowed[ALL_PARTITION_TYPES],
                                    const int partition_rates[ALL_PARTITION_TYPES], uint32_t scratch_na_idx,
                                    const REF_MV_BANK* ref_mv_bank, const WARP_PARAM_BANK* warp_bank,
                                    int parent_partition_rate, int max_recursion_depth) {
    AV2_COMMON* const  cm     = pcs->ppcs->av2_cm;
    MACROBLOCKD* const xd     = &ctx->av2x->e_mbd;
    const BLOCK_SIZE   bsize  = pc_tree->bsize;
    const int          mi_row = pc_tree->mi_row;
    const int          mi_col = pc_tree->mi_col;
    pc_tree->intra_region     = false;
    if (frame_is_intra_only(cm) || !cm->seq_params.enable_extended_sdp || cm->seq_params.monochrome ||
        !pcs->scs->sdp_ctrls.ext_sdp || (pcs->scs->sdp_ctrls.base_layer_only && pcs->temporal_layer_index > 0) ||
        ctx->pd_pass != PD_PASS_1 || pc_tree->tree_type != SHARED_PART ||
        pc_tree->region_type != MIXED_INTER_INTRA_REGION || !pc_tree->parent || !pc_tree->extended_sdp_allowed_flag ||
        !pc_tree->rdc.valid || !ctx->intra_ctrls.enable_intra || ctx->skip_intra ||
        !is_bsize_allowed_for_extended_sdp(bsize, PARTITION_HORZ) || max_recursion_depth == 0 ||
        AVMMAX(block_size_wide[bsize], block_size_high[bsize]) > pcs->scs->sdp_ctrls.max_region_size ||
        pc_tree->partition == PARTITION_NONE) {
        return;
    }
    // Partitions that code region_type at the node, with the INTRA_REGION rate added
    const int region_ctx                     = get_intra_region_context(bsize);
    int       region_cnt                     = 0;
    ctx->region_root_allowed[PARTITION_NONE] = false;
    ctx->region_root_rates[PARTITION_NONE]   = 0;
    for (PARTITION_TYPE p = PARTITION_HORZ; p < ALL_PARTITION_TYPES; p++) {
        ctx->region_root_allowed[p] =
            partition_allowed[p] &&
            svt_av2_region_type_coded(
                cm, 0, pc_tree->parent->region_type, pc_tree->extended_sdp_allowed_flag, bsize, p, mi_row, mi_col);
        ctx->region_root_rates[p] = ctx->region_root_allowed[p]
            ? partition_rates[p] + ctx->md_rate_est_ctx->mode_costs.region_type_cost[region_ctx][INTRA_REGION]
            : 0;
        region_cnt += ctx->region_root_allowed[p];
    }
    if (!region_cnt) {
        return;
    }
    // Early termination for Extended SDP:
    uint32_t total = 0, inter = 0;
    sdp_count_inter_blocks(pc_tree, &total, &inter);
    if (!total || inter * 2 > total) {
        return;
    }
    // and when intra does not beat inter by far in the intra blocks (ratio of their luma prediction distortions)
    if (pcs->scs->sdp_ctrls.region_intra_margin) {
        uint64_t intra_dist = 0, inter_dist = 0;
        sdp_intra_inter_dist(pc_tree, &intra_dist, &inter_dist);
        if (intra_dist && inter_dist * 100 <= intra_dist * pcs->scs->sdp_ctrls.region_intra_margin) {
            return;
        }
    }

    // Start from the node's entry state
    svt_aom_copy_neighbour_arrays(pcs, ctx, scratch_na_idx, MD_NEIGHBOR_ARRAY_INDEX, pc_tree);
    xd->ref_mv_bank     = *ref_mv_bank;
    xd->warp_param_bank = *warp_bank;
    xd->tree_type       = SHARED_PART;
    av2_mark_block_as_not_coded(xd, mi_row, mi_col, bsize, cm->sb_size);

    // Luma tree of the region
    if (!pc_tree->region_luma) {
        pc_tree->region_luma = svt_aom_alloc_pc_tree_node(
            cm, pc_tree->parent, pc_tree->index, bsize, mi_row, mi_col, LUMA_PART);
        pc_tree->region_luma->region_type               = INTRA_REGION;
        pc_tree->region_luma->is_region_root            = 1;
        pc_tree->region_luma->extended_sdp_allowed_flag = 0;
    }
    PC_TREE* const luma   = pc_tree->region_luma;
    luma->region_ref      = pc_tree;
    // the luma budget, a percentage of the normal tree cost (at 100 exact: chroma costs are not negative); only when
    // the luma follows the normal tree, so that both have the same blocks
    luma->region_budget   = pcs->scs->sdp_ctrls.region_cost_bound && pcs->scs->sdp_ctrls.region_follow_tree
        ? pc_tree->rdc.rd_cost * pcs->scs->sdp_ctrls.region_cost_bound / 100
        : INT64_MAX;
    const bool luma_valid = svt_av2_pick_partition(
        pcs, ctx, luma, NULL, mi_row, mi_col, parent_partition_rate, max_recursion_depth, INT64_MAX);
    if (luma_valid && luma->rdc.rd_cost < pc_tree->rdc.rd_cost) {
        svt_av2_sdp_copy_luma_mi_per_4x4(cm, mi_row, mi_col, mi_size_high[bsize], mi_size_wide[bsize]);
        if (!pc_tree->region_chroma) {
            pc_tree->region_chroma = svt_aom_alloc_pc_tree_node(cm, pc_tree, 0, bsize, mi_row, mi_col, CHROMA_PART);
            pc_tree->region_chroma->region_type = INTRA_REGION;
        }
        PC_TREE* const     chroma    = pc_tree->region_chroma;
        PictureBufferDesc* input_pic = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
        ctx->blk_geom                = get_blk_geom_mds(pcs->scs->blk_geom_mds, bsize);
        if (chroma->blk_data == NULL) {
            svt_aom_alloc_blk_struct(ctx, ctx->blk_geom, &chroma->chroma_ref_info, &chroma->blk_data);
        }
        ctx->blk_ptr = chroma->blk_data;
        init_block_data(ctx, chroma);
        xd->tree_type = CHROMA_PART;
        md_encode_chroma_block(pcs, ctx, chroma, input_pic, CFL_ALLOWED_FOR_CHROMA);
        chroma->tested_blk = true;
        chroma->partition  = PARTITION_NONE;

        const int64_t region_cost = luma->rdc.rd_cost + (int64_t)chroma->blk_data->cost;
        if (region_cost < pc_tree->rdc.rd_cost) {
            pc_tree->intra_region = true;
            pc_tree->rdc.rd_cost  = region_cost;
        }
    }
    xd->tree_type = pc_tree->tree_type;
    ctx->blk_ptr  = NULL;
    // A losing region is read by nothing else: the region try runs once per node (PD_PASS_1), and the
    // encode, the neighbour-array commit and the inter block count only read the regions that won
    if (!pc_tree->intra_region) {
        svt_aom_free_pc_tree_regions(pc_tree);
    }
}

bool svt_av2_pick_partition(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree,
                            const PARTITION_TREE* ptree_luma, int mi_row, int mi_col, int parent_partition_rate,
                            int max_recursion_depth, int64_t rd_budget) {
    AV2_COMMON*  cm      = pcs->ppcs->av2_cm;
    MACROBLOCKD* xd      = &ctx->av2x->e_mbd;
    const int    mi_rows = cm->mi_params.mi_rows;
    const int    mi_cols = cm->mi_params.mi_cols;
    // This should never be true for a properly bounded recursion. This check is added as a
    // safeguard, in case we try testing a block that is completely outside the picture boundaries.
    if (mi_row >= mi_rows || mi_col >= mi_cols) {
        return false;
    }
    // Skip the search of a block already searched in this pass if the earlier search shows that the block cannot
    // fit in the rd budget
    const bool check_revisit = rd_budget != INT64_MAX && use_revisit_check(pcs, ctx, pc_tree);
    if (check_revisit) {
        const int idx = sb_mi_idx(ctx, pc_tree);
        if (ctx->prev_rd_bound_state[pc_tree->bsize][idx] && ctx->prev_rd_bound[pc_tree->bsize][idx] >= rd_budget) {
            return false;
        }
    }
    // SDP: the partition contexts, coded-block maps and partition rules are those of the node's tree
    xd->tree_type          = pc_tree->tree_type;
    const bool chroma_tree = pc_tree->tree_type == CHROMA_PART;
    // SDP chroma tree: while it still shares the luma partitions (64x64 and above) the children follow the luma children
    const bool track_ptree_luma = chroma_tree &&
        is_luma_chroma_share_same_partition(CHROMA_PART, ptree_luma, pc_tree->bsize);

    // Pre-compute the rates for all partitions
    bool partition_allowed[ALL_PARTITION_TYPES] = {0};
    int  allowed_part_count                     = get_allowed_partitions(cm, pc_tree, ptree_luma, partition_allowed);
    // Extended SDP: the luma root of an intra region searches only the partitions that can code region_type at the node
    if (pc_tree->is_region_root) {
        allowed_part_count = 0;
        for (PARTITION_TYPE p = PARTITION_NONE; p < ALL_PARTITION_TYPES; p++) {
            partition_allowed[p] = ctx->region_root_allowed[p];
            allowed_part_count += partition_allowed[p];
        }
    }
    // Extended SDP: inside an intra region in inter frame
    const bool in_intra_region = !frame_is_intra_only(cm) && pc_tree->region_type == INTRA_REGION;
    // Multi-Pass PD: use PD_PASS_0's decision to constrain PD_PASS_1 search. The SDP chroma tree is searched in a
    // single pass, so the PD_PASS_0 decision (of the luma tree) does not apply to it.
    const bool use_pd0_info = ctx->pd_pass == PD_PASS_1 && pcs->ppcs->multi_pass_pd_level == MULTI_PASS_PD_ON &&
        !chroma_tree;
    bool       pd0_partition_allowed[ALL_PARTITION_TYPES];
    int        pd0_allowed_part_count = 0;
    if (use_pd0_info) {
        pd0_allowed_part_count = pd0_allowed_partitions(
            pcs, ctx, pc_tree, partition_allowed, allowed_part_count, pd0_partition_allowed);
    }
    // the partition this block chose if it was already searched in this pass.
    // PD_PASS_1 only: forcing in PD_PASS_0 would drop the no-split costs its refinement windows are derived from.
    // Not inside an extended-SDP intra region: the stored partitions are those of the normal tree.
    const bool reuse_prev = ctx->part_ctrls.reuse_prev_partition && ctx->pd_pass == PD_PASS_1 && !in_intra_region;
    const PARTITION_TYPE prev_partition = reuse_prev ? (PARTITION_TYPE)*prev_partition_entry(ctx, pc_tree)
                                                     : PARTITION_INVALID;

    // Pre-compute the rates for all partitions
    int partition_rates[ALL_PARTITION_TYPES] = {0};
    if (allowed_part_count > 1 && !pc_tree->is_region_root) {
        svt_aom_init_partition_costs(&ctx->av2x->e_mbd,
                                     pc_tree,
                                     pc_tree->tree_type,
                                     &ctx->md_rate_est_ctx->mode_costs,
                                     allowed_part_count,
                                     partition_allowed,
                                     partition_rates);
    }
    // Partition rates without region_type, for the Extended SDP intra region search
    int partition_rates_base[ALL_PARTITION_TYPES];
    svt_memcpy(partition_rates_base, partition_rates, sizeof(partition_rates));
    if (pc_tree->is_region_root) {
        svt_memcpy(partition_rates, ctx->region_root_rates, sizeof(partition_rates));
    }
    // Extended SDP: region_type is coded after the partition at eligible nodes and so its rate is part of the rate of each split partition
    if (cm->seq_params.enable_extended_sdp && pc_tree->extended_sdp_allowed_flag && !pc_tree->is_region_root) {
        const int is_sb_root = pc_tree->bsize == cm->sb_size;
        const int region_ctx = get_intra_region_context(pc_tree->bsize);
        for (PARTITION_TYPE p = PARTITION_HORZ; p < ALL_PARTITION_TYPES; p++) {
            if (partition_allowed[p] &&
                svt_av2_region_type_coded(cm,
                                          is_sb_root,
                                          pc_tree->parent ? pc_tree->parent->region_type : INTRA_REGION,
                                          pc_tree->extended_sdp_allowed_flag,
                                          pc_tree->bsize,
                                          p,
                                          mi_row,
                                          mi_col)) {
                partition_rates[p] +=
                    ctx->md_rate_est_ctx->mode_costs.region_type_cost[region_ctx][MIXED_INTER_INTRA_REGION];
            }
        }
    }

    // Extended SDP: inside an intra region, follow the partition of the normal tree at the same place (NONE where the
    // normal tree has no node). The rates above are those of the full set of allowed partitions.
    const PC_TREE* const region_ref = in_intra_region && pcs->scs->sdp_ctrls.region_follow_tree ? pc_tree->region_ref
                                                                                                : NULL;
    if (in_intra_region && pcs->scs->sdp_ctrls.region_follow_tree) {
        const PARTITION_TYPE ref_partition = region_ref ? region_ref->partition : PARTITION_NONE;
        if (ref_partition != PARTITION_INVALID && partition_allowed[ref_partition]) {
            for (PARTITION_TYPE p = PARTITION_NONE; p < ALL_PARTITION_TYPES; p++) {
                partition_allowed[p] = p == ref_partition;
            }
            allowed_part_count = 1;
        }
    }
    // if hbd_md is 0, we may still use 10bit lambda to generate final costs if we are bypassing encdec for 10bit content.
    const bool      used_10bit_at_mds3        = (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->bypass_encdec &&
                                                 svt_aom_do_md_recon(pcs->ppcs, ctx));
    const uint32_t  full_lambda               = ctx->hbd_md || used_10bit_at_mds3 ? ctx->rdmult_sb[SVT_10_BIT_MD]
                                                                                  : ctx->rdmult_sb[SVT_8_BIT_MD];
    PARTITION_TYPE  best_partition            = PARTITION_INVALID;
    bool            first_shape_tested        = false;
    REF_MV_BANK     ref_mv_bank_before_shapes = ctx->av2x->e_mbd.ref_mv_bank;
    WARP_PARAM_BANK warp_bank_before_shapes   = ctx->av2x->e_mbd.warp_param_bank;
    // Private neighbour-array scratch slot for THIS recursion frame. Must be depth-indexed (not a
    // single shared slot) since children recursed into below (svt_aom_pick_partition) may
    // themselves need to save/restore their own state at a deeper depth - using a shared slot would
    // let that nested save/restore clobber this frame's still-pending saved snapshot.
    const uint32_t scratch_na_idx = MD_NEIGHBOR_ARRAY_SCRATCH_BASE + (uint32_t)pc_tree->depth;
    assert(scratch_na_idx < NA_TOT_CNT && "MAX_MD_PARTITION_RECURSION_DEPTH exceeded - increase the constant (pcs.h)");
    // Save this node's entering ("no shape tested yet") neighbour-array state UP FRONT, before any
    // subblock of the FIRST shape is tested. This CANNOT be deferred until after subblock 0 has been
    // tested: subblock 0 is tested via a recursive svt_aom_pick_partition call which - if it further
    // subdivides - commits its own children's data into this same live array before returning, so
    // saving any later than this would capture an already-dirtied snapshot instead of the true
    // clean state needed to reset before trying the next shape.
    svt_aom_copy_neighbour_arrays(pcs, ctx, MD_NEIGHBOR_ARRAY_INDEX, scratch_na_idx, pc_tree);
    bool prune_ext_part[ALL_PARTITION_TYPES] = {false};
    bool part_searched[ALL_PARTITION_TYPES]  = {false};
    // cost of each searched shape, and whether its search ran to the end
    int64_t part_cost[ALL_PARTITION_TYPES]     = {0};
    bool    part_complete[ALL_PARTITION_TYPES] = {false};
    // NONE moves after HORZ/VERT for a block whose partition is not forced
    const bool forced_partition = allowed_part_count == 1 || (use_pd0_info && pd0_allowed_part_count == 1) ||
        prev_partition != PARTITION_INVALID;
    const bool search_none_after_rect = ctx->part_ctrls.adaptive_partition_search_order && !forced_partition &&
        bru_is_sb_active(cm, mi_col, mi_row) && svt_av2_try_none_after_rect(xd, cm, pc_tree->bsize, mi_row, mi_col);
    for (int part_idx = 0; part_idx < ALL_PARTITION_TYPES; part_idx++) {
        const PARTITION_TYPE partition = !search_none_after_rect ? (PARTITION_TYPE)part_idx
            : part_idx < PARTITION_VERT                          ? (PARTITION_TYPE)(part_idx + 1)
            : part_idx == PARTITION_VERT                         ? PARTITION_NONE
                                                                 : (PARTITION_TYPE)part_idx;
        if (partition == PARTITION_NONE && search_none_after_rect &&
            svt_av2_prune_none_after_rect(pc_tree, best_partition)) {
            continue;
        }
        update_ext_part_prunes(ctx,
                               cm,
                               pc_tree,
                               partition,
                               mi_row,
                               mi_col,
                               partition_allowed,
                               best_partition,
                               part_searched,
                               part_complete,
                               part_cost,
                               prune_ext_part);
        // Check if partition is allowed to be tested. Could be disallowed normatively, by PD_PASS_0's
        // decision, or by speed features
        if (!is_valid_av2_split_partition(pcs,
                                          ctx,
                                          pc_tree,
                                          partition,
                                          mi_row,
                                          mi_col,
                                          allowed_part_count,
                                          partition_allowed,
                                          best_partition,
                                          prune_ext_part,
                                          partition_rates,
                                          use_pd0_info,
                                          pd0_partition_allowed,
                                          pd0_allowed_part_count,
                                          max_recursion_depth,
                                          prev_partition)) {
            continue;
        }
        pc_tree->partition     = partition;
        int     partition_rate = partition_rates[partition];
        int64_t partition_cost = RDCOST(full_lambda, partition_rate, 0);
        // sub-blocks go one level down; extended shapes get the capped depth of get_ext_partitions_recur_depth()
        const int sub_recursion_depth = partition >= PARTITION_HORZ_3 && partition < PARTITION_SPLIT
            ? svt_av2_get_ext_partitions_recur_depth(
                  &ctx->part_ctrls, pc_tree->bsize, max_recursion_depth, partition >= PARTITION_HORZ_4A)
            : max_recursion_depth - 1;

        bool      valid_partition = true;
        const int sub_blocks      = svt_aom_num_av2_partition_subblocks(partition);
        for (int i = 0; i < sub_blocks; ++i) {
            int        mi_row_offset;
            int        mi_col_offset;
            BLOCK_SIZE subsize;
            svt_aom_get_av2_partition_subblock_info(
                i, pc_tree->bsize, partition, &mi_row_offset, &mi_col_offset, &subsize);

            // if block fully outside pic, don't process. Mark it 'pseudo coded' (is_mi_coded = 2)
            // so the local IntraBC range check (av2_is_dv_valid) treats these boundary blocks as
            // visited-but-not-coded, matching the AVM reference.
            if (mi_row + mi_row_offset >= mi_rows || mi_col + mi_col_offset >= mi_cols) {
                av2_mark_block_as_pseudo_coded(
                    xd, mi_row + mi_row_offset, mi_col + mi_col_offset, subsize, cm->sb_size);
                continue;
            }

            // Check current depth cost; if larger than parent, exit early
            if (pc_tree->rdc.valid) {
                const int th = (i == 0)
                    ? (ctx->part_ctrls.current_depth_split_cost_th == 0 ? 1000
                                                                        : ctx->part_ctrls.current_depth_split_cost_th)
                    : (ctx->part_ctrls.current_depth_early_exit_th == 0 ? 1000
                                                                        : ctx->part_ctrls.current_depth_early_exit_th);
                if ((pc_tree->rdc.rd_cost * th) <= (partition_cost * 1000)) {
                    valid_partition = false;
                    break;
                }
            }
            if (pc_tree->parent && pc_tree->parent->rdc.valid) {
                int64_t        parent_partition_cost = RDCOST(full_lambda, parent_partition_rate, 0);
                const int      th                    = (i == 0)
                    ? (ctx->part_ctrls.parent_depth_split_cost_th == 0 ? 1000
                                                                       : ctx->part_ctrls.parent_depth_split_cost_th)
                    : (ctx->part_ctrls.parent_depth_early_exit_th == 0 ? 1000
                                                                       : ctx->part_ctrls.parent_depth_early_exit_th);
                if ((pc_tree->parent->rdc.rd_cost * th) <= ((partition_cost + parent_partition_cost) * 1000)) {
                    valid_partition = false;
                    break;
                }
            }
            // Extended SDP: stop an intra region shape at its budget (exact at 100%: it can no longer win)
            if (partition_cost >= pc_tree->region_budget) {
                valid_partition = false;
                break;
            }
            // searched only once a sub-block gets past the split cost checks above
            part_searched[partition] = true;

            if (first_shape_tested && i == 0) {
                //each shape should start with the same ref_mv_bank and warp_param_bank (the same as the square).
                ctx->av2x->e_mbd.ref_mv_bank     = ref_mv_bank_before_shapes;
                ctx->av2x->e_mbd.warp_param_bank = warp_bank_before_shapes;
                // Copy info of SQ block
                svt_aom_copy_neighbour_arrays( //restore this node's saved scratch snapshot into the live array after done last ns block
                    pcs,
                    ctx,
                    scratch_na_idx,
                    MD_NEIGHBOR_ARRAY_INDEX,
                    pc_tree);

                av2_mark_block_as_not_coded(xd, mi_row, mi_col, pc_tree->bsize, cm->sb_size);
            }

            if (partition == PARTITION_NONE) {
                PictureBufferDesc* input_pic = ctx->hbd_md ? pcs->input_frame16bit : pcs->ppcs->enhanced_pic;
                // Get the blk_geom and blk_ptr for the current block within the shape being tested
                ctx->blk_geom = get_blk_geom_mds(pcs->scs->blk_geom_mds, pc_tree->bsize);
                // Allocate the BlkStruct on the fly the first time this block (shape/nsi/depth combination)
                // is tested; it will be freed once the SB has been encoded (see svt_aom_encode_sb call site).
                if (pc_tree->blk_data == NULL) {
                    svt_aom_alloc_blk_struct(ctx, ctx->blk_geom, &pc_tree->chroma_ref_info, &pc_tree->blk_data);
                }
                ctx->blk_ptr = pc_tree->blk_data;

                init_block_data(ctx, pc_tree);

                // encode the current block
                // TODO: Add check for redundant blocks, then copy the data from redundant blk
                if (chroma_tree) {
                    const CFL_ALLOWED_FOR_SDP_TYPE cfl_allowed = pc_tree->is_cfl_allowed_for_this_chroma_partition |
                        is_cfl_allowed_for_sdp(cm, xd, ptree_luma, PARTITION_NONE, pc_tree->bsize);
                    md_encode_chroma_block(pcs, ctx, pc_tree, input_pic, cfl_allowed);
                } else {
                    md_encode_block(pcs, ctx, pc_tree, input_pic);
                }

                pc_tree->tested_blk = true;

                // Deblock-aware NONE cost (avm none_partition_search): lower the NONE distortion by
                // what deblocking its top/left edges removes. avm's 9/8 NONE budget has no SVT
                // counterpart: NONE is searched first here, with no incumbent cost to scale.
                if (!chroma_tree && dlk_rd_allowed(pcs, ctx, pc_tree)) {
                    const int64_t offset = get_dist_offset_by_deblock(pcs, ctx, pc_tree);
                    if (offset) {
                        BlkStruct* const blk      = pc_tree->blk_data;
                        const int64_t    new_dist = AVMMAX((int64_t)blk->full_dist + offset, 0);
                        blk->cost += (uint64_t)((new_dist - (int64_t)blk->full_dist) * (1 << RDDIV_BITS));
                        blk->full_dist = (uint64_t)new_dist;
                    }
                }

                partition_cost += pc_tree->blk_data->cost;
            } else {
                // Allocate the child pc_tree node on the fly, the first time it's tested.
                if (!pc_tree->split[partition][i]) {
                    pc_tree->split[partition][i] = svt_aom_alloc_pc_tree_node(
                        cm, pc_tree, i, subsize, mi_row + mi_row_offset, mi_col + mi_col_offset, pc_tree->tree_type);
                    if (chroma_tree) {
                        pc_tree->split[partition][i]->is_cfl_allowed_for_this_chroma_partition =
                            pc_tree->is_cfl_allowed_for_this_chroma_partition |
                            is_cfl_allowed_for_sdp(cm, xd, ptree_luma, partition, pc_tree->bsize);
                    }
                }
                pc_tree->split[partition][i]->region_ref = region_ref && region_ref->partition == partition
                    ? region_ref->split[partition][i]
                    : NULL;
                // the budget left to the sub-block (none outside a bounded intra region)
                pc_tree->split[partition][i]->region_budget = pc_tree->region_budget == INT64_MAX
                    ? INT64_MAX
                    : pc_tree->region_budget - partition_cost;
                // rd budget of the sub-block: what is left of the best cost of this node
                const int64_t sub_rd_budget  = pc_tree->rdc.valid ? (int64_t)pc_tree->rdc.rd_cost - partition_cost
                                                                  : INT64_MAX;
                const bool    valid_subblock = svt_av2_pick_partition(pcs,
                                                                      ctx,
                                                                      pc_tree->split[partition][i],
                                                                      track_ptree_luma ? ptree_luma->sub_tree[i] : NULL,
                                                                      mi_row + mi_row_offset,
                                                                      mi_col + mi_col_offset,
                                                                      partition_rate,
                                                                      sub_recursion_depth,
                                                                      sub_rd_budget);

                if (!valid_subblock) {
                    // If subblock is invalid, then suit processing this partition (all subblocks must
                    // be valid for partition to be selected).
                    valid_partition = false;
                    break;
                }
                partition_cost += pc_tree->split[partition][i]->rdc.rd_cost;
            }
        }

        first_shape_tested = true;
        part_cost[partition]     = partition_cost;
        part_complete[partition] = valid_partition;

        const PARTITION_TYPE prev_best_partition = best_partition;
        if (valid_partition) {
            // The two sides of this node's own decision, kept for the refinement derivation
            // (svt_aom_record_pd0_info) and read by nothing else
            RD_INFO* const partition_rdc = partition == PARTITION_NONE ? &pc_tree->no_split_rdc
                                                                       : &pc_tree->best_split_rdc;

            // Keep the best no-split or split cost for this node
            if (!partition_rdc->valid || partition_cost < partition_rdc->rd_cost) {
                partition_rdc->rd_cost = partition_cost;
                partition_rdc->valid   = 1;
            }

            // Only get here if all partitions are valid (and/or out of bounds).
            if (!pc_tree->rdc.valid || partition_cost < pc_tree->rdc.rd_cost) {
                best_partition       = partition;
                pc_tree->rdc.rd_cost = partition_cost;
                pc_tree->rdc.valid   = 1;
            }
        }

        // Release shapes that can no longer win. ctx->blk_ptr may point into a losing shape.
        if (partition != best_partition && partition != PARTITION_NONE) {
            svt_aom_free_pc_tree_shape(pc_tree, partition);
            ctx->blk_ptr = NULL;
        } else if (partition == best_partition && prev_best_partition != partition) {
            svt_aom_free_pc_tree_shape(pc_tree, prev_best_partition);
        }
    }

    // After searching all partitions, set the chosen partition
    pc_tree->partition = best_partition;

    // Extended SDP: try the node as an intra region
    if (pc_tree->partition != PARTITION_INVALID) {
        sdp_search_intra_region(pcs,
                                ctx,
                                pc_tree,
                                partition_allowed,
                                partition_rates_base,
                                scratch_na_idx,
                                &ref_mv_bank_before_shapes,
                                &warp_bank_before_shapes,
                                parent_partition_rate,
                                max_recursion_depth);
    }

    // Re-commit the neighbour-array/mi_grid state for the final chosen partition's entire
    // subtree. This is required (not just for a PARTITION_NONE leaf at this exact node) because
    // testing later shapes (e.g. VERT, tested after HORZ) recurses into their own subblocks, which
    // commit their own data into the same shared neighbour arrays/mi_grid as soon as they resolve
    // to PARTITION_NONE - potentially overwriting data already committed by an earlier, ultimately
    // winning shape's subblocks. Only skip this if no partition was found valid at all.
    if (pc_tree->partition != PARTITION_INVALID) {
        md_update_all_neighbour_arrays_recursive(pcs, ctx, pc_tree);
        // remember this block's partition for its next visit in this pass
        if (reuse_prev) {
            *prev_partition_entry(ctx, pc_tree) = (uint8_t)pc_tree->partition;
        }
        // Drop what the chosen shape does not use: untested shapes left from PD_PASS_0, and the NONE data.
        for (PARTITION_TYPE partition = PARTITION_HORZ; partition < ALL_PARTITION_TYPES; partition++) {
            if (partition != pc_tree->partition) {
                svt_aom_free_pc_tree_shape(pc_tree, partition);
            }
        }
        if (pc_tree->partition != PARTITION_NONE) {
            svt_aom_free_blk_struct(&pc_tree->blk_data);
            pc_tree->tested_blk = false;
        }
        // Extended SDP: a winning intra region is what the encode and the neighbour-array commits read
        if (pc_tree->intra_region) {
            svt_aom_free_pc_tree_blk_data(pc_tree, true);
        }
    }
    if (check_revisit) {
        update_prev_rd_bound(ctx, pc_tree, pc_tree->rdc.valid, pc_tree->rdc.rd_cost, rd_budget);
    }
    return pc_tree->rdc.valid;
}
