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
void svt_av2_update_segmentation_map(PictureControlSet* pcs, BlockSize bsize, uint32_t blk_org_x, uint32_t blk_org_y,
                                     uint8_t segment_id);

#if CONFIG_SMVP_IMPROVEMENT
#define SV1_MVREF_ROWS 1
#define SV1_MVREF_COLS 3
#else
#define SV1_MVREF_ROWS 3
#define SV1_MVREF_COLS 3
#endif

typedef struct Pos {
    int32_t row;
    int32_t col;
} Pos;

// clang-format on

static INLINE void SV1_lower_mv_precision(Mv* mv, int allow_hp, int is_integer) {
    if (is_integer) {
        integer_mv_precision(mv);
    } else {
        if (!allow_hp) {
            if (mv->y & 1) {
                mv->y += (mv->y > 0 ? -1 : 1);
            }
            if (mv->x & 1) {
                mv->x += (mv->x > 0 ? -1 : 1);
            }
        }
    }
}

#if CONFIG_SMVP_IMPROVEMENT
// Fetch MVP candidates from derived SMVP into MVP candidate list
// when there is no enough MVP candidates.
static AOM_INLINE void fill_mvp_from_derived_smvp(const MvReferenceFrame rf[2], CandidateMv* ref_mv_stack,
                                                  uint8_t* refmv_count, CandidateMv* derived_mv_stack,
                                                  uint8_t derived_mv_count, const int max_ref_mv_count) {
    int index       = 0;
    int derived_idx = 0;

    if (rf[1] == SV1_NONE_FRAME) {
        for (derived_idx = 0; derived_idx < derived_mv_count; ++derived_idx) {
            for (index = 0; index < *refmv_count; ++index) {
                if (ref_mv_stack[index].this_mv.as_int == derived_mv_stack[derived_idx].this_mv.as_int) {
                    break;
                }
            }

            // Add a new item to the list.
            if (index == *refmv_count && *refmv_count < max_ref_mv_count) {
                ref_mv_stack[index].this_mv = derived_mv_stack[derived_idx].this_mv;
                ref_mv_stack[index].weight  = REF_CAT_LEVEL;
                ++(*refmv_count);
            }
        }
    } else {
        for (derived_idx = 0; derived_idx < derived_mv_count; ++derived_idx) {
            for (index = 0; index < *refmv_count; ++index) {
                if ((ref_mv_stack[index].this_mv.as_int == derived_mv_stack[derived_idx].this_mv.as_int) &&
                    (ref_mv_stack[index].comp_mv.as_int == derived_mv_stack[derived_idx].comp_mv.as_int)) {
                    break;
                }
            }

            // Add a new item to the list.
            if (index == *refmv_count && *refmv_count < max_ref_mv_count) {
                ref_mv_stack[index].this_mv = derived_mv_stack[derived_idx].this_mv;
                ref_mv_stack[index].comp_mv = derived_mv_stack[derived_idx].comp_mv;
                ref_mv_stack[index].weight  = REF_CAT_LEVEL;
                ++(*refmv_count);
            }
        }
    }
}
#endif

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

    if (xd->tree_type == SHARED_PART) {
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
}

void svt_aom_init_xd(PictureControlSet* pcs, ModeDecisionContext* ctx, const PC_TREE* pc_tree) {
    {
        AV2_COMMON* const  cm     = pcs->ppcs->av2_cm;
        MACROBLOCK* const  x      = ctx->av2x;
        int32_t            mi_row = ctx->blk_org_y >> MI_SIZE_LOG2;
        int32_t            mi_col = ctx->blk_org_x >> MI_SIZE_LOG2;
        BLOCK_SIZE         bsize  = av1_to_av2_bsize[ctx->blk_geom->bsize];
        const int          bw     = mi_size_wide[bsize];
        const int          bh     = mi_size_high[bsize];
        const int          x_mis  = AVMMIN(bw, cm->mi_params.mi_cols - mi_col);
        const int          y_mis  = AVMMIN(bh, cm->mi_params.mi_rows - mi_row);
        MACROBLOCKD* const xd     = &x->e_mbd;
        x->svt_md_ctx             = ctx;
        xd->tree_type             = SHARED_PART;
        xd->is_cfl_allowed_in_sdp = CFL_ALLOWED_FOR_CHROMA;
        xd->global_motion         = cm->global_motion;
        // cost tables used for RDOQ/coeff rate est. and IFS (possibly other places as well)
        x->coeff_costs = ctx->md_rate_est_ctx->coeff_costs;
        x->mode_costs  = ctx->md_rate_est_ctx->mode_costs;
        x->rdmult      = (int)(ctx->hbd_md ? ctx->rdmult[SVT_10_BIT_MD] : ctx->rdmult[SVT_8_BIT_MD]);
        av2_tile_init(&xd->tile, cm, 0, 0); //TODO: get from sb
        set_offsets(cm, xd, bsize, mi_row, mi_col, bw, bh, x_mis, y_mis, pc_tree->parent, 0);

        // Initialize submi grid with zero MVs for clean state during candidate evaluation
        // This ensures warped MVs computed by assign_warpmv() start from a known state
        init_submi(xd, cm, mi_row, mi_col, bsize);

        xd->mi[0]->motion_mode = SIMPLE_TRANSLATION;
        xd->mi[0]->interp_fltr = 0;
        xd->mi[0]->region_type = frame_is_intra_only(cm) ? INTRA_REGION : MIXED_INTER_INTRA_REGION;

        setup_src_planes(pcs, ctx);
        av2_frame_init_quantizer(cm, pcs->ppcs->scs->enc_ctx->enc_quant_dequant_params, x);
        xd->is_mi_coded[0]     = ctx->is_mi_coded[0];
        xd->is_mi_coded[1]     = ctx->is_mi_coded[1];
        xd->is_mi_coded_stride = ctx->is_mi_coded_stride;
    }
    SV1_TileInfo* tile = &ctx->sb_ptr->tile_info;

    int32_t       mi_row = ctx->blk_org_y >> MI_SIZE_LOG2;
    int32_t       mi_col = ctx->blk_org_x >> MI_SIZE_LOG2;
    Av1Common*    cm     = pcs->ppcs->av1_cm;
    MacroBlockD*  xd     = ctx->blk_ptr->av1xd;
    BlockSize     bsize  = ctx->blk_geom->bsize;
    const int32_t bw     = SV1_mi_size_wide[bsize];
    const int32_t bh     = SV1_mi_size_high[bsize];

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
        xd->chroma_up_available   = bh < 2 /*SV1_mi_size_wide[SV1_BLOCK_8X8]*/ ? (mi_row - 1) > xd->tile.mi_row_start
                                                                               : xd->up_available;
        xd->chroma_left_available = bw < 2 /*SV1_mi_size_high[SV1_BLOCK_8X8]*/ ? (mi_col - 1) > xd->tile.mi_col_start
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
        xd->chroma_above_mbmi = (xd->chroma_up_available && chroma_ref)
            ? xd->mi[base_mbmi_offset - xd->mi_stride + ss_x]
            : NULL;

        xd->chroma_left_mbmi = (xd->chroma_left_available && chroma_ref)
            ? xd->mi[base_mbmi_offset + ss_y * xd->mi_stride - 1]
            : NULL;
    }
}

#if CONFIG_NEW_INTER_MODES
void svt_aom_get_av1_mv_pred_drl(ModeDecisionContext* ctx, BlkStruct* blk_ptr, MvReferenceFrame ref_frame,
                                 uint8_t is_compound, PredictionMode mode,
                                 uint8_t drl_index, //valid value of drl_index
                                 Mv nearmv[2], Mv ref_mv[2]) {
#else
void svt_aom_get_av1_mv_pred_drl(ModeDecisionContext* ctx, BlkStruct* blk_ptr, MvReferenceFrame ref_frame,
                                 uint8_t is_compound, PredictionMode mode,
                                 uint8_t drl_index, //valid value of drl_index
                                 Mv nearestmv[2], Mv nearmv[2], Mv ref_mv[2]) {
#endif
    MacroBlockD* xd = blk_ptr->av1xd;

    if (!is_compound && mode != SV1_GLOBALMV) {
#if CONFIG_NEW_INTER_MODES
        nearmv[0] = ctx->ref_mv_stack[ref_frame][0].this_mv;
#else
        nearestmv[0] = ctx->ref_mv_stack[ref_frame][0].this_mv;
        nearmv[0]    = ctx->ref_mv_stack[ref_frame][1].this_mv;
#endif
    }

    if (is_compound && mode != SV1_GLOBAL_GLOBALMV) {
#if CONFIG_NEW_INTER_MODES
        int32_t ref_mv_idx = drl_index;
#else
        int32_t ref_mv_idx = drl_index + 1;
#endif
#if !CONFIG_NEW_INTER_MODES
        nearestmv[0] = ctx->ref_mv_stack[ref_frame][0].this_mv;
        nearestmv[1] = ctx->ref_mv_stack[ref_frame][0].comp_mv;
#endif
        nearmv[0] = ctx->ref_mv_stack[ref_frame][ref_mv_idx].this_mv;
        nearmv[1] = ctx->ref_mv_stack[ref_frame][ref_mv_idx].comp_mv;
    } else if (drl_index > 0 && mode == SV1_NEARMV) {
#if CONFIG_NEW_INTER_MODES
        Mv cur_mv = ctx->ref_mv_stack[ref_frame][drl_index].this_mv;
#else
        assert((1 + drl_index) < MAX_REF_MV_STACK_SIZE);
        Mv cur_mv = ctx->ref_mv_stack[ref_frame][1 + drl_index].this_mv;
#endif
        nearmv[0] = cur_mv;
    }

#if !CONFIG_NEW_INTER_MODES
    ref_mv[0] = nearestmv[0];
    ref_mv[1] = nearestmv[1];
#endif

    if (is_compound) {
        int32_t ref_mv_idx = drl_index;

#if !CONFIG_NEW_INTER_MODES
        // Special case: SV1_NEAR_NEWMV and SV1_NEW_NEARMV modes use
        // 1 + mbmi->ref_mv_idx (like SV1_NEARMV) instead of
        // mbmi->ref_mv_idx (like SV1_NEWMV)
        if (mode == SV1_NEAR_NEWMV || mode == SV1_NEW_NEARMV) {
            ref_mv_idx = 1 + drl_index;
        }
#endif

        if (SV1_compound_ref0_mode(mode) == SV1_NEWMV) {
            ref_mv[0] = ctx->ref_mv_stack[ref_frame][ref_mv_idx].this_mv;
        }

        if (SV1_compound_ref1_mode(mode) == SV1_NEWMV) {
            ref_mv[1] = ctx->ref_mv_stack[ref_frame][ref_mv_idx].comp_mv;
        }
    } else {
        if (mode == SV1_NEWMV) {
            if (xd->ref_mv_count[ref_frame] > 1) {
                ref_mv[0] = ctx->ref_mv_stack[ref_frame][drl_index].this_mv;
            }
        }
    }
}

void svt_aom_update_mi_map_enc_dec(BlkStruct* blk_ptr, ModeDecisionContext* ctx, PictureControlSet* pcs) {
    // Update only the data in the top left block of the partition, because all other mi_blocks
    // point to the top left mi block of the partition
    MbModeInfo* mbmi         = blk_ptr->av1xd->mi[0];
    mbmi->block_mi.skip      = blk_ptr->block_has_coeff ? false : true;
    mbmi->block_mi.skip_mode = blk_ptr->block_mi.skip_mode;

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

    // update palette_colors mi map when input bit depth is 10bit and hbd mode decision is 0 (8bit MD)
    // palette_colors were scaled to 10bit in svt_aom_encode_decode so here we need to update mi map for entropy coding
    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT && ctx->hbd_md == 0) {
        if (mbmi->palette_mode_info.palette_size) {
            svt_memcpy(mbmi->palette_mode_info.palette_colors,
                       blk_ptr->palette_info->pmi.palette_colors,
                       sizeof(mbmi->palette_mode_info.palette_colors[0]) * PALETTE_MAX_SIZE);
        }
    }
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
    // memset(mi_params->cctx_type_map, 0,
    //        mi_grid_size * sizeof(*mi_params->cctx_type_map));
    // av2_reset_txk_skip_array_using_mi_params(mi_params);
}

void svt_aom_update_mi_map(PictureControlSet* pcs, ModeDecisionContext* ctx, PC_TREE* pc_tree) {
    const BlockSize av1_bsize = av2_to_av1_bsize[pc_tree->bsize];
    const int       mi_row    = pc_tree->mi_row;
    const int       mi_col    = pc_tree->mi_col;
    BlkStruct*     blk_ptr   = ctx->blk_ptr;
    const uint32_t mi_stride = pcs->mi_stride;
    const int      blk_org_y = mi_row << MI_SIZE_LOG2;
    const int      blk_org_x = mi_col << MI_SIZE_LOG2;
    const int       bwidth    = SV1_block_size_wide[av1_bsize];
    const int       bheight   = SV1_block_size_high[av1_bsize];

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

        xd->tree_type      = SHARED_PART;
        MB_MODE_INFO* mbmi = xd->mi[0];
        assert(pc_tree->bsize == mbmi->sb_type[xd->tree_type == CHROMA_PART]);
        const BLOCK_SIZE   av2_bsize = mbmi->sb_type[xd->tree_type == CHROMA_PART];
        const int          bw        = mi_size_wide[av2_bsize];
        const int          bh        = mi_size_high[av2_bsize];
        const int          x_mis = AVMMIN(bw, cm->mi_params.mi_cols - mi_col);
        const int          y_mis = AVMMIN(bh, cm->mi_params.mi_rows - mi_row);
        assert(IMPLIES(xd->tree_type == SHARED_PART && av2_num_planes(cm) > 1,
                       mbmi->sb_type[PLANE_TYPE_Y] == mbmi->sb_type[PLANE_TYPE_UV]));
        assert(av2_bsize <= cm->sb_size || (av2_bsize > BLOCK_LARGEST && av2_bsize < BLOCK_SIZES_ALL));
        set_offsets(cm, xd, av2_bsize, mi_row, mi_col, bw, bh, x_mis, y_mis, pc_tree->parent, 0);
        // copying all AV2 mi ptrs to top-left of block (equivalent of svt_copy_mi_map_grid) is done inside set_offsets()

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

        // warp_param_stack and valid_num_warp_candidates are sized INTER_REFS_PER_FRAME, so they
        // are only indexable by a single-reference type; ref_frame[0] is INTRA_FRAME (35) on intra
        // blocks. AVM guards the same copy-back in copy_mbmi_ext_frame_to_mbmi_ext()
        // (av2/encoder/encodeframe_utils.c).
        if (ref_type < INTER_REFS_PER_FRAME) {
            memcpy(xd->warp_param_stack[ref_type],
                   blk_ptr->mbmi_ext_frame.warp_param_stack,
                   sizeof(blk_ptr->mbmi_ext_frame.warp_param_stack));
            xd->valid_num_warp_candidates[ref_type] = AVMMAX(
                1, AVMMIN((int)mbmi->max_num_warp_candidates, MAX_WARP_REF_CANDIDATES));
        }

        if (is_warp_mode(mbmi->motion_mode) && !mbmi->wm_params[0].invalid) {
            assign_warpmv(cm, xd->submi, av2_bsize, &mbmi->wm_params[0], mi_row, mi_col, 0);
        }
        if (is_inter_compound_mode(mbmi->mode) && is_warp_mode(mbmi->motion_mode) && !mbmi->wm_params[1].invalid) {
            assign_warpmv(cm, xd->submi, av2_bsize, &mbmi->wm_params[1], mi_row, mi_col, 1);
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

    if (svt_av2_allow_palette(pcs->ppcs->palette_level, av1_bsize)) {
        mbmi->palette_mode_info.palette_size = blk_ptr->palette_size[0];
        svt_memcpy(mbmi->palette_mode_info.palette_colors,
                   blk_ptr->palette_info->pmi.palette_colors,
                   sizeof(mbmi->palette_mode_info.palette_colors[0]) * PALETTE_MAX_SIZE);
    } else {
        mbmi->palette_mode_info.palette_size = 0;
    }

    mbmi->bsize = av1_bsize;
    assert(IMPLIES(blk_ptr->block_mi.is_interintra_used, block_mi->ref_frame[1] == SV1_INTRA_FRAME));
    if (ctx->bypass_encdec && pcs->ppcs->frm_hdr.segmentation_params.segmentation_enabled) {
        if (!blk_ptr->block_has_coeff) {
            // predict and update segment id if current coding block has no ceoff
            int cdf_num;
            blk_ptr->segment_id = svt_av2_get_spatial_seg_prediction(
                pcs, blk_ptr->av1xd, blk_org_x, blk_org_y, &cdf_num);
        }
        // update segment id map so svt_av2_get_spatial_seg_prediction() can use the map to predict segment id.
        svt_av2_update_segmentation_map(pcs, av1_bsize, blk_org_x, blk_org_y, blk_ptr->segment_id);
        mbmi->segment_id = blk_ptr->segment_id;
    }
    // The data copied into each mi block is the same; therefore, copy the data from the blk_ptr only for the first block_mi
    // then use change the mi block pointers of the remaining blocks ot point to the first block_mi. All data that
    // is used from block_mi should be updated above.
    svt_copy_mi_map_grid((pcs->mi_grid_base + offset), mi_stride, (bheight >> MI_SIZE_LOG2), (bwidth >> MI_SIZE_LOG2));
}

int svt_aom_is_dv_valid(const Mv dv, const MacroBlockD* xd, int mi_row, int mi_col, BlockSize bsize,
                        int mib_size_log2) {
    const int bw             = SV1_block_size_wide[bsize];
    const int bh             = SV1_block_size_high[bsize];
    const int scale_px_to_mv = 8;
    // Disallow subpixel for now
    // SUBPEL_MASK is not the correct scale
    if (((dv.y & (scale_px_to_mv - 1)) || (dv.x & (scale_px_to_mv - 1)))) {
        return 0;
    }

    const SV1_TileInfo* const tile = &xd->tile;
    // Is the source top-left inside the current tile?
    const int src_top_edge  = mi_row * MI_SIZE * scale_px_to_mv + dv.y;
    const int tile_top_edge = tile->mi_row_start * MI_SIZE * scale_px_to_mv;
    if (src_top_edge < tile_top_edge) {
        return 0;
    }
    const int src_left_edge  = mi_col * MI_SIZE * scale_px_to_mv + dv.x;
    const int tile_left_edge = tile->mi_col_start * MI_SIZE * scale_px_to_mv;
    if (src_left_edge < tile_left_edge) {
        return 0;
    }
    // Is the bottom right inside the current tile?
    const int src_bottom_edge  = (mi_row * MI_SIZE + bh) * scale_px_to_mv + dv.y;
    const int tile_bottom_edge = tile->mi_row_end * MI_SIZE * scale_px_to_mv;
    if (src_bottom_edge > tile_bottom_edge) {
        return 0;
    }
    const int src_right_edge  = (mi_col * MI_SIZE + bw) * scale_px_to_mv + dv.x;
    const int tile_right_edge = tile->mi_col_end * MI_SIZE * scale_px_to_mv;
    if (src_right_edge > tile_right_edge) {
        return 0;
    }

    // Special case for sub 8x8 chroma cases, to prevent referring to chroma
    // pixels outside current tile.
    for (int plane = 1; plane < 3 /* av1_num_planes(cm)*/; ++plane) {
        //const struct MacroBlockDPlane *const pd = &xd->plane[plane];

        if (is_chroma_reference(mi_row, mi_col, bsize, 1, 1/* pd->subsampling_x,
            pd->subsampling_y*/)) {
            if (bw < 8 /*&& pd->subsampling_x*/) {
                if (src_left_edge < tile_left_edge + 4 * scale_px_to_mv) {
                    return 0;
                }
            }
            if (bh < 8 /* && pd->subsampling_y*/) {
                if (src_top_edge < tile_top_edge + 4 * scale_px_to_mv) {
                    return 0;
                }
            }
        }
    }

    // Is the bottom right within an already coded SB? Also consider additional
    // constraints to facilitate HW decoder.
    const int max_mib_size       = 1 << mib_size_log2;
    const int active_sb_row      = mi_row >> mib_size_log2;
    const int active_sb64_col    = (mi_col * MI_SIZE) >> 6;
    const int sb_size            = max_mib_size * MI_SIZE;
    const int src_sb_row         = ((src_bottom_edge >> 3) - 1) / sb_size;
    const int src_sb64_col       = ((src_right_edge >> 3) - 1) >> 6;
    const int total_sb64_per_row = ((tile->mi_col_end - tile->mi_col_start - 1) >> 4) + 1;
    const int active_sb64        = active_sb_row * total_sb64_per_row + active_sb64_col;
    const int src_sb64           = src_sb_row * total_sb64_per_row + src_sb64_col;
    if (src_sb64 >= active_sb64 - INTRABC_DELAY_SB64) {
        return 0;
    }

    // Wavefront constraint: use only top left area of frame for reference.
    const int gradient  = 1 + INTRABC_DELAY_SB64 + (sb_size > 64);
    const int wf_offset = gradient * (active_sb_row - src_sb_row);
    if (src_sb_row > active_sb_row || src_sb64_col >= active_sb64_col - INTRABC_DELAY_SB64 + wf_offset) {
        return 0;
    }

    //add a SW-Wavefront constraint
    if (sb_size == 64) {
        if (src_sb64_col > active_sb64_col + (active_sb_row - src_sb_row)) {
            return 0;
        }
    } else {
        const int src_sb128_col    = ((src_right_edge >> 3) - 1) >> 7;
        const int active_sb128_col = (mi_col * MI_SIZE) >> 7;

        if (src_sb128_col > active_sb128_col + (active_sb_row - src_sb_row)) {
            return 0;
        }
    }

    return 1;
}

Mv svt_av2_get_ref_mv_from_stack(int ref_idx, const MvReferenceFrame* ref_frame, int ref_mv_idx,
                                 CandidateMv ref_mv_stack[][MAX_REF_MV_STACK_SIZE], MacroBlockD* xd
                                 /*const MB_MODE_INFO_EXT *mbmi_ext*/) {
    const int8_t       ref_frame_type = av1_ref_frame_type(ref_frame);
    const CandidateMv* curr_ref_mv_stack =
        /*mbmi_ext->*/ ref_mv_stack[ref_frame_type];
    Mv ref_mv;
    ref_mv.as_int = SV1_INVALID_MV;

    if (ref_frame[1] > SV1_INTRA_FRAME) {
        if (ref_idx == 0) {
            ref_mv = curr_ref_mv_stack[ref_mv_idx].this_mv;
        } else {
            assert(ref_idx == 1);
            ref_mv = curr_ref_mv_stack[ref_mv_idx].comp_mv;
        }
    } else {
        assert(ref_idx == 0);
        if (ref_mv_idx < /*mbmi_ext->*/ xd->ref_mv_count[ref_frame_type]) {
            ref_mv = curr_ref_mv_stack[ref_mv_idx].this_mv;
        } else {
            //CHKN got this from decoder read_intrabc_info global_mvs[ref_frame].as_int = INVALID_MV;
            ref_mv.as_int = SV1_INVALID_MV; // mbmi_ext->global_mvs[ref_frame_type];
        }
    }
    return ref_mv;
}

void svt_av2_find_best_ref_mvs_from_stack(int allow_hp,
                                          //const MB_MODE_INFO_EXT *mbmi_ext,
                                          CandidateMv ref_mv_stack[][MAX_REF_MV_STACK_SIZE], MacroBlockD* xd,
                                          MvReferenceFrame ref_frame, Mv* nearest_mv, Mv* near_mv, int is_integer) {
    const int        ref_idx       = 0;
    MvReferenceFrame ref_frames[2] = {ref_frame, SV1_NONE_FRAME};
    *nearest_mv = svt_av2_get_ref_mv_from_stack(ref_idx, ref_frames, 0, ref_mv_stack /*mbmi_ext*/, xd);
    SV1_lower_mv_precision(nearest_mv, allow_hp, is_integer);
    *near_mv = svt_av2_get_ref_mv_from_stack(ref_idx, ref_frames, 1, ref_mv_stack /*mbmi_ext*/, xd);
    SV1_lower_mv_precision(near_mv, allow_hp, is_integer);
}
