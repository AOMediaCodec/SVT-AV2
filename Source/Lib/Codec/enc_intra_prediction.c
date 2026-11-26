/*
* Copyright(c) 2019 Intel Corporation
* Copyright (c) 2016, Alliance for Open Media. All rights reserved
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdlib.h>
#include <string.h>
#include "enc_intra_prediction.h"
#include "md_process.h"
#include "common_dsp_rtcd.h"
#include "transforms.h"
#include "recon_intra.h"
#include "avm_compat/av2/encoder/block.h"
#include "enc_inter_prediction.h"
#include "avm_compat/av2/encoder/intra_mode_search_utils.h"

void copy_cand_to_xd(ModeDecisionCandidateBuffer* cand_bf, MACROBLOCKD* xd) {
    memcpy(xd->mi[0], &cand_bf->cand->mbmi, sizeof(MB_MODE_INFO));
}

/** IntraPrediction()
is the main function to compute intra prediction for a PU
*/
SvtErrorType svt_av2_intra_prediction(uint8_t hbd_md, ModeDecisionContext* ctx, PictureControlSet* pcs,
                                      ModeDecisionCandidateBuffer* cand_bf) {
    UNUSED(hbd_md);
    MACROBLOCKD* xd = &ctx->av2x->e_mbd;
    copy_cand_to_xd(cand_bf, xd); //TODO CHKN: when is the best time to do xd <- cand

    // Each palette candidate owns a map; aim the plane at this one's before predicting, or it would
    // read whichever candidate was predicted last.
    if (cand_bf->cand->mbmi.palette_mode_info.palette_size[0] > 0 && ctx->palette_cand_map != NULL) {
        xd->plane[0].color_index_map = ctx->palette_cand_map +
            (size_t)cand_bf->cand->palette_map_idx * MAX_PALETTE_SQUARE;
        xd->color_index_map_offset[0] = 0;
    }

    svt2_build_av2_intra_prediction(ctx, pcs->ppcs->av2_cm, xd, cand_bf);
    return SVT_ErrorNone;
}

static void av2_cfl_stage_neighbor_chroma(ModeDecisionContext* ctx, MACROBLOCKD* xd, int32_t plane) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, ctx->hbd_md);
    const int chroma_width = (int)recon_pic->width >> xd->plane[1].subsampling_x; // chroma frame dims: edge clamps only
    const int chroma_height = (int)recon_pic->height >> xd->plane[1].subsampling_y;
    const int chroma_org_x  = (int)ctx->round_origin_x >> xd->plane[1].subsampling_x; // block chroma origin
    const int chroma_org_y  = (int)ctx->round_origin_y >> xd->plane[1].subsampling_y;
    const MB_MODE_INFO* const mbmi           = xd->mi[0];
    const BLOCK_SIZE          plane_bsize_uv = get_mb_plane_block_size(
        xd, mbmi, 1, xd->plane[1].subsampling_x, xd->plane[1].subsampling_y);
    const int            blk_width_uv   = block_size_wide[plane_bsize_uv];
    const int            blk_height_uv  = block_size_high[plane_bsize_uv];
    const int            margin         = CFL_NBR_CHROMA_MARGIN;
    const uint32_t       scratch_stride = ctx->cfl_temp_chroma_stride;
    uint16_t* const      chroma_scratch = ctx->cfl_temp_chroma_recon;
    const uint8_t* const recon_frame    = (plane == 1) ? recon_pic->u_buffer : recon_pic->v_buffer;
    const uint32_t       rf_stride      = (plane == 1) ? (uint32_t)recon_pic->u_stride : (uint32_t)recon_pic->v_stride;
    const bool           hbd            = ctx->hbd_md != 0;
    assert(chroma_scratch && recon_frame);
    (void)xd;

    // Above band: rows -1..-margin across the block width (+ MHCCP right extension) and the corner
    // columns (col_begin reaches -margin), all by (x,y) from the recon pic chroma plane.
    int col_begin = (chroma_org_x >= margin) ? -margin : -chroma_org_x;
    int col_end   = blk_width_uv + blk_width_uv;
    if (col_end > chroma_width - chroma_org_x) {
        col_end = chroma_width - chroma_org_x;
    }
    if (col_end > (int)CFL_NBR_CHROMA_DIM - margin) {
        col_end = (int)CFL_NBR_CHROMA_DIM - margin;
    }
    for (int col_off = col_begin; col_off < col_end; ++col_off) {
        const uint32_t frame_x = (uint32_t)(chroma_org_x + col_off);
        const uint32_t local_x = (uint32_t)(margin + col_off);
        for (int d = 1; d <= margin; ++d) {
            if (chroma_org_y - d < 0) {
                continue;
            }
            chroma_scratch[(uint32_t)(margin - d) * scratch_stride + local_x] = recon_sample(
                recon_frame, rf_stride, frame_x, (uint32_t)(chroma_org_y - d), hbd);
        }
    }

    // Left band: cols -1..-margin down the block height (+ MHCCP bottom extension).
    int row_end = blk_height_uv + blk_height_uv;
    if (row_end > chroma_height - chroma_org_y) {
        row_end = chroma_height - chroma_org_y;
    }
    if (row_end > (int)CFL_NBR_CHROMA_DIM - margin) {
        row_end = (int)CFL_NBR_CHROMA_DIM - margin;
    }
    for (int row_off = 0; row_off < row_end; ++row_off) {
        const uint32_t frame_y = (uint32_t)(chroma_org_y + row_off);
        const uint32_t local_y = (uint32_t)(margin + row_off);
        for (int d = 1; d <= margin; ++d) {
            if (chroma_org_x - d < 0) {
                continue;
            }
            chroma_scratch[local_y * scratch_stride + (uint32_t)(margin - d)] = recon_sample(
                recon_frame, rf_stride, (uint32_t)(chroma_org_x - d), frame_y, hbd);
        }
    }
}

// 8-bit version of av2_cfl_stage_neighbor_chroma(), into ctx->cfl_temp_chroma_recon8
static void av2_cfl_stage_neighbor_chroma_lbd(ModeDecisionContext* ctx, MACROBLOCKD* xd, int32_t plane) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, false);
    const int chroma_width = (int)recon_pic->width >> xd->plane[1].subsampling_x; // chroma frame dims: edge clamps only
    const int chroma_height = (int)recon_pic->height >> xd->plane[1].subsampling_y;
    const int chroma_org_x  = (int)ctx->round_origin_x >> xd->plane[1].subsampling_x; // block chroma origin
    const int chroma_org_y  = (int)ctx->round_origin_y >> xd->plane[1].subsampling_y;
    const MB_MODE_INFO* const mbmi           = xd->mi[0];
    const BLOCK_SIZE          plane_bsize_uv = get_mb_plane_block_size(
        xd, mbmi, 1, xd->plane[1].subsampling_x, xd->plane[1].subsampling_y);
    const int            blk_width_uv   = block_size_wide[plane_bsize_uv];
    const int            blk_height_uv  = block_size_high[plane_bsize_uv];
    const int            margin         = CFL_NBR_CHROMA_MARGIN;
    const uint32_t       scratch_stride = ctx->cfl_temp_chroma_stride;
    uint8_t* const       chroma_scratch = ctx->cfl_temp_chroma_recon8;
    const uint8_t* const recon_frame    = (plane == 1) ? recon_pic->u_buffer : recon_pic->v_buffer;
    const uint32_t       rf_stride      = (plane == 1) ? (uint32_t)recon_pic->u_stride : (uint32_t)recon_pic->v_stride;
    assert(chroma_scratch && recon_frame);
    (void)xd;

    // Above band: rows -1..-margin across the block width (+ MHCCP right extension) and the corner
    // columns (col_begin reaches -margin), all by (x,y) from the recon pic chroma plane.
    int col_begin = (chroma_org_x >= margin) ? -margin : -chroma_org_x;
    int col_end   = blk_width_uv + blk_width_uv;
    if (col_end > chroma_width - chroma_org_x) {
        col_end = chroma_width - chroma_org_x;
    }
    if (col_end > (int)CFL_NBR_CHROMA_DIM - margin) {
        col_end = (int)CFL_NBR_CHROMA_DIM - margin;
    }
    for (int col_off = col_begin; col_off < col_end; ++col_off) {
        const uint32_t frame_x = (uint32_t)(chroma_org_x + col_off);
        const uint32_t local_x = (uint32_t)(margin + col_off);
        for (int d = 1; d <= margin; ++d) {
            if (chroma_org_y - d < 0) {
                continue;
            }
            chroma_scratch[(uint32_t)(margin - d) * scratch_stride + local_x] =
                recon_frame[(uint32_t)(chroma_org_y - d) * rf_stride + frame_x];
        }
    }

    // Left band: cols -1..-margin down the block height (+ MHCCP bottom extension).
    int row_end = blk_height_uv + blk_height_uv;
    if (row_end > chroma_height - chroma_org_y) {
        row_end = chroma_height - chroma_org_y;
    }
    if (row_end > (int)CFL_NBR_CHROMA_DIM - margin) {
        row_end = (int)CFL_NBR_CHROMA_DIM - margin;
    }
    for (int row_off = 0; row_off < row_end; ++row_off) {
        const uint32_t frame_y = (uint32_t)(chroma_org_y + row_off);
        const uint32_t local_y = (uint32_t)(margin + row_off);
        for (int d = 1; d <= margin; ++d) {
            if (chroma_org_x - d < 0) {
                continue;
            }
            chroma_scratch[local_y * scratch_stride + (uint32_t)(margin - d)] =
                recon_frame[frame_y * rf_stride + (uint32_t)(chroma_org_x - d)];
        }
    }
}

// Stage up to MRL_NBR_LUMA_MARGIN extra reference lines above/left of the current luma block
// into ctx->mrl_temp_luma_recon, for MRLS (mrl_index != 0) prediction.
static void av2_mrl_stage_neighbor_luma(ModeDecisionContext* ctx) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, ctx->hbd_md);
    const int            frame_width    = (int)recon_pic->width;
    const int            frame_height   = (int)recon_pic->height;
    const int            blk_org_x      = (int)ctx->blk_org_x;
    const int            blk_org_y      = (int)ctx->blk_org_y;
    const int            margin         = MRL_NBR_LUMA_MARGIN;
    const int            align_margin   = MRL_NBR_LUMA_ALIGN_MARGIN;
    const uint32_t       scratch_stride = ctx->mrl_temp_luma_stride;
    uint16_t* const      luma_scratch   = ctx->mrl_temp_luma_recon;
    const uint8_t* const recon_frame    = recon_pic->y_buffer;
    const uint32_t       rf_stride      = (uint32_t)recon_pic->y_stride;
    const bool           hbd            = ctx->hbd_md != 0;
    assert(luma_scratch && recon_frame);

    // SB-row-boundary clamp.
    const bool is_sb_boundary = (blk_org_y % ctx->sb_size) == 0;
    const int  above_margin   = is_sb_boundary ? 1 : margin;

    // Above band: rows -1..-margin, columns 0..col_end.
    const int col_begin = 0;
    const int col_end   = AVMMIN(frame_width - blk_org_x, (int)MRL_NBR_LUMA_DIM - align_margin);
    for (int col_off = col_begin; col_off < col_end; ++col_off) {
        const uint32_t frame_x = (uint32_t)(blk_org_x + col_off);
        const uint32_t local_x = (uint32_t)(align_margin + col_off);
        for (int d = 1; d <= above_margin; ++d) {
            if (blk_org_y - d < 0) {
                continue;
            }
            luma_scratch[(uint32_t)(align_margin - d) * scratch_stride + local_x] = recon_sample(
                recon_frame, rf_stride, frame_x, (uint32_t)(blk_org_y - d), hbd);
        }
    }

    // Left band: cols -1..-margin, rows 0..row_end.
    const int row_end = AVMMIN(frame_height - blk_org_y, (int)MRL_NBR_LUMA_DIM - align_margin);
    for (int row_off = 0; row_off < row_end; ++row_off) {
        const uint32_t frame_y = (uint32_t)(blk_org_y + row_off);
        const uint32_t local_y = (uint32_t)(align_margin + row_off);
        for (int d = 1; d <= margin; ++d) {
            if (blk_org_x - d < 0) {
                continue;
            }
            luma_scratch[local_y * scratch_stride + (uint32_t)(align_margin - d)] = recon_sample(
                recon_frame, rf_stride, (uint32_t)(blk_org_x - d), frame_y, hbd);
        }
    }

    // Above-left corner
    for (int dy = 1; dy <= above_margin; ++dy) {
        if (blk_org_y - dy < 0) {
            continue;
        }
        for (int dx = 1; dx <= margin; ++dx) {
            if (blk_org_x - dx < 0) {
                continue;
            }
            luma_scratch[(uint32_t)(align_margin - dy) * scratch_stride + (uint32_t)(align_margin - dx)] = recon_sample(
                recon_frame, rf_stride, (uint32_t)(blk_org_x - dx), (uint32_t)(blk_org_y - dy), hbd);
        }
    }
}

// 8-bit version of av2_mrl_stage_neighbor_luma(), into ctx->mrl_temp_luma_recon8, from the 8-bit recon picture
static void mrl_stage_neighbor_luma_lbd(ModeDecisionContext* ctx) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, 0);
    const int            frame_width    = (int)recon_pic->width;
    const int            frame_height   = (int)recon_pic->height;
    const int            blk_org_x      = (int)ctx->blk_org_x;
    const int            blk_org_y      = (int)ctx->blk_org_y;
    const int            margin         = MRL_NBR_LUMA_MARGIN;
    const int            align_margin   = MRL_NBR_LUMA_ALIGN_MARGIN;
    const uint32_t       scratch_stride = ctx->mrl_temp_luma_stride;
    uint8_t* const       luma_scratch   = ctx->mrl_temp_luma_recon8;
    const uint8_t* const recon_frame    = recon_pic->y_buffer;
    const uint32_t       rf_stride      = (uint32_t)recon_pic->y_stride;
    assert(luma_scratch && recon_frame && !ctx->hbd_md);

    // SB-row-boundary clamp.
    const bool is_sb_boundary = (blk_org_y % ctx->sb_size) == 0;
    const int  above_margin   = is_sb_boundary ? 1 : margin;

    // Above band: rows -1..-margin, columns 0..col_end.
    const int col_end = AVMMIN(frame_width - blk_org_x, (int)MRL_NBR_LUMA_DIM - align_margin);
    for (int d = 1; d <= above_margin; ++d) {
        if (blk_org_y - d < 0) {
            continue;
        }
        if (col_end > 0) {
            svt_memcpy(luma_scratch + (uint32_t)(align_margin - d) * scratch_stride + align_margin,
                       recon_frame + (size_t)(blk_org_y - d) * rf_stride + blk_org_x,
                       (size_t)col_end);
        }
    }

    // Left band: cols -1..-margin, rows 0..row_end.
    const int row_end = AVMMIN(frame_height - blk_org_y, (int)MRL_NBR_LUMA_DIM - align_margin);
    for (int row_off = 0; row_off < row_end; ++row_off) {
        const uint8_t* const src = recon_frame + (size_t)(blk_org_y + row_off) * rf_stride;
        uint8_t* const       dst = luma_scratch + (uint32_t)(align_margin + row_off) * scratch_stride;
        for (int d = 1; d <= margin; ++d) {
            if (blk_org_x - d < 0) {
                continue;
            }
            dst[align_margin - d] = src[blk_org_x - d];
        }
    }

    // Above-left corner
    for (int dy = 1; dy <= above_margin; ++dy) {
        if (blk_org_y - dy < 0) {
            continue;
        }
        for (int dx = 1; dx <= margin; ++dx) {
            if (blk_org_x - dx < 0) {
                continue;
            }
            luma_scratch[(uint32_t)(align_margin - dy) * scratch_stride + (uint32_t)(align_margin - dx)] =
                recon_frame[(size_t)(blk_org_y - dy) * rf_stride + (blk_org_x - dx)];
        }
    }
}

void svt_av2_copy_recon_neighbors(ModeDecisionContext* ctx, int plane, int blk_org_x, int blk_org_y, int bwidth,
                                  int bheight, uint16_t* top_neigh_array, uint16_t* left_neigh_array) {
    const int          is_16bit    = !!ctx->hbd_md;
    NeighborArrayUnit* recon_neigh = plane == 0 ? (is_16bit ? ctx->luma_recon_na_16bit : ctx->recon_neigh_y)
        : plane == 1                            ? (is_16bit ? ctx->cb_recon_na_16bit : ctx->recon_neigh_cb)
                                                : (is_16bit ? ctx->cr_recon_na_16bit : ctx->recon_neigh_cr);

    // Copy neighbour arrays
    if (is_16bit) {
        if (blk_org_y != 0) {
            const uint16_t* top = (const uint16_t*)svt_aom_na_top_ptr(recon_neigh, blk_org_x);
            svt_memcpy(&top_neigh_array[1], top, (size_t)(bwidth * 2) * sizeof(uint16_t));
        }
        if (blk_org_x != 0) {
            const uint16_t* left = (const uint16_t*)svt_aom_na_left_ptr(recon_neigh, blk_org_y);
            svt_memcpy(&left_neigh_array[1], left, (size_t)(bheight * 2) * sizeof(uint16_t));
        }
        if (blk_org_y != 0 && blk_org_x != 0) {
            const uint16_t* top_left = (const uint16_t*)svt_aom_na_topleft_ptr(recon_neigh, blk_org_x, blk_org_y);
            top_neigh_array[0] = left_neigh_array[0] = *top_left;
        }
    } else {
        if (blk_org_y != 0) {
            const uint8_t* top = svt_aom_na_top_ptr(recon_neigh, blk_org_x);
            for (int i = 0; i < (bwidth * 2); i++) {
                top_neigh_array[1 + i] = (uint16_t)top[i];
            }
        }
        if (blk_org_x != 0) {
            const uint8_t* left = svt_aom_na_left_ptr(recon_neigh, blk_org_y);
            for (int i = 0; i < (bheight * 2); i++) {
                left_neigh_array[1 + i] = (uint16_t)left[i];
            }
        }
        if (blk_org_y != 0 && blk_org_x != 0) {
            top_neigh_array[0] = left_neigh_array[0] = (uint16_t)*svt_aom_na_topleft_ptr(
                recon_neigh, blk_org_x, blk_org_y);
        }
    }
}

// 8-bit version of svt_av2_copy_recon_neighbors(), from the 8-bit neighbour arrays
static void copy_recon_neighbors_lbd(ModeDecisionContext* ctx, int plane, int blk_org_x, int blk_org_y, int bwidth,
                                     int bheight, uint8_t* top_neigh_array, uint8_t* left_neigh_array) {
    NeighborArrayUnit* recon_neigh = plane == 0 ? ctx->recon_neigh_y
        : plane == 1                            ? ctx->recon_neigh_cb
                                                : ctx->recon_neigh_cr;

    // Copy neighbour arrays
    if (blk_org_y != 0) {
        const uint8_t* top = svt_aom_na_top_ptr(recon_neigh, blk_org_x);
        svt_memcpy(&top_neigh_array[1], top, (size_t)(bwidth * 2));
    }
    if (blk_org_x != 0) {
        const uint8_t* left = svt_aom_na_left_ptr(recon_neigh, blk_org_y);
        svt_memcpy(&left_neigh_array[1], left, (size_t)(bheight * 2));
    }
    if (blk_org_y != 0 && blk_org_x != 0) {
        top_neigh_array[0] = left_neigh_array[0] = *svt_aom_na_topleft_ptr(recon_neigh, blk_org_x, blk_org_y);
    }
}

void svt_av2_copy_interintra_neighbors(ModeDecisionContext* ctx, const AV2_COMMON* cm, MACROBLOCKD* xd) {
    for (int plane = 0; plane < av2_num_planes(cm); ++plane) {
        if (plane && !xd->is_chroma_ref) {
            break;
        }
        const struct macroblockd_plane* pd          = &xd->plane[plane];
        const BLOCK_SIZE                plane_bsize = get_mb_plane_block_size(
            xd, xd->mi[0], plane, pd->subsampling_x, pd->subsampling_y);
        svt_av2_copy_recon_neighbors(ctx,
                                     plane,
                                     plane ? ctx->round_origin_x >> pd->subsampling_x : ctx->blk_org_x,
                                     plane ? ctx->round_origin_y >> pd->subsampling_y : ctx->blk_org_y,
                                     block_size_wide[plane_bsize],
                                     block_size_high[plane_bsize],
                                     xd->interintra_top_neigh[plane],
                                     xd->interintra_left_neigh[plane]);
    }
}

// 8-bit version of svt_av2_copy_interintra_neighbors() (av2_build_interintra_predictor_lbd()): the 8-bit neighbours
// go to the start of the 16-bit arrays
void svt_av2_copy_interintra_neighbors_lbd(ModeDecisionContext* ctx, const AV2_COMMON* cm, MACROBLOCKD* xd) {
    for (int plane = 0; plane < av2_num_planes(cm); ++plane) {
        if (plane && !xd->is_chroma_ref) {
            break;
        }
        const struct macroblockd_plane* pd          = &xd->plane[plane];
        const BLOCK_SIZE                plane_bsize = get_mb_plane_block_size(
            xd, xd->mi[0], plane, pd->subsampling_x, pd->subsampling_y);
        copy_recon_neighbors_lbd(ctx,
                                 plane,
                                 plane ? ctx->round_origin_x >> pd->subsampling_x : ctx->blk_org_x,
                                 plane ? ctx->round_origin_y >> pd->subsampling_y : ctx->blk_org_y,
                                 block_size_wide[plane_bsize],
                                 block_size_high[plane_bsize],
                                 (uint8_t*)xd->interintra_top_neigh[plane],
                                 (uint8_t*)xd->interintra_left_neigh[plane]);
    }
}

// Fill the border of the luma window with the neighbours of the current block, at the start of the block
void svt_aom_intra_win_stage_luma(ModeDecisionContext* ctx) {
    const int          stride      = (int)ctx->intra_win_stride;
    uint16_t* const    org         = ctx->intra_win_luma + (size_t)INTRA_WIN_ORIGIN_Y * stride + INTRA_WIN_ORIGIN_X;
    const int          bwidth      = ctx->blk_geom->bwidth;
    const int          bheight     = ctx->blk_geom->bheight;
    const int          blk_org_x   = ctx->blk_org_x;
    const int          blk_org_y   = ctx->blk_org_y;
    const bool         is_16bit    = ctx->hbd_md != 0;
    NeighborArrayUnit* recon_neigh = is_16bit ? ctx->luma_recon_na_16bit : ctx->recon_neigh_y;

    assert(bwidth * 2 <= INTRA_WIN_DIM_X(ctx->sb_size) - INTRA_WIN_ORIGIN_X);
    assert(bheight * 2 <= INTRA_WIN_DIM_Y(ctx->sb_size) - INTRA_WIN_ORIGIN_Y);

    // Row above and top-right, clamped to the neighbour array
    if (blk_org_y != 0) {
        const uint8_t* top   = svt_aom_na_top_ptr(recon_neigh, blk_org_x);
        const int      top_n = AVMMIN(bwidth * 2, (int)recon_neigh->top_array_size - blk_org_x);
        if (is_16bit) {
            svt_memcpy(org - stride, top, (size_t)top_n * sizeof(uint16_t));
        } else {
            svt_convert_8bit_to_16bit(
                (uint8_t*)top, (uint32_t)top_n, org - stride, (uint32_t)stride, (uint32_t)top_n, 1);
        }
    }
    // Column left and bottom-left, clamped to the neighbour array
    if (blk_org_x != 0) {
        const uint8_t* left   = svt_aom_na_left_ptr(recon_neigh, blk_org_y);
        const int      left_n = AVMMIN(bheight * 2, (int)recon_neigh->left_array_size - blk_org_y);
        for (int i = 0; i < left_n; i++) {
            org[i * stride - 1] = is_16bit ? ((const uint16_t*)left)[i] : left[i];
        }
    }
    // Top-left
    if (blk_org_y != 0 && blk_org_x != 0) {
        const uint8_t* top_left = svt_aom_na_topleft_ptr(recon_neigh, blk_org_x, blk_org_y);
        org[-stride - 1]        = is_16bit ? *(const uint16_t*)top_left : *top_left;
    }

    // MRL reference lines 2..MRL_LINE_NUMBER of the luma predicted in the window (TX partitioned or larger than 64)
    if (!ctx->mrls_ctrls.enabled) {
        return;
    }
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, ctx->hbd_md);
    const uint8_t* const recon_frame  = recon_pic->y_buffer;
    const uint32_t       rf_stride    = (uint32_t)recon_pic->y_stride;
    const int            margin       = MRL_LINE_NUMBER;
    const int            above_margin = (blk_org_y % ctx->sb_size) == 0 ? 1 : margin;
    const int            col_end      = AVMMIN((int)recon_pic->width - blk_org_x, bwidth * 2);
    const int            row_end      = AVMMIN((int)recon_pic->height - blk_org_y, bheight * 2);
    for (int d = 2; d <= above_margin && blk_org_y - d >= 0; ++d) {
        const int c_start = AVMMAX(-margin, -blk_org_x);
        const int width   = col_end - c_start;
        if (width <= 0) {
            continue;
        }
        uint16_t* const dst_row = org - d * stride + c_start;
        if (is_16bit) {
            const uint16_t* const src_row = (const uint16_t*)recon_frame + (size_t)(blk_org_y - d) * rf_stride +
                (blk_org_x + c_start);
            svt_memcpy(dst_row, src_row, (size_t)width * sizeof(uint16_t));
        } else {
            const uint8_t* const src_row = recon_frame + (size_t)(blk_org_y - d) * rf_stride + (blk_org_x + c_start);
            svt_convert_8bit_to_16bit((uint8_t*)src_row, rf_stride, dst_row, (uint32_t)stride, (uint32_t)width, 1);
        }
    }
    for (int d = 2; d <= margin && blk_org_x - d >= 0; ++d) {
        for (int r = -1; r < row_end; ++r) {
            if (blk_org_y + r >= 0) {
                org[r * stride - d] = recon_sample(
                    recon_frame, rf_stride, (uint32_t)(blk_org_x - d), (uint32_t)(blk_org_y + r), is_16bit);
            }
        }
    }
}

// 8-bit version of svt_aom_intra_win_stage_luma(), into ctx->intra_win_luma8 (8-bit encodes)
void svt_aom_intra_win_stage_luma_lbd(ModeDecisionContext* ctx) {
    const int          stride      = (int)ctx->intra_win_stride;
    uint8_t* const     org         = ctx->intra_win_luma8 + (size_t)INTRA_WIN_ORIGIN_Y * stride + INTRA_WIN_ORIGIN_X;
    const int          bwidth      = ctx->blk_geom->bwidth;
    const int          bheight     = ctx->blk_geom->bheight;
    const int          blk_org_x   = ctx->blk_org_x;
    const int          blk_org_y   = ctx->blk_org_y;
    NeighborArrayUnit* recon_neigh = ctx->recon_neigh_y;

    assert(bwidth * 2 <= INTRA_WIN_DIM_X(ctx->sb_size) - INTRA_WIN_ORIGIN_X);
    assert(bheight * 2 <= INTRA_WIN_DIM_Y(ctx->sb_size) - INTRA_WIN_ORIGIN_Y);

    // Row above and top-right, clamped to the neighbour array
    if (blk_org_y != 0) {
        const uint8_t* top   = svt_aom_na_top_ptr(recon_neigh, blk_org_x);
        const int      top_n = AVMMIN(bwidth * 2, (int)recon_neigh->top_array_size - blk_org_x);
        svt_memcpy(org - stride, top, (size_t)top_n);
    }
    // Column left and bottom-left, clamped to the neighbour array
    if (blk_org_x != 0) {
        const uint8_t* left   = svt_aom_na_left_ptr(recon_neigh, blk_org_y);
        const int      left_n = AVMMIN(bheight * 2, (int)recon_neigh->left_array_size - blk_org_y);
        for (int i = 0; i < left_n; i++) {
            org[i * stride - 1] = left[i];
        }
    }
    // Top-left
    if (blk_org_y != 0 && blk_org_x != 0) {
        const uint8_t* top_left = svt_aom_na_topleft_ptr(recon_neigh, blk_org_x, blk_org_y);
        org[-stride - 1]        = *top_left;
    }

    // MRL reference lines 2..MRL_LINE_NUMBER of the luma predicted in the window (TX partitioned or larger than 64)
    if (!ctx->mrls_ctrls.enabled) {
        return;
    }
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, false);
    const uint8_t* const recon_frame  = recon_pic->y_buffer;
    const uint32_t       rf_stride    = (uint32_t)recon_pic->y_stride;
    const int            margin       = MRL_LINE_NUMBER;
    const int            above_margin = (blk_org_y % ctx->sb_size) == 0 ? 1 : margin;
    const int            col_end      = AVMMIN((int)recon_pic->width - blk_org_x, bwidth * 2);
    const int            row_end      = AVMMIN((int)recon_pic->height - blk_org_y, bheight * 2);
    for (int d = 2; d <= above_margin && blk_org_y - d >= 0; ++d) {
        const int c_start = AVMMAX(-margin, -blk_org_x);
        const int width   = col_end - c_start;
        if (width <= 0) {
            continue;
        }
        uint8_t* const       dst_row = org - d * stride + c_start;
        const uint8_t* const src_row = recon_frame + (size_t)(blk_org_y - d) * rf_stride + (blk_org_x + c_start);
        svt_memcpy(dst_row, src_row, (size_t)width);
    }
    for (int d = 2; d <= margin && blk_org_x - d >= 0; ++d) {
        for (int r = -1; r < row_end; ++r) {
            if (blk_org_y + r >= 0) {
                org[r * stride - d] = (uint8_t)recon_sample(
                    recon_frame, rf_stride, (uint32_t)(blk_org_x - d), (uint32_t)(blk_org_y + r), false);
            }
        }
    }
}

// Luma prediction of a block larger than 64: predict each 64x64 TX unit in the intra window, using the
// prediction of the previous units as their neighbours, then copy the block to cand_bf->pred.
static void build_luma_pred_above_64_hbd(ModeDecisionContext* ctx, const AV2_COMMON* cm, MACROBLOCKD* xd,
                                         ModeDecisionCandidateBuffer* cand_bf) {
    assert(ctx->hbd_md);
    struct macroblockd_plane* const pd         = &xd->plane[AVM_PLANE_Y];
    const BLOCK_SIZE                bsize      = xd->mi[0]->sb_type[PLANE_TYPE_Y];
    const int                       bwidth     = block_size_wide[bsize];
    const int                       bheight    = block_size_high[bsize];
    const int                       win_stride = (int)ctx->intra_win_stride;
    uint16_t* const win_org = ctx->intra_win_luma + (size_t)INTRA_WIN_ORIGIN_Y * win_stride + INTRA_WIN_ORIGIN_X;
    pd->dst.buf             = win_org;
    pd->dst.stride          = win_stride;
    pd->dst.buf8            = NULL;
    pd->dst.stride8         = 0;
    intra_model_yrd(cm, ctx->av2x, bsize);
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], AVM_PLANE_Y);
    cand_bf->cand->mbmi.is_wide_angle[0][wtxb]     = xd->mi[0]->is_wide_angle[0][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[0][wtxb] = xd->mi[0]->mapped_intra_mode[0][wtxb];

    uint16_t* const dst16      = (uint16_t*)cand_bf->pred->buffer[AVM_PLANE_Y];
    const int32_t   dst_stride = cand_bf->pred->stride[AVM_PLANE_Y];
    for (int r = 0; r < bheight; ++r) {
        svt_memcpy(&dst16[r * dst_stride], &win_org[(size_t)r * win_stride], (size_t)bwidth * sizeof(uint16_t));
    }
    aim_xd_dst16_to_cand_pred(xd, cand_bf, AVM_PLANE_Y);
}

// 8-bit version of the above: in the 8-bit window, copied to cand_bf->pred
static void build_luma_pred_above_64_lbd(ModeDecisionContext* ctx, const AV2_COMMON* cm, MACROBLOCKD* xd,
                                         ModeDecisionCandidateBuffer* cand_bf) {
    struct macroblockd_plane* const pd         = &xd->plane[AVM_PLANE_Y];
    const BLOCK_SIZE                bsize      = xd->mi[0]->sb_type[PLANE_TYPE_Y];
    const int                       bwidth     = block_size_wide[bsize];
    const int                       bheight    = block_size_high[bsize];
    const int                       win_stride = (int)ctx->intra_win_stride;
    uint8_t* const win_org = ctx->intra_win_luma8 + (size_t)INTRA_WIN_ORIGIN_Y * win_stride + INTRA_WIN_ORIGIN_X;
    pd->dst.buf8           = win_org;
    pd->dst.stride8        = win_stride;
    pd->dst.buf            = NULL;
    pd->dst.stride         = 0;
    intra_model_yrd_lbd(cm, ctx->av2x, bsize);
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], AVM_PLANE_Y);
    cand_bf->cand->mbmi.is_wide_angle[0][wtxb]     = xd->mi[0]->is_wide_angle[0][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[0][wtxb] = xd->mi[0]->mapped_intra_mode[0][wtxb];

    uint8_t* const dst8        = cand_bf->pred->buffer[AVM_PLANE_Y];
    const int32_t  dst8_stride = cand_bf->pred->stride[AVM_PLANE_Y];
    for (int r = 0; r < bheight; ++r) {
        svt_memcpy(&dst8[r * dst8_stride], &win_org[(size_t)r * win_stride], (size_t)bwidth);
    }
    aim_xd_dst8_to_cand_pred(xd, cand_bf, AVM_PLANE_Y);
}

// Luma prediction in the 8-bit MD, straight into cand_bf->pred: from the 8-bit neighbour arrays, or from the staged
// 8-bit MRL window for a non-default reference line
static void build_luma_pred_lbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                ModeDecisionCandidateBuffer* cand_bf) {
    const MB_MODE_INFO* const             mbmi = xd->mi[0];
    const struct macroblockd_plane* const pd   = &xd->plane[AVM_PLANE_Y];
    const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, AVM_PLANE_Y, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    tx_size     = max_txsize_rect_lookup[plane_bsize]; //CHKN TODO: TXS is off now
    aim_xd_dst8_to_cand_pred(xd, cand_bf, AVM_PLANE_Y);

    uint8_t top_neigh_lbd[64 * 2 + 1];
    uint8_t left_neigh_lbd[64 * 2 + 1];
    // MRL reads the staged MRL window, the other modes the neighbour arrays (ref == NULL)
    const uint8_t* ref        = NULL;
    int            ref_stride = 1;
    if (mbmi->mrl_index) {
        if (!ctx->mrl_nbr_staged_lbd) {
            mrl_stage_neighbor_luma_lbd(ctx);
            ctx->mrl_nbr_staged_lbd = true;
        }
        ref = ctx->mrl_temp_luma_recon8 + (uint32_t)MRL_NBR_LUMA_ALIGN_MARGIN * ctx->mrl_temp_luma_stride +
            MRL_NBR_LUMA_ALIGN_MARGIN;
        ref_stride = (int)ctx->mrl_temp_luma_stride;
    } else {
        copy_recon_neighbors_lbd(ctx,
                                 AVM_PLANE_Y,
                                 ctx->blk_org_x,
                                 ctx->blk_org_y,
                                 block_size_wide[plane_bsize],
                                 block_size_high[plane_bsize],
                                 top_neigh_lbd,
                                 left_neigh_lbd);
    }
    av2_predict_intra_block_lbd(cm,
                                xd,
                                pd->width,
                                pd->height,
                                tx_size,
                                mbmi->mode,
                                mbmi->angle_delta[PLANE_TYPE_Y] * ANGLE_STEP,
                                mbmi->palette_mode_info.palette_size[0] > 0,
                                ref,
                                ref_stride,
                                cand_bf->pred->buffer[AVM_PLANE_Y],
                                cand_bf->pred->stride[AVM_PLANE_Y],
                                0,
                                0,
                                AVM_PLANE_Y,
                                top_neigh_lbd,
                                left_neigh_lbd);
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], AVM_PLANE_Y);
    cand_bf->cand->mbmi.is_wide_angle[0][wtxb]     = xd->mi[0]->is_wide_angle[0][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[0][wtxb] = xd->mi[0]->mapped_intra_mode[0][wtxb];
}

// Luma prediction in the 10-bit MD, straight into cand_bf->pred, or in the staged MRL window for a non-default
// reference line, copied to cand_bf->pred
static void build_luma_pred_hbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                ModeDecisionCandidateBuffer* cand_bf) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    aim_xd_dst16_to_cand_pred(xd, cand_bf, AVM_PLANE_Y);

    // MRLS neighbor staging: only when a non-default reference line is actually in use
    ctx->mrl_recon_staged = mbmi->mrl_index != 0;
    if (ctx->mrl_recon_staged) {
        if (ctx->mrl_nbr_staged_hbd != (int8_t)ctx->hbd_md) {
            av2_mrl_stage_neighbor_luma(ctx);
            ctx->mrl_nbr_staged_hbd = (int8_t)ctx->hbd_md;
        }
        // Origin uses MRL_NBR_LUMA_ALIGN_MARGIN (not MRL_NBR_LUMA_MARGIN) so dst lands on a
        // 16-byte boundary -- required by aligned SIMD predictors (e.g. `mova`-based SSE2
        // V_PRED/H_PRED) that can write here directly when a non-default mrl_index still
        // resolves to angle 90/180. See MRL_NBR_LUMA_ALIGN_MARGIN's comment in md_process.h.
        xd->plane[AVM_PLANE_Y].dst.buf = ctx->mrl_temp_luma_recon +
            (uint32_t)MRL_NBR_LUMA_ALIGN_MARGIN * ctx->mrl_temp_luma_stride + MRL_NBR_LUMA_ALIGN_MARGIN;
        xd->plane[AVM_PLANE_Y].dst.stride = (int)ctx->mrl_temp_luma_stride;
    }

    const struct macroblockd_plane* const pd = &xd->plane[AVM_PLANE_Y];
    const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, AVM_PLANE_Y, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    tx_size     = max_txsize_rect_lookup[plane_bsize]; //CHKN TODO: TXS is off now

    uint16_t top_neigh_array[(64 * 2 + 1) * 2];
    uint16_t left_neigh_array[(64 * 2 + 1) * 2];
    svt_av2_copy_recon_neighbors(ctx,
                                 AVM_PLANE_Y,
                                 ctx->blk_org_x,
                                 ctx->blk_org_y,
                                 block_size_wide[plane_bsize],
                                 block_size_high[plane_bsize],
                                 top_neigh_array,
                                 left_neigh_array);
    av2_predict_intra_block_facade(cm, xd, AVM_PLANE_Y, 0, 0, tx_size, top_neigh_array, left_neigh_array);

    // We are updating these fields, as they may be updated by intra pred in wide_angle_mapping
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], AVM_PLANE_Y);
    cand_bf->cand->mbmi.is_wide_angle[0][wtxb]     = xd->mi[0]->is_wide_angle[0][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[0][wtxb] = xd->mi[0]->mapped_intra_mode[0][wtxb];

    // The MRL prediction is built in its window: copy it to cand_bf->pred, un-stage the window and re-aim pd->dst at
    // the candidate prediction
    if (ctx->mrl_recon_staged) {
        uint16_t* const dst16      = (uint16_t*)cand_bf->pred->buffer[AVM_PLANE_Y];
        const int32_t   dst_stride = cand_bf->pred->stride[AVM_PLANE_Y];
        for (int r = 0; r < tx_size_high[tx_size]; ++r) {
            svt_memcpy(&dst16[r * dst_stride],
                       &xd->plane[AVM_PLANE_Y].dst.buf[r * xd->plane[AVM_PLANE_Y].dst.stride],
                       (size_t)tx_size_wide[tx_size] * sizeof(uint16_t));
        }
        aim_xd_dst16_to_cand_pred(xd, cand_bf, AVM_PLANE_Y);
        ctx->mrl_recon_staged = false;
    }
}

// Chroma prediction in the CfL search of the 8-bit MD: in the staged 8-bit window, copied to cand_bf->pred
static void build_cfl_window_pred_lbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                      ModeDecisionCandidateBuffer* cand_bf, int plane) {
    assert(ctx->cfl_lbd);
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    av2_cfl_stage_neighbor_chroma_lbd(ctx, xd, plane);
    xd->plane[plane].dst.buf8 = ctx->cfl_temp_chroma_recon8 + CFL_NBR_CHROMA_MARGIN * ctx->cfl_temp_chroma_stride +
        CFL_NBR_CHROMA_MARGIN;
    xd->plane[plane].dst.stride8 = (int)ctx->cfl_temp_chroma_stride;
    xd->plane[plane].dst.buf     = NULL;
    xd->plane[plane].dst.stride  = 0;

    const struct macroblockd_plane* const pd = &xd->plane[plane];
    const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    tx_size     = av2_get_tx_size(plane, xd);

    // The intra part of the prediction reads the neighbour arrays, as on the 16-bit path; the CfL / MHCCP
    // neighbours are read in the windows
    uint8_t top_neigh_lbd[(64 * 2 + 1) * 2];
    uint8_t left_neigh_lbd[(64 * 2 + 1) * 2];
    copy_recon_neighbors_lbd(ctx,
                             plane,
                             ctx->round_origin_x >> pd->subsampling_x,
                             ctx->round_origin_y >> pd->subsampling_y,
                             block_size_wide[plane_bsize],
                             block_size_high[plane_bsize],
                             top_neigh_lbd,
                             left_neigh_lbd);
    const struct macroblockd_plane* const pd_y = &xd->plane[AVM_PLANE_Y];
    av2_predict_intra_block_facade_lbd(cm,
                                       xd,
                                       plane,
                                       0,
                                       0,
                                       tx_size,
                                       pd->dst.buf8,
                                       pd->dst.stride8,
                                       pd_y->dst.buf8,
                                       pd_y->dst.stride8,
                                       top_neigh_lbd,
                                       left_neigh_lbd);
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], plane);
    cand_bf->cand->mbmi.is_wide_angle[1][wtxb]     = xd->mi[0]->is_wide_angle[1][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[1][wtxb] = xd->mi[0]->mapped_intra_mode[1][wtxb];

    uint8_t* const dst8        = cand_bf->pred->buffer[plane];
    const int32_t  dst8_stride = cand_bf->pred->stride[plane];
    for (int r = 0; r < tx_size_high[tx_size]; ++r) {
        svt_memcpy(&dst8[r * dst8_stride],
                   &xd->plane[plane].dst.buf8[r * xd->plane[plane].dst.stride8],
                   (size_t)tx_size_wide[tx_size]);
    }
}

// Chroma prediction in the CfL search of the 10-bit MD: in the staged window, copied to cand_bf->pred (pd->dst stays
// on the window until the search un-stages it)
static void build_cfl_window_pred_hbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                      ModeDecisionCandidateBuffer* cand_bf, int plane) {
    assert(!ctx->cfl_lbd);
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    av2_cfl_stage_neighbor_chroma(ctx, xd, plane);
    xd->plane[plane].dst.buf = ctx->cfl_temp_chroma_recon + CFL_NBR_CHROMA_MARGIN * ctx->cfl_temp_chroma_stride +
        CFL_NBR_CHROMA_MARGIN;
    xd->plane[plane].dst.stride  = (int)ctx->cfl_temp_chroma_stride;
    xd->plane[plane].dst.buf8    = NULL;
    xd->plane[plane].dst.stride8 = 0;

    const struct macroblockd_plane* const pd = &xd->plane[plane];
    const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    tx_size     = av2_get_tx_size(plane, xd);

    uint16_t top_neigh_array[(64 * 2 + 1) * 2];
    uint16_t left_neigh_array[(64 * 2 + 1) * 2];
    svt_av2_copy_recon_neighbors(ctx,
                                 plane,
                                 ctx->round_origin_x >> pd->subsampling_x,
                                 ctx->round_origin_y >> pd->subsampling_y,
                                 block_size_wide[plane_bsize],
                                 block_size_high[plane_bsize],
                                 top_neigh_array,
                                 left_neigh_array);
    av2_predict_intra_block_facade(cm, xd, plane, 0, 0, tx_size, top_neigh_array, left_neigh_array);

    // We are updating these fields, as they may be updated by intra pred in wide_angle_mapping
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], plane);
    cand_bf->cand->mbmi.is_wide_angle[1][wtxb]     = xd->mi[0]->is_wide_angle[1][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[1][wtxb] = xd->mi[0]->mapped_intra_mode[1][wtxb];

    uint16_t* const dst16      = (uint16_t*)cand_bf->pred->buffer[plane];
    const int32_t   dst_stride = cand_bf->pred->stride[plane];
    for (int r = 0; r < tx_size_high[tx_size]; ++r) {
        svt_memcpy(&dst16[r * dst_stride],
                   &xd->plane[plane].dst.buf[r * xd->plane[plane].dst.stride],
                   (size_t)tx_size_wide[tx_size] * sizeof(uint16_t));
    }
}

// Chroma prediction in the 8-bit MD, straight into cand_bf->pred (the CfL modes are predicted in the CfL window)
static void build_chroma_pred_lbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                  ModeDecisionCandidateBuffer* cand_bf, int plane) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    assert(mbmi->uv_mode != UV_CFL_PRED);
    aim_xd_dst8_to_cand_pred(xd, cand_bf, plane);

    // The chroma-reference-aware plane block size: for a merged / offset_started chroma-owning block (e.g. a narrow
    // 4xN/Nx4 block from a 3-way partition), the real chroma area is the full chroma-reference group
    // (chroma_ref_info.bsize_base), not this leaf's own size.
    const struct macroblockd_plane* const pd = &xd->plane[plane];
    const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    tx_size     = av2_get_tx_size(plane, xd);

    uint8_t top_neigh_lbd[(64 * 2 + 1) * 2];
    uint8_t left_neigh_lbd[(64 * 2 + 1) * 2];
    copy_recon_neighbors_lbd(ctx,
                             plane,
                             ctx->round_origin_x >> pd->subsampling_x,
                             ctx->round_origin_y >> pd->subsampling_y,
                             block_size_wide[plane_bsize],
                             block_size_high[plane_bsize],
                             top_neigh_lbd,
                             left_neigh_lbd);
    av2_predict_intra_block_facade_lbd(cm,
                                       xd,
                                       plane,
                                       0,
                                       0,
                                       tx_size,
                                       cand_bf->pred->buffer[plane],
                                       cand_bf->pred->stride[plane],
                                       NULL,
                                       0,
                                       top_neigh_lbd,
                                       left_neigh_lbd);
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], plane);
    cand_bf->cand->mbmi.is_wide_angle[1][wtxb]     = xd->mi[0]->is_wide_angle[1][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[1][wtxb] = xd->mi[0]->mapped_intra_mode[1][wtxb];
}

// Chroma prediction in the 10-bit MD, straight into cand_bf->pred
static void build_chroma_pred_hbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                  ModeDecisionCandidateBuffer* cand_bf, int plane) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    aim_xd_dst16_to_cand_pred(xd, cand_bf, plane);

    // The chroma-reference-aware plane block size: for a merged / offset_started chroma-owning block (e.g. a narrow
    // 4xN/Nx4 block from a 3-way partition), the real chroma area is the full chroma-reference group
    // (chroma_ref_info.bsize_base), not this leaf's own size.
    const struct macroblockd_plane* const pd = &xd->plane[plane];
    const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, pd->subsampling_x, pd->subsampling_y);
    const TX_SIZE    tx_size     = av2_get_tx_size(plane, xd);

    uint16_t top_neigh_array[(64 * 2 + 1) * 2];
    uint16_t left_neigh_array[(64 * 2 + 1) * 2];
    svt_av2_copy_recon_neighbors(ctx,
                                 plane,
                                 ctx->round_origin_x >> pd->subsampling_x,
                                 ctx->round_origin_y >> pd->subsampling_y,
                                 block_size_wide[plane_bsize],
                                 block_size_high[plane_bsize],
                                 top_neigh_array,
                                 left_neigh_array);
    av2_predict_intra_block_facade(cm, xd, plane, 0, 0, tx_size, top_neigh_array, left_neigh_array);

    // We are updating these fields, as they may be updated by intra pred in wide_angle_mapping
    const int wtxb                                 = get_tx_partition_idx(xd->mi[0], plane);
    cand_bf->cand->mbmi.is_wide_angle[1][wtxb]     = xd->mi[0]->is_wide_angle[1][wtxb];
    cand_bf->cand->mbmi.mapped_intra_mode[1][wtxb] = xd->mi[0]->mapped_intra_mode[1][wtxb];
}

// The intra prediction of the 8-bit MD: every plane at 8 bits, no 16-bit buffer
static void intra_prediction_lbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                 ModeDecisionCandidateBuffer* cand_bf, int start_plane, int end_plane) {
    for (int plane = start_plane; plane < end_plane; ++plane) {
        if (plane == AVM_PLANE_Y) {
            if (coding_block_disallows_tx_partitioning(ctx->blk_geom->bsize)) {
                assert(ctx->intra_win_luma8);
                build_luma_pred_above_64_lbd(ctx, cm, xd, cand_bf);
            } else {
                build_luma_pred_lbd(ctx, cm, xd, cand_bf);
            }
        } else if (ctx->cfl_recon_staged) {
            build_cfl_window_pred_lbd(ctx, cm, xd, cand_bf, plane);
        } else {
            build_chroma_pred_lbd(ctx, cm, xd, cand_bf, plane);
        }
    }
}

// The intra prediction of the 10-bit MD
static void intra_prediction_hbd(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                 ModeDecisionCandidateBuffer* cand_bf, int start_plane, int end_plane) {
    for (int plane = start_plane; plane < end_plane; ++plane) {
        if (plane == AVM_PLANE_Y) {
            if (coding_block_disallows_tx_partitioning(ctx->blk_geom->bsize)) {
                build_luma_pred_above_64_hbd(ctx, cm, xd, cand_bf);
            } else {
                build_luma_pred_hbd(ctx, cm, xd, cand_bf);
            }
        } else if (ctx->cfl_recon_staged) {
            build_cfl_window_pred_hbd(ctx, cm, xd, cand_bf, plane);
        } else {
            build_chroma_pred_hbd(ctx, cm, xd, cand_bf, plane);
        }
    }
}

void svt2_build_av2_intra_prediction(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                     ModeDecisionCandidateBuffer* cand_bf) {
    xd->cfl.subsampling_x                 = cm->seq_params.subsampling_x;
    xd->cfl.subsampling_y                 = cm->seq_params.subsampling_y;
    xd->cfl.use_dc_pred_cache             = 0;
    xd->cfl.dc_pred_is_cached[CFL_PRED_U] = 0;
    xd->cfl.dc_pred_is_cached[CFL_PRED_V] = 0;
    const int start_plane                 = ctx->uv_intra_comp_only ? 1 : 0;
    const int end_plane                   = ctx->mds_do_chroma && xd->is_chroma_ref ? MAX_PLANES : 1;
    if (ctx->hbd_md) {
        intra_prediction_hbd(ctx, cm, xd, cand_bf, start_plane, end_plane);
    } else {
        intra_prediction_lbd(ctx, cm, xd, cand_bf, start_plane, end_plane);
    }
}
