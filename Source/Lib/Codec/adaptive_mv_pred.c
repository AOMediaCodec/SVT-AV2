/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at www.aomedia.org/license/patent.
*/

#include <string.h>

#include "definitions.h"
#include "adaptive_mv_pred.h"
#include "svt_av2.h"
#include "md_process.h"
#include "common_utils.h"
#include "entropy_coding.h"
#include "inter_prediction.h"
#include "aom_dsp_rtcd.h"
#include "md_process.h"
#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/encoder/av2_quantize.h"
#include "avm_compat/avm_dsp/avm_dsp_common.h"
#include "avm_compat/av2/common/av2_common_int.h"

void span_submv(const AV2_COMMON* cm, SUBMB_INFO** submi, int mi_row, int mi_col, BLOCK_SIZE bsize, int ref);
void assign_warpmv(const AV2_COMMON* cm, SUBMB_INFO** submi, BLOCK_SIZE bsize, WarpedMotionParams* wm_params,
                   int mi_row, int mi_col, int ref);

int  svt_av2_get_spatial_seg_prediction(PictureControlSet* pcs, MacroBlockD* xd, uint32_t blk_org_x, uint32_t blk_org_y,
                                        int* cdf_index);
void svt_av2_update_segmentation_map(PictureControlSet* pcs, BLOCK_SIZE bsize, uint32_t blk_org_x, uint32_t blk_org_y,
                                     uint8_t segment_id);

typedef struct Pos {
    int32_t row;
    int32_t col;
} Pos;

// clang-format on
void av2_tile_init(TileInfo* tile, const AV2_COMMON* cm, int row, int col);

static AVM_INLINE void set_offsets(AV2_COMMON* const cm, MACROBLOCKD* const xd, BLOCK_SIZE bsize, int mi_row,
                                   int mi_col, int bw, int bh, int x_inside_boundary, int y_inside_boundary,
                                   const PC_TREE* parent, int index) {
    const int                         num_planes = av2_num_planes(cm);
    const CommonModeInfoParams* const mi_params  = &cm->mi_params;
    const TileInfo* const             tile       = &xd->tile;

    xd->bd = cm->seq_params.bit_depth;
    av2_setup_block_planes(xd, cm->seq_params.subsampling_x, cm->seq_params.subsampling_y, num_planes);

    set_mi_offsets(mi_params, xd, mi_row, mi_col, x_inside_boundary, y_inside_boundary);
    xd->mi_stride = cm->mi_params.mi_stride;
    // Setting the CCTX pointer for luma tree to avoid crash due to NULL pointer
    if (xd->tree_type == LUMA_PART) {
        xd->cctx_type_map = mi_params->cctx_type_map + get_mi_grid_idx(mi_params, mi_row, mi_col);
    }

    xd->mi[0]->sb_type[xd->tree_type == CHROMA_PART] = bsize;
    if (xd->tree_type == SHARED_PART) {
        // This is done in libavm, but not in this function
        xd->mi[0]->sb_type[PLANE_TYPE_UV] = bsize;
    }
    if (xd->tree_type != CHROMA_PART) {
        xd->mi[0]->mi_row_start = mi_row;
        xd->mi[0]->mi_col_start = mi_col;
    }
#if CONFIG_RD_DEBUG
    xd->mi[0]->mi_row = mi_row;
    xd->mi[0]->mi_col = mi_col;
#endif

    // SDP: the luma tree is searched like a shared tree
    if (xd->tree_type != CHROMA_PART) {
        // all 4x4 mi in a block point to the top-left of the block
        assert(x_inside_boundary && y_inside_boundary);
        for (int x = 1; x < x_inside_boundary; ++x) {
            xd->mi[x] = xd->mi[0];
        }
        int idx = mi_params->mi_stride;
        for (int y = 1; y < y_inside_boundary; ++y) {
            memcpy(&xd->mi[idx], &xd->mi[0], x_inside_boundary * sizeof(xd->mi[0]));
            idx += mi_params->mi_stride;
        }
    }

    CHROMA_REF_INFO* chroma_ref_info = &xd->mi[0]->chroma_ref_info;
    set_chroma_ref_info(xd->tree_type,
                        mi_row,
                        mi_col,
                        index,
                        bsize,
                        chroma_ref_info,
                        parent ? &parent->chroma_ref_info : NULL,
                        parent ? parent->bsize : BLOCK_INVALID,
                        parent ? parent->partition : PARTITION_NONE,
                        xd->plane[1].subsampling_x,
                        xd->plane[1].subsampling_y);
    set_plane_n4(xd, bw, bh, num_planes, chroma_ref_info);
    set_entropy_context(xd, mi_row, mi_col, num_planes, chroma_ref_info);

    // Distance of Mb to the various image edges. These are specified to 8th pel
    // as they are always compared to values that are in 1/8th pel units
    set_mi_row_col(cm, xd, tile, mi_row, bh, mi_col, bw, mi_params->mi_rows, mi_params->mi_cols, chroma_ref_info);
    xd->mi[0]->chroma_mi_row_start = mi_row;
    xd->mi[0]->chroma_mi_col_start = mi_col;
    // CCTX types are coded from the chroma-ref base, so the block's cctx_type_map starts there
    if (xd->tree_type != LUMA_PART && xd->is_chroma_ref) {
        int row_offset, col_offset;
        get_chroma_mi_offsets(xd, &row_offset, &col_offset);
        xd->cctx_type_map -= row_offset * xd->cctx_type_map_stride + col_offset;
    }

    //av2_setup_dst_planes(xd->plane, &cm->cur_frame->buf, mi_row, mi_col, 0,
    //                     num_planes, chroma_ref_info);
}

// Initialize sub-MI blocks with zero MVs at the start of block processing.
// This is necessary to ensure xd->submi is in a clean state before any mode
// evaluation, particularly important for warp modes where assign_warpmv() will
// populate per-8x8 warped MVs.
static AVM_INLINE void init_submi(MACROBLOCKD* const xd, const AV2_COMMON* cm, int mi_row, int mi_col,
                                  BLOCK_SIZE bsize) {
    xd->submi[0]->mv[0].as_int = xd->submi[0]->mv[1].as_int = 0;
    span_submv(cm, xd->submi, mi_row, mi_col, bsize, 0);
    span_submv(cm, xd->submi, mi_row, mi_col, bsize, 1);
}

static AVM_INLINE void setup_src_planes(PictureControlSet* pcs, ModeDecisionContext* ctx) {
    MACROBLOCK* const  x               = ctx->av2x;
    PictureBufferDesc* input_pic16b    = pcs->input_frame16bit;
    const uint32_t     y_origin_index  = (uint32_t)ctx->blk_org_x + (uint32_t)ctx->blk_org_y * input_pic16b->y_stride;
    const uint32_t     uv_origin_index = ((uint32_t)ctx->round_origin_x >> 1) +
        ((uint32_t)ctx->round_origin_y >> 1) * input_pic16b->u_stride;

    for (int32_t plane = 0; plane < 3; ++plane) {
        const uint32_t origin_index = (plane == 0) ? y_origin_index : uv_origin_index;
        const uint32_t width        = input_pic16b->width >> (plane != 0);
        const uint32_t height       = input_pic16b->height >> (plane != 0);
        uint16_t*      src_base     = (uint16_t*)input_pic16b->buffer[plane];

        x->plane[plane].src.buf         = src_base + origin_index;
        x->plane[plane].src.buf0        = src_base;
        x->plane[plane].src.stride      = input_pic16b->stride[plane];
        x->plane[plane].src.width       = width;
        x->plane[plane].src.height      = height;
        x->plane[plane].src.crop_width  = width;
        x->plane[plane].src.crop_height = height;
    }

    // The TX path of the 8-bit MD codes through the 8-bit views
    x->e_mbd.lbd_px = !ctx->hbd_md;
    // The 8-bit views of the source, for the TX path of the 8-bit MD
    if (!ctx->hbd_md) {
        const PictureBufferDesc* const input_pic = pcs->ppcs->enhanced_pic;
        const uint32_t y_origin_index8  = (uint32_t)ctx->blk_org_x + (uint32_t)ctx->blk_org_y * input_pic->y_stride;
        const uint32_t uv_origin_index8 = ((uint32_t)ctx->round_origin_x >> 1) +
            ((uint32_t)ctx->round_origin_y >> 1) * input_pic->u_stride;
        for (int32_t plane = 0; plane < 3; ++plane) {
            x->plane[plane].src.buf8    = input_pic->buffer[plane] + (plane == 0 ? y_origin_index8 : uv_origin_index8);
            x->plane[plane].src.stride8 = input_pic->stride[plane];
        }
    }
}

void svt_aom_init_xd(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* pc_tree) {
    {
        AV2_COMMON* const  cm     = pcs->ppcs->av2_cm;
        MACROBLOCK* const  x      = ctx->av2x;
        int32_t            mi_row = ctx->blk_org_y >> MI_SIZE_LOG2;
        int32_t            mi_col = ctx->blk_org_x >> MI_SIZE_LOG2;
        BLOCK_SIZE         bsize       = ctx->blk_geom->bsize;
        const int          bw     = mi_size_wide[bsize];
        const int          bh     = mi_size_high[bsize];
        const int          x_mis  = AVMMIN(bw, cm->mi_params.mi_cols - mi_col);
        const int          y_mis  = AVMMIN(bh, cm->mi_params.mi_rows - mi_row);
        MACROBLOCKD* const xd     = &x->e_mbd;
        // The tree type of the node being coded
        xd->tree_type                  = pc_tree->tree_type;
        const bool chroma_tree         = xd->tree_type == CHROMA_PART;
        xd->is_cfl_allowed_in_sdp = CFL_ALLOWED_FOR_CHROMA;
        xd->reduced_tx_part_set        = cm->seq_params.reduced_tx_part_set;
        xd->global_motion         = cm->global_motion;
        xd->block_ref_scale_factors[0] = &cm->sf_identity;
        xd->block_ref_scale_factors[1] = &cm->sf_identity;
        // cost tables used for RDOQ/coeff rate est. and IFS (possibly other places as well)
        x->coeff_costs = &ctx->md_rate_est_ctx->coeff_costs;
        x->mode_costs  = &ctx->md_rate_est_ctx->mode_costs;
        x->mv_costs    = &ctx->md_rate_est_ctx->mv_costs;
        x->rdmult      = (int)(ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD]);
        av2_set_mv_limits(&cm->mi_params, &x->mv_limits, mi_row, mi_col, bh, bw, AVM_BORDER_IN_PIXELS);
        av2_tile_init(&xd->tile, cm, 0, 0); //TODO: get from sb
        set_offsets(cm, xd, bsize, mi_row, mi_col, bw, bh, x_mis, y_mis, pc_tree->parent, pc_tree->index);

        // The tree the mode info belongs to. Initialize the chroma related parameters
        xd->mi[0]->tree_type = xd->tree_type;
        if (chroma_tree) {
            xd->mi[0]->uv_mode                           = UV_DC_PRED;
            xd->mi[0]->uv_mode_idx                       = 0;
            xd->mi[0]->angle_delta[PLANE_TYPE_UV]        = 0;
            xd->mi[0]->cfl_idx                           = 0;
            xd->mi[0]->cfl_alpha_signs                   = 0;
            xd->mi[0]->cfl_alpha_idx                     = 0;
            xd->mi[0]->mh_dir                            = 0;
            xd->mi[0]->skip_txfm[1]                      = 0;
            xd->mi[0]->use_intrabc[1]                    = 0;
            xd->mi[0]->palette_mode_info.palette_size[1] = 0;
            xd->mi[0]->use_dpcm_uv                       = 0;
            xd->mi[0]->dpcm_mode_uv                      = 0;
            setup_src_planes(pcs, ctx);
            x->delta_qindex = ctx->qp_index - cm->quant_params.base_qindex;
            av2_frame_init_quantizer(cm, pcs->ppcs->scs->enc_ctx->enc_quant_dequant_params, x);
            xd->is_mi_coded[0]     = ctx->is_mi_coded[0];
            xd->is_mi_coded[1]     = ctx->is_mi_coded[1];
            xd->is_mi_coded_stride = ctx->is_mi_coded_stride;
            return;
        }

        // Initialize submi grid with zero MVs for clean state during candidate evaluation
        // This ensures warped MVs computed by assign_warpmv() start from a known state
        init_submi(xd, cm, mi_row, mi_col, bsize);

        xd->mi[0]->segment_id               = 0;
        xd->mi[0]->motion_mode              = SIMPLE_TRANSLATION;
        xd->mi[0]->interp_fltr              = 0;
        xd->mi[0]->cwp_idx                  = CWP_EQUAL;
        xd->mi[0]->refinemv_flag            = 0;
        xd->mi[0]->jmvd_scale_mode          = 0;
        xd->mi[0]->use_amvd                 = 0;
        xd->mi[0]->region_type              = pc_tree->region_type;
        xd->mi[0]->sb_root_partition_info   = pc_tree->sb_root_partition_info;
        xd->mi[0]->joint_y_mode_delta_angle = 0;
        xd->mi[0]->use_intra_dip            = 0;
        xd->mi[0]->use_wedge_interintra     = 0;
        xd->mi[0]->warp_inter_intra         = 0;
        xd->mi[0]->ref_frame[0]             = NONE_FRAME;
        xd->mi[0]->ref_frame[1]             = NONE_FRAME;
        xd->mi[0]->morph_pred               = 0;
        // Some mbmi partitioning-related fields are set in set_offsets(). Those bsize settings
        // are the same for all candidates of this block, so they must be copied/updated for
        // every candidate. They include mbmi.sb_type[PLANE_TYPE_Y], mbmi.sb_type[PLANE_TYPE_UV],
        // and mbmi.chroma_ref_info.bsize_base. More may be updated/added in the future.
        // Set other fields to be copied to mbmi of all candidates from xd->mi[0].
        xd->mi[0]->tx_partition_type[0] = TX_PARTITION_NONE;
        xd->mi[0]->txb_idx              = 0;
        xd->mi[0]->skip_txfm[0]         = 0;
        xd->mi[0]->skip_txfm[1]         = 0;
        xd->mi[0]->skip_mode            = 0;
        // get_cfl_ctx will check if the neighbour blocks have uv_mode == UV_CFL_PRED. Therefore, set
        // uv_mode for all candidates (even for inter).
        xd->mi[0]->uv_mode = UV_DC_PRED;
        // Setting mrl_index and multi_line_mrl for all candidates
        xd->mi[0]->mrl_index                         = 0;
        xd->mi[0]->multi_line_mrl                    = 0;
        xd->mi[0]->use_intrabc[0]                    = 0;
        xd->mi[0]->use_intrabc[1]                    = 0;
        xd->mi[0]->palette_mode_info.palette_size[0] = 0;
        xd->mi[0]->palette_mode_info.palette_size[1] = 0;
        xd->mi[0]->fsc_mode[0]                       = 0;
        xd->mi[0]->fsc_mode[1]                       = 0;

        setup_src_planes(pcs, ctx);

        x->delta_qindex = ctx->qp_index - cm->quant_params.base_qindex;

        av2_frame_init_quantizer(cm, pcs->ppcs->scs->enc_ctx->enc_quant_dequant_params, x);

        xd->mi[0]->current_qindex = x->qindex_without_seg_delta;

        xd->is_mi_coded[0]     = ctx->is_mi_coded[0];
        xd->is_mi_coded[1]     = ctx->is_mi_coded[1];
        xd->is_mi_coded_stride = ctx->is_mi_coded_stride;
    }
    SV1_TileInfo* tile = &ctx->sb_ptr->tile_info;

    int32_t       mi_row = ctx->blk_org_y >> MI_SIZE_LOG2;
    int32_t       mi_col = ctx->blk_org_x >> MI_SIZE_LOG2;
    Av1Common*    cm     = pcs->ppcs->av1_cm;
    MacroBlockD*  xd     = ctx->blk_ptr->av1xd;
    BLOCK_SIZE    bsize  = ctx->blk_geom->bsize;
    const int32_t bw     = mi_size_wide[bsize];
    const int32_t bh     = mi_size_high[bsize];

    xd->n4_w = ctx->blk_geom->bwidth >> MI_SIZE_LOG2;
    xd->n4_h = ctx->blk_geom->bheight >> MI_SIZE_LOG2;

    xd->mi_row            = mi_row;
    xd->mi_col            = mi_col;
    xd->mb_to_top_edge    = -GET_MV_SUBPEL(mi_row * MI_SIZE);
    xd->mb_to_bottom_edge = GET_MV_SUBPEL((cm->mi_rows - bh - mi_row) * MI_SIZE);
    xd->mb_to_left_edge   = -GET_MV_SUBPEL(mi_col * MI_SIZE);
    xd->mb_to_right_edge  = GET_MV_SUBPEL((cm->mi_cols - bw - mi_col) * MI_SIZE);
    xd->up_available      = (mi_row > tile->mi_row_start);
    xd->left_available    = (mi_col > tile->mi_col_start);

    xd->n8_h        = bh;
    xd->n8_w        = bw;
    xd->is_sec_rect = 0;
    if (xd->n8_w < xd->n8_h) {
        // Only mark is_sec_rect as 1 for the last block.
        // For SV1_PARTITION_VERT_4, it would be (0, 0, 0, 1);
        // For other partitions, it would be (0, 1).
        if (!((mi_col + xd->n8_w) & (xd->n8_h - 1))) {
            xd->is_sec_rect = 1;
        }
    }

    if (xd->n8_w > xd->n8_h) {
        if (mi_row & (xd->n8_w - 1)) {
            xd->is_sec_rect = 1;
        }
    }

    xd->tile.mi_col_start = tile->mi_col_start;
    xd->tile.mi_col_end   = tile->mi_col_end;
    xd->tile.mi_row_start = tile->mi_row_start;
    xd->tile.mi_row_end   = tile->mi_row_end;

    xd->mi_stride        = pcs->mi_stride;
    const int32_t offset = mi_row * xd->mi_stride + mi_col;
    // mip offset may be different from grid offset when 4x4 blocks are disallowed
    const int32_t mip_offset = (mi_row >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) *
            (xd->mi_stride >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) +
        (mi_col >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames));
    pcs->mi_grid_base[offset] = pcs->mip + mip_offset;
    xd->mi                    = pcs->mi_grid_base + offset;

    xd->above_mbmi = (xd->up_available) ? xd->mi[-(xd->mi_stride)] : NULL;
    xd->left_mbmi  = (xd->left_available) ? xd->mi[-1] : NULL;
    if (!ctx->skip_intra || ctx->inter_intra_comp_ctrls.enabled) {
        const uint8_t ss_x = 1, ss_y = 1;
        xd->chroma_up_available   = bh < 2 /*mi_size_wide[BLOCK_8X8]*/ ? (mi_row - 1) > xd->tile.mi_row_start
                                                                       : xd->up_available;
        xd->chroma_left_available = bw < 2 /*mi_size_high[BLOCK_8X8]*/ ? (mi_col - 1) > xd->tile.mi_col_start
                                                                       : xd->left_available;

        const int chroma_ref = ((mi_row & 0x01) || !(bh & 0x01)) && ((mi_col & 0x01) || !(bw & 0x01));

        // To help calculate the "above" and "left" chroma blocks, note that the
        // current block may cover multiple luma blocks (eg, if partitioned into
        // 4x4 luma blocks).
        // First, find the top-left-most luma block covered by this chroma block
        int32_t base_mbmi_offset = -(mi_row & ss_y) * xd->mi_stride - (mi_col & ss_x);

        // Then, we consider the luma region covered by the left or above 4x4 chroma
        // prediction. We want to point to the chroma reference block in that
        // region, which is the bottom-right-most mi unit.
        // This leads to the following offsets:
        // AV2 3-way/4-way can place a 2+ mi tall (wide) block on an odd row (col): keep the read in the tile
        xd->chroma_above_mbmi = (xd->chroma_up_available && chroma_ref &&
                                 mi_row - (mi_row & ss_y) > xd->tile.mi_row_start)
            ? xd->mi[base_mbmi_offset - xd->mi_stride + ss_x]
            : NULL;

        xd->chroma_left_mbmi = (xd->chroma_left_available && chroma_ref &&
                                mi_col - (mi_col & ss_x) > xd->tile.mi_col_start)
            ? xd->mi[base_mbmi_offset + ss_y * xd->mi_stride - 1]
            : NULL;
    }
}

void svt_aom_update_mi_map_enc_dec(BlkStruct* blk_ptr, ModeDecisionContext* ctx, PictureControlSet* pcs) {
    // Update only the data in the top left block of the partition, because all other mi_blocks
    // point to the top left mi block of the partition
    MbModeInfo* mbmi = blk_ptr->av1xd->mi[0];

    if (pcs->ppcs->frm_hdr.segmentation_params.segmentation_enabled) {
        int blk_org_x = ctx->blk_org_x;
        int blk_org_y = ctx->blk_org_y;
        if (!blk_ptr->block_has_coeff) {
            // predict and update segment id if current coding block has no ceoff
            int cdf_num;

            blk_ptr->segment_id = svt_av2_get_spatial_seg_prediction(
                pcs, blk_ptr->av1xd, blk_org_x, blk_org_y, &cdf_num);
        }
        // update segment id map so svt_av2_get_spatial_seg_prediction() can use the map to predict segment id.
        svt_av2_update_segmentation_map(pcs, ctx->blk_geom->bsize, blk_org_x, blk_org_y, blk_ptr->segment_id);
        mbmi->segment_id = blk_ptr->segment_id;
    }
}

// Restores the block's reference MV stack into xd so AVM update_stats()
// can be called unmodified.
void svt_aom_restore_ref_mv_stack(MACROBLOCKD* xd, const MB_MODE_INFO_EXT_FRAME* mbmi_ext_frame,
                                  const MB_MODE_INFO* mbmi) {
    if (has_second_drl(mbmi)) {
        for (int ref_idx = 0; ref_idx < 2; ++ref_idx) {
            const MV_REFERENCE_FRAME rf = mbmi->ref_frame[ref_idx];
            svt_memcpy(xd->ref_mv_stack[rf],
                       mbmi_ext_frame->ref_mv_stack[ref_idx],
                       sizeof(mbmi_ext_frame->ref_mv_stack[ref_idx]));
            xd->ref_mv_count[rf] = mbmi_ext_frame->ref_mv_count[ref_idx];
        }
    } else {
        const int8_t ref_frame_type = av2_ref_frame_type(mbmi->ref_frame);
        svt_memcpy(
            xd->ref_mv_stack[ref_frame_type], mbmi_ext_frame->ref_mv_stack[0], sizeof(mbmi_ext_frame->ref_mv_stack[0]));
        xd->ref_mv_count[ref_frame_type] = mbmi_ext_frame->ref_mv_count[0];
    }

    svt_memcpy(xd->global_mvs, mbmi_ext_frame->global_mvs, sizeof(mbmi_ext_frame->global_mvs));
}

void svt_copy_mi_map_grid_c(MbModeInfo** mi_grid_ptr, uint32_t mi_stride, uint8_t num_rows, uint8_t num_cols) {
    MbModeInfo* target = mi_grid_ptr[0];
    if (num_cols == 1) {
        for (uint8_t mi_y = 0; mi_y < num_rows; mi_y++) {
            const int32_t mi_idx = 0 + mi_y * mi_stride;
            // width is 1 block (corresponds to block width 4)
            mi_grid_ptr[mi_idx] = target;
        }
    } else if (num_cols == 2) {
        for (uint8_t mi_y = 0; mi_y < num_rows; mi_y++) {
            const int32_t mi_idx = 0 + mi_y * mi_stride;
            // width is 2 blocks, so can copy 2 at once (corresponds to block width 8)
            mi_grid_ptr[mi_idx]     = target;
            mi_grid_ptr[mi_idx + 1] = target;
        }
    } else {
        for (uint8_t mi_y = 0; mi_y < num_rows; mi_y++) {
            for (uint8_t mi_x = 0; mi_x < num_cols; mi_x += 4) {
                const int32_t mi_idx = mi_x + mi_y * mi_stride;
                // width is >=4 blocks, so can copy 4 at once; (corresponds to block width >=16).
                // All blocks >= 16 have widths that are divisible by 16, so it is ok to copy 4 blocks at once
                mi_grid_ptr[mi_idx]     = target;
                mi_grid_ptr[mi_idx + 1] = target;
                mi_grid_ptr[mi_idx + 2] = target;
                mi_grid_ptr[mi_idx + 3] = target;
            }
        }
    }
}

MbModeInfo* get_mbmi(PictureControlSet* pcs, uint32_t blk_org_x, uint32_t blk_org_y) {
    uint32_t mi_stride = pcs->mi_stride;
    int32_t  mi_row    = blk_org_y >> MI_SIZE_LOG2;
    int32_t  mi_col    = blk_org_x >> MI_SIZE_LOG2;

    const int32_t offset = mi_row * mi_stride + mi_col;

    // Reset the mi_grid (needs to be done here in case it was changed for NSQ blocks during MD - svt_aom_init_xd())
    // mip offset may be different from grid offset when 4x4 blocks are disallowed
    const int32_t mip_offset = (mi_row >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) *
            (mi_stride >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) +
        (mi_col >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames));
    pcs->mi_grid_base[offset] = pcs->mip + mip_offset;

    MbModeInfo* mbmi = *(pcs->mi_grid_base + offset);

    return mbmi;
}

// reset map buffers each frame useful for non multiple of sb resolutions
void enc_setup_mi(CommonModeInfoParams* mi_params) {
    const int mi_grid_size = mi_params->mi_stride * calc_mi_size(mi_params->mi_rows);
    memset(mi_params->mi_alloc, 0, mi_params->mi_alloc_size * sizeof(*mi_params->mi_alloc));
    memset(mi_params->mi_grid_base, 0, mi_grid_size * sizeof(*mi_params->mi_grid_base));
    memset(mi_params->tx_type_map, 0, mi_grid_size * sizeof(*mi_params->tx_type_map));
    memset(mi_params->cctx_type_map, 0, mi_grid_size * sizeof(*mi_params->cctx_type_map));
    // av2_reset_txk_skip_array_using_mi_params(mi_params);
}

// SDP: Copy the chroma related parameters of chroma-tree block into a 4x4 mi
static void sdp_copy_chroma_mi(MB_MODE_INFO* dst, const MB_MODE_INFO* src, const AV2_COMMON* cm, BLOCK_SIZE bsize) {
    dst->sb_type[PLANE_TYPE_UV]     = src->sb_type[PLANE_TYPE_UV];
    dst->uv_mode                    = src->uv_mode;
    dst->angle_delta[PLANE_TYPE_UV] = src->angle_delta[PLANE_TYPE_UV];
    dst->cfl_alpha_signs            = src->cfl_alpha_signs;
    dst->cfl_alpha_idx              = src->cfl_alpha_idx;
    dst->partition                  = src->partition;
    dst->chroma_mi_row_start        = src->chroma_mi_row_start;
    dst->chroma_mi_col_start        = src->chroma_mi_col_start;
    if (av2_allow_palette(PLANE_TYPE_UV, cm->features.allow_screen_content_tools, bsize)) {
        dst->palette_mode_info.palette_size[PLANE_TYPE_UV] = src->palette_mode_info.palette_size[PLANE_TYPE_UV];
        for (int i = PALETTE_MAX_SIZE; i < 3 * PALETTE_MAX_SIZE; i++) {
            dst->palette_mode_info.palette_colors[i] = src->palette_mode_info.palette_colors[i];
        }
    }
}

// SDP: commit a chroma-tree block to the mi grid. The top-left mi gets every chroma field the block codes or derives
static void sdp_commit_chroma_mi(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree) {
    AV2_COMMON* const           cm        = pcs->ppcs->av2_cm;
    MACROBLOCKD* const          xd        = &ctx->av2x->e_mbd;
    CommonModeInfoParams* const mi_params = &cm->mi_params;
    const BLOCK_SIZE            bsize     = pc_tree->bsize;
    const int                   mi_row    = pc_tree->mi_row;
    const int                   mi_col    = pc_tree->mi_col;
    const int                   bw        = mi_size_wide[bsize];
    const int                   bh        = mi_size_high[bsize];
    const int                   x_mis     = AVMMIN(bw, mi_params->mi_cols - mi_col);
    const int                   y_mis     = AVMMIN(bh, mi_params->mi_rows - mi_row);
    const MB_MODE_INFO* const   src       = &ctx->blk_ptr->mbmi;
    const int                   grid_idx  = get_mi_grid_idx(mi_params, mi_row, mi_col);
    const int                   stride    = mi_params->mi_stride;
    assert(src->sb_type[PLANE_TYPE_UV] == bsize);

    for (int y = 0; y < y_mis; ++y) {
        for (int x = 0; x < x_mis; ++x) {
            MB_MODE_INFO* const mi = mi_params->mi_grid_base[grid_idx + y * stride + x];
            assert(mi == &mi_params->mi_alloc[get_alloc_mi_idx(mi_params, mi_row + y, mi_col + x)]);
            sdp_copy_chroma_mi(mi, src, cm, bsize);
        }
    }
    MB_MODE_INFO* const tl = mi_params->mi_grid_base[grid_idx];
    tl->tree_type          = CHROMA_PART;
    tl->uv_mode_idx        = src->uv_mode_idx;
    tl->cfl_idx            = src->cfl_idx;
    tl->mh_dir             = src->mh_dir;
    memcpy(tl->cfl_implicit_alpha, src->cfl_implicit_alpha, sizeof(tl->cfl_implicit_alpha));
    tl->chroma_ref_info                               = src->chroma_ref_info;
    tl->skip_txfm[PLANE_TYPE_UV]                      = src->skip_txfm[PLANE_TYPE_UV];
    tl->use_intrabc[PLANE_TYPE_UV]                    = src->use_intrabc[PLANE_TYPE_UV];
    tl->fsc_mode[PLANE_TYPE_UV]                       = src->fsc_mode[PLANE_TYPE_UV];
    tl->use_dpcm_uv                                   = src->use_dpcm_uv;
    tl->dpcm_mode_uv                                  = src->dpcm_mode_uv;
    tl->palette_mode_info.palette_size[PLANE_TYPE_UV] = src->palette_mode_info.palette_size[PLANE_TYPE_UV];
    memcpy(tl->is_wide_angle[PLANE_TYPE_UV], src->is_wide_angle[PLANE_TYPE_UV], sizeof(tl->is_wide_angle[0]));
    memcpy(
        tl->mapped_intra_mode[PLANE_TYPE_UV], src->mapped_intra_mode[PLANE_TYPE_UV], sizeof(tl->mapped_intra_mode[0]));

    // Point xd at the block
    xd->tree_type = CHROMA_PART;
    set_offsets(cm, xd, bsize, mi_row, mi_col, bw, bh, x_mis, y_mis, pc_tree->parent, pc_tree->index);
}

// SDP: give each 4x4 mi of the SB/INTRA_REGION its own copy of the luma-tree mi it points to.
void svt_av2_sdp_copy_luma_mi_per_4x4(AV2_COMMON* cm, int mi_row, int mi_col, int mi_high, int mi_wide) {
    CommonModeInfoParams* const mi_params = &cm->mi_params;
    const int                   row_end   = AVMMIN(mi_row + mi_high, mi_params->mi_rows);
    const int                   col_end   = AVMMIN(mi_col + mi_wide, mi_params->mi_cols);
    for (int r = mi_row; r < row_end; ++r) {
        for (int c = mi_col; c < col_end; ++c) {
            const int           grid_idx = get_mi_grid_idx(mi_params, r, c);
            MB_MODE_INFO* const own      = &mi_params->mi_alloc[get_alloc_mi_idx(mi_params, r, c)];
            assert(mi_params->mi_grid_base[grid_idx]);
            if (mi_params->mi_grid_base[grid_idx] != own) {
                *own                              = *mi_params->mi_grid_base[grid_idx];
                mi_params->mi_grid_base[grid_idx] = own;
            }
        }
    }
}

void svt_aom_update_mi_map(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree) {
    if (pc_tree->tree_type == CHROMA_PART) {
        sdp_commit_chroma_mi(pcs, ctx, pc_tree);
        return;
    }
    const BLOCK_SIZE bsize     = pc_tree->bsize;
    const int       mi_row    = pc_tree->mi_row;
    const int       mi_col    = pc_tree->mi_col;
    BlkStruct*       blk_ptr   = ctx->blk_ptr;
    const uint32_t   mi_stride = pcs->mi_stride;
    const int        blk_org_y = mi_row << MI_SIZE_LOG2;
    const int        blk_org_x = mi_col << MI_SIZE_LOG2;
    const int        bwidth    = block_size_wide[bsize];
    const int        bheight   = block_size_high[bsize];

    // Update AV2 mi_grid as well. AV2 structure has some geom info that needs to be updated
    // as well, since the mbmi is copied from the candidate.
    {
        // Update geom info stored in mbmi
        AV2_COMMON* const     cm             = pcs->ppcs->av2_cm;
        MACROBLOCK* const     x              = ctx->av2x;
        MACROBLOCKD* const    xd             = &x->e_mbd;
        CommonModeInfoParams* mi_params      = &pcs->ppcs->av2_cm->mi_params;
        const int             mi_grid_idx    = get_mi_grid_idx(mi_params, mi_row, mi_col);
        const int             mi_alloc_idx   = get_alloc_mi_idx(mi_params, mi_row, mi_col);
        mi_params->mi_grid_base[mi_grid_idx] = &mi_params->mi_alloc[mi_alloc_idx];
        // 'xd->mi' should point to an offset in 'mi_grid_base';
        xd->mi = mi_params->mi_grid_base + mi_grid_idx;
        svt_memcpy(xd->mi[0], &blk_ptr->mbmi, sizeof(MB_MODE_INFO));

        xd->tree_type      = pc_tree->tree_type;
        MB_MODE_INFO* mbmi = xd->mi[0];
        assert(pc_tree->bsize == mbmi->sb_type[xd->tree_type == CHROMA_PART]);
        const BLOCK_SIZE   mbmi_bsize = mbmi->sb_type[xd->tree_type == CHROMA_PART];
        const int          bw         = mi_size_wide[mbmi_bsize];
        const int          bh         = mi_size_high[mbmi_bsize];
        const int          x_mis = AVMMIN(bw, cm->mi_params.mi_cols - mi_col);
        const int          y_mis = AVMMIN(bh, cm->mi_params.mi_rows - mi_row);
        assert(IMPLIES(xd->tree_type == SHARED_PART && av2_num_planes(cm) > 1,
                       mbmi->sb_type[PLANE_TYPE_Y] == mbmi->sb_type[PLANE_TYPE_UV]));
        assert(mbmi_bsize <= cm->sb_size || (mbmi_bsize > BLOCK_LARGEST && mbmi_bsize < BLOCK_SIZES_ALL));
        set_offsets(cm, xd, mbmi_bsize, mi_row, mi_col, bw, bh, x_mis, y_mis, pc_tree->parent, pc_tree->index);
        // copying all AV2 mi ptrs to top-left of block (equivalent of svt_copy_mi_map_grid) is done inside set_offsets()

        if (!ctx->shut_fast_rate) {
            const MV_REFERENCE_FRAME rf[2]    = {mbmi->ref_frame[0], mbmi->ref_frame[1]};
            const int8_t             ref_type = rf[0];
            if (has_second_drl(mbmi)) {
                memcpy(xd->ref_mv_stack[rf[0]],
                       blk_ptr->mbmi_ext_frame.ref_mv_stack[0],
                       sizeof(blk_ptr->mbmi_ext_frame.ref_mv_stack[0]));
                xd->ref_mv_count[rf[0]] = blk_ptr->mbmi_ext_frame.ref_mv_count[0];

                memcpy(xd->ref_mv_stack[rf[1]],
                       blk_ptr->mbmi_ext_frame.ref_mv_stack[1],
                       sizeof(blk_ptr->mbmi_ext_frame.ref_mv_stack[1]));
                xd->ref_mv_count[rf[1]] = blk_ptr->mbmi_ext_frame.ref_mv_count[1];
            } else {
                memcpy(xd->ref_mv_stack[ref_type],
                       blk_ptr->mbmi_ext_frame.ref_mv_stack[0],
                       sizeof(blk_ptr->mbmi_ext_frame.ref_mv_stack[0]));
                xd->ref_mv_count[ref_type] = blk_ptr->mbmi_ext_frame.ref_mv_count[0];
            }

            memcpy(xd->warp_param_stack[ref_type],
                   blk_ptr->mbmi_ext_frame.warp_param_stack,
                   sizeof(blk_ptr->mbmi_ext_frame.warp_param_stack));
            xd->valid_num_warp_candidates[ref_type] = AVMMAX(
                1, AVMMIN((int)mbmi->max_num_warp_candidates, MAX_WARP_REF_CANDIDATES));

            if (is_warp_mode(mbmi->motion_mode) && !mbmi->wm_params[0].invalid) {
                assign_warpmv(cm, xd->submi, mbmi_bsize, &mbmi->wm_params[0], mi_row, mi_col, 0);
            }
            if (is_inter_compound_mode(mbmi->mode) && is_warp_mode(mbmi->motion_mode) && !mbmi->wm_params[1].invalid) {
                assign_warpmv(cm, xd->submi, mbmi_bsize, &mbmi->wm_params[1], mi_row, mi_col, 1);
            }
            xd->ref_mv_bank = blk_ptr->initial_ref_mv_bank;
            if (is_inter_block(mbmi, xd->tree_type) && cm->seq_params.enable_refmvbank) {
                av2_update_ref_mv_bank(cm, xd, 1, mbmi);
            } else {
                decide_rmb_unit_update_count(cm, xd, mbmi);
            }
            xd->warp_param_bank = blk_ptr->initial_warp_param_bank;
            if (is_inter_block(mbmi, xd->tree_type)) {
                av2_update_warp_param_bank(cm,
                                           xd,
#if COMPOUND_WARP_LINE_BUFFER_REDUCTION
                                           0,
#endif // COMPOUND_WARP_LINE_BUFFER_REDUCTION
                                           mbmi);
            }
        }
    }

    const int32_t offset = mi_row * mi_stride + mi_col;

    // Reset the mi_grid (needs to be done here in case it was changed for NSQ blocks during MD - svt_aom_init_xd())
    // mip offset may be different from grid offset when 4x4 blocks are disallowed
    const int32_t mip_offset = (mi_row >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) *
            (mi_stride >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames)) +
        (mi_col >> (pcs->disallow_4x4_all_frames + pcs->disallow_8x8_all_frames));
    pcs->mi_grid_base[offset] = pcs->mip + mip_offset;

    MbModeInfo*    mbmi     = *(pcs->mi_grid_base + offset);
    BlockModeInfo* block_mi = &(mbmi->block_mi);

    // copy mbmi data
    svt_memcpy(block_mi, &blk_ptr->block_mi, sizeof(BlockModeInfo));

    mbmi->bsize = bsize;
    if (ctx->bypass_encdec && pcs->ppcs->frm_hdr.segmentation_params.segmentation_enabled) {
        if (!blk_ptr->block_has_coeff) {
            // predict and update segment id if current coding block has no ceoff
            int cdf_num;
            blk_ptr->segment_id = svt_av2_get_spatial_seg_prediction(
                pcs, blk_ptr->av1xd, blk_org_x, blk_org_y, &cdf_num);
        }
        // update segment id map so svt_av2_get_spatial_seg_prediction() can use the map to predict segment id.
        svt_av2_update_segmentation_map(pcs, bsize, blk_org_x, blk_org_y, blk_ptr->segment_id);
        mbmi->segment_id = blk_ptr->segment_id;
    }
    // The data copied into each mi block is the same; therefore, copy the data from the blk_ptr only for the first block_mi
    // then use change the mi block pointers of the remaining blocks ot point to the first block_mi. All data that
    // is used from block_mi should be updated above.
    svt_copy_mi_map_grid((pcs->mi_grid_base + offset), mi_stride, (bheight >> MI_SIZE_LOG2), (bwidth >> MI_SIZE_LOG2));
}
