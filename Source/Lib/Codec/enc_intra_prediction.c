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
#include "common_utils.h"
#include "avm_compat/av2/encoder/block.h"
#include "enc_inter_prediction.h"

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

SvtErrorType svt_aom_update_neighbor_samples_array_open_loop_mb(uint8_t use_top_righ_bottom_left,
                                                                uint8_t update_top_neighbor, uint8_t* above_ref,
                                                                uint8_t* left_ref, PictureBufferDesc* input_ptr,
                                                                uint32_t stride, uint32_t src_origin_x,
                                                                uint32_t src_origin_y, uint8_t bwidth,
                                                                uint8_t bheight) {
    SvtErrorType return_error = SVT_ErrorNone;

    uint32_t idx;
    uint8_t* src_ptr;
    uint8_t* read_ptr;
    uint32_t count;

    uint32_t width              = input_ptr->width;
    uint32_t height             = input_ptr->height;
    uint32_t block_width_neigh  = use_top_righ_bottom_left ? bwidth << 1 : bwidth;
    uint32_t block_height_neigh = use_top_righ_bottom_left ? bheight << 1 : bheight;
    // Adjust the Source ptr to start at the origin of the block being updated
    src_ptr = input_ptr->y_buffer + (((src_origin_y)*stride) + (src_origin_x));

    //Initialise the Luma Intra Reference Array to the mid range value 128 (for CUs at the picture boundaries)
    SVT_MEMSET(above_ref, 127, block_width_neigh + 1);
    SVT_MEMSET(left_ref, 129, block_height_neigh + 1);

    // Get the upper left sample
    if (src_origin_x != 0 && src_origin_y != 0) {
        read_ptr   = src_ptr - stride - 1;
        *above_ref = *read_ptr;
        *left_ref  = *read_ptr;
        left_ref++;
        above_ref++;
    } else {
        *above_ref = *left_ref = 128;
        left_ref++;
        above_ref++;
    }
    // Get the left-column
    count = block_width_neigh;
    if (src_origin_x != 0) {
        read_ptr = src_ptr - 1;
        if (src_origin_y == 0) {
            *(left_ref - 1) = *read_ptr;
        }
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        for (idx = 0; idx < count; ++idx) {
            *left_ref = *read_ptr;
            read_ptr += stride;
            left_ref++;
        }
        left_ref += (block_width_neigh - count);
        if (use_top_righ_bottom_left) {
            // pading unknown left bottom pixels with value at(-1, -15)
            for (idx = 0; idx < bheight; idx++) {
                *(left_ref - bheight + idx) = *(left_ref - bheight - 1);
            }
        }
    } else if (src_origin_y != 0) {
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        SVT_MEMSET(left_ref - 1, *(src_ptr - stride), count + 1);
        *(above_ref - 1) = *(src_ptr - stride);
    } else {
        left_ref += count;
    }

    // Get the top-row
    count = block_width_neigh;
    if (src_origin_y != 0) {
        if (update_top_neighbor) {
            read_ptr = src_ptr - stride;
            count    = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
            svt_memcpy(above_ref, read_ptr, count);
        }
        // pading unknown top right pixels with value at(15, -1)
        if (use_top_righ_bottom_left) {
            if (src_origin_x != 0) {
                for (idx = 0; idx < bwidth; idx++) {
                    *(above_ref + bwidth + idx) = *(above_ref + bwidth - 1);
                }
            }
        }
    } else if (src_origin_x != 0) {
        count = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
        SVT_MEMSET(above_ref - 1, *(left_ref - count), count + 1);
    }

    return return_error;
}

SvtErrorType svt_aom_update_neighbor_samples_array_open_loop_mb_recon(
    uint8_t use_top_righ_bottom_left, uint8_t update_top_neighbor, uint8_t* above_ref, uint8_t* left_ref,
    uint8_t* recon_ptr, uint32_t stride, uint32_t src_origin_x, uint32_t src_origin_y, uint8_t bwidth, uint8_t bheight,
    uint32_t width, uint32_t height) {
    SvtErrorType return_error = SVT_ErrorNone;

    uint32_t idx;
    uint8_t* src_ptr;
    uint8_t* read_ptr;
    uint32_t count;
    uint32_t block_width_neigh  = use_top_righ_bottom_left ? bwidth << 1 : bwidth;
    uint32_t block_height_neigh = use_top_righ_bottom_left ? bheight << 1 : bheight;
    // Adjust the Source ptr to start at the origin of the block being updated
    src_ptr = recon_ptr + (src_origin_y * stride + src_origin_x);

    //Initialise the Luma Intra Reference Array to the mid range value 128 (for CUs at the picture boundaries)
    SVT_MEMSET(above_ref, 127, block_width_neigh + 1);
    SVT_MEMSET(left_ref, 129, block_height_neigh + 1);
    // Get the upper left sample
    if (src_origin_x != 0 && src_origin_y != 0) {
        read_ptr   = src_ptr - stride - 1;
        *above_ref = *read_ptr;
        *left_ref  = *read_ptr;
        left_ref++;
        above_ref++;
    } else {
        *above_ref = *left_ref = 128;
        left_ref++;
        above_ref++;
    }
    // Get the left-column
    count = block_width_neigh;
    if (src_origin_x != 0) {
        read_ptr = src_ptr - 1;
        if (src_origin_y == 0) {
            *(left_ref - 1) = *read_ptr;
        }
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        for (idx = 0; idx < count; ++idx) {
            *left_ref = *read_ptr;
            read_ptr += stride;
            left_ref++;
        }
        left_ref += (block_width_neigh - count);
        // pading unknown left bottom pixels with value at(-1, -15)
        if (use_top_righ_bottom_left) {
            for (idx = 0; idx < bheight; idx++) {
                *(left_ref - bheight + idx) = *(left_ref - bheight - 1);
            }
        }
    } else if (src_origin_y != 0) {
        count = ((src_origin_y + count) > height) ? count - ((src_origin_y + count) - height) : count;
        SVT_MEMSET(left_ref - 1, *(src_ptr - stride), count + 1);
        *(above_ref - 1) = *(src_ptr - stride);
    } else {
        left_ref += count;
    }

    // Get the top-row
    count = block_width_neigh;
    if (src_origin_y != 0) {
        if (update_top_neighbor) {
            read_ptr = src_ptr - stride;
            count    = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
            svt_memcpy(above_ref, read_ptr, count);
        }
        // pading unknown top right pixels with value at(15, -1)
        if (use_top_righ_bottom_left) {
            if (src_origin_x != 0) {
                for (idx = 0; idx < bwidth; idx++) {
                    *(above_ref + bwidth + idx) = *(above_ref + bwidth - 1);
                }
            }
        }
    } else if (src_origin_x != 0) {
        count = ((src_origin_x + count) > width) ? count - ((src_origin_x + count) - width) : count;
        SVT_MEMSET(above_ref - 1, *(left_ref - count), count + 1);
    }

    return return_error;
}

static void av2_cfl_stage_neighbor_chroma(ModeDecisionContext* ctx, MACROBLOCKD* xd, int32_t plane) {
    PictureBufferDesc* recon_pic = NULL;
    svt_aom_get_recon_pic(ctx->pcs, &recon_pic, ctx->hbd_md);
    const int            chroma_width   = (int)recon_pic->width >> 1; // 4:2:0 chroma frame dims: edge clamps only
    const int            chroma_height  = (int)recon_pic->height >> 1;
    const int            chroma_org_x   = (int)ctx->round_origin_x >> 1; // block chroma origin
    const int            chroma_org_y   = (int)ctx->round_origin_y >> 1;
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
                                     plane ? ctx->round_origin_x >> 1 : ctx->blk_org_x,
                                     plane ? ctx->round_origin_y >> 1 : ctx->blk_org_y,
                                     block_size_wide[plane_bsize],
                                     block_size_high[plane_bsize],
                                     xd->interintra_top_neigh[plane],
                                     xd->interintra_left_neigh[plane]);
    }
}

void svt2_build_av2_intra_prediction(ModeDecisionContext* ctx, AV2_COMMON* cm, MACROBLOCKD* xd,
                                     ModeDecisionCandidateBuffer* cand_bf) {
    const MB_MODE_INFO* const mbmi = xd->mi[0];
    xd->cfl.subsampling_x                 = cm->seq_params.subsampling_x;
    xd->cfl.subsampling_y                 = cm->seq_params.subsampling_y;
    xd->cfl.use_dc_pred_cache             = 0;
    xd->cfl.dc_pred_is_cached[CFL_PRED_U] = 0;
    xd->cfl.dc_pred_is_cached[CFL_PRED_V] = 0;
    uint16_t                  top_neigh_array[(64 * 2 + 1) * 2];
    uint16_t                  left_neigh_array[(64 * 2 + 1) * 2];
    const int                 is_16bit    = !!ctx->hbd_md;
    int32_t                   start_plane = (ctx->uv_intra_comp_only) ? 1 : 0;
    int32_t                   end_plane   = ctx->mds_do_chroma && xd->is_chroma_ref ? MAX_PLANES : 1;

    for (int32_t plane = start_plane; plane < end_plane; ++plane) {
        //TODO CHKN: when is the best time to do xd <- cand
        if (ctx->cfl_recon_staged && plane != AVM_PLANE_Y) {
            av2_cfl_stage_neighbor_chroma(ctx, xd, plane);
            xd->plane[plane].dst.buf = ctx->cfl_temp_chroma_recon +
                CFL_NBR_CHROMA_MARGIN * ctx->cfl_temp_chroma_stride + CFL_NBR_CHROMA_MARGIN;
            xd->plane[plane].dst.stride = (int)ctx->cfl_temp_chroma_stride;
        } else {
            xd->plane[plane].dst.buf    = cand_bf->pred_buf16[plane];
            xd->plane[plane].dst.stride = cand_bf->pred_stride16;
        }

        // MRLS neighbor staging: luma only, and only when a non-default reference line is
        // actually in use.
        ctx->mrl_recon_staged = (plane == AVM_PLANE_Y) && (mbmi->mrl_index != 0);
        if (ctx->mrl_recon_staged) {
            av2_mrl_stage_neighbor_luma(ctx);
            // Origin uses MRL_NBR_LUMA_ALIGN_MARGIN (not MRL_NBR_LUMA_MARGIN) so dst lands on a
            // 16-byte boundary -- required by aligned SIMD predictors (e.g. `mova`-based SSE2
            // V_PRED/H_PRED) that can write here directly when a non-default mrl_index still
            // resolves to angle 90/180. See MRL_NBR_LUMA_ALIGN_MARGIN's comment in md_process.h.
            xd->plane[plane].dst.buf = ctx->mrl_temp_luma_recon +
                (uint32_t)MRL_NBR_LUMA_ALIGN_MARGIN * ctx->mrl_temp_luma_stride + MRL_NBR_LUMA_ALIGN_MARGIN;
            xd->plane[plane].dst.stride = (int)ctx->mrl_temp_luma_stride;
        }

        // Use the chroma-reference-aware plane block size (get_mb_plane_block_size(), via
        // get_bsize_base()) for BOTH the tx size lookup and the prediction extent below - for a
        // merged/offset_started chroma-owning block (e.g. a narrow 4xN/Nx4 block from a 3-way
        // partition), the real chroma area is the full chroma-reference group
        // (chroma_ref_info.bsize_base), not this leaf's own size. For luma this is equivalent to
        // this block's own size (no merging happens for luma).
        const struct macroblockd_plane* const pd          = &xd->plane[plane];
        const int                             ss_x        = pd->subsampling_x;
        const int                             ss_y        = pd->subsampling_y;
        const BLOCK_SIZE                      plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, ss_x, ss_y);
        TX_SIZE                               tx_size;
        if (plane == AVM_PLANE_Y) {
            const TX_SIZE max_tx_size = max_txsize_rect_lookup[plane_bsize];
            tx_size                   = max_tx_size; //CHKN TODO: TXS is off now
        } else {
            tx_size = av2_get_tx_size(plane, xd);
        }

        const int bwidth    = block_size_wide[plane_bsize];
        const int bheight   = block_size_high[plane_bsize];
        const int blk_org_x = plane ? ctx->round_origin_x >> 1 : ctx->blk_org_x;
        const int blk_org_y = plane ? ctx->round_origin_y >> 1 : ctx->blk_org_y;

        svt_av2_copy_recon_neighbors(
            ctx, plane, blk_org_x, blk_org_y, bwidth, bheight, top_neigh_array, left_neigh_array);

        /* Ensure predictor dispatch tables are initialised (lazy, idempotent). */
        av2_init_intra_predictors();

        int blk_col = 0; //0 for no TU splitting
        int blk_row = 0; //0 for no TU splitting

        av2_predict_intra_block_facade(cm, xd, plane, blk_col, blk_row, tx_size, top_neigh_array, left_neigh_array);

        // We are updating these fields, as they may be updated by intra pred in wide_angle_mapping
        const int wtxb                                         = get_tx_partition_idx(xd->mi[0], plane);
        cand_bf->cand->mbmi.is_wide_angle[plane > 0][wtxb]     = xd->mi[0]->is_wide_angle[plane > 0][wtxb];
        cand_bf->cand->mbmi.mapped_intra_mode[plane > 0][wtxb] = xd->mi[0]->mapped_intra_mode[plane > 0][wtxb];

        if (ctx->cfl_recon_staged && plane != AVM_PLANE_Y) {
            for (int r = 0; r < tx_size_high[tx_size]; ++r) {
                svt_memcpy(&cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                           &xd->plane[plane].dst.buf[r * xd->plane[plane].dst.stride],
                           (size_t)tx_size_wide[tx_size] * sizeof(uint16_t));
            }
        }

        if (ctx->mrl_recon_staged) {
            for (int r = 0; r < tx_size_high[tx_size]; ++r) {
                svt_memcpy(&cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                           &xd->plane[plane].dst.buf[r * xd->plane[plane].dst.stride],
                           (size_t)tx_size_wide[tx_size] * sizeof(uint16_t));
            }
            // Un-stage the windows; re-aim pd->dst at the per-candidate buffers.
            xd->plane[AVM_PLANE_Y].dst.buf    = cand_bf->pred_buf16[AVM_PLANE_Y];
            xd->plane[AVM_PLANE_Y].dst.stride = cand_bf->pred_stride16;
            ctx->mrl_recon_staged             = false;
        }

        //copy result from pred_buf16 to pred_buf
        const int     dst_offset_x = 0;
        const int     dst_offset_y = 0;
        const int32_t dst_stride   = cand_bf->pred->stride[plane];
        const int     copy_w       = tx_size_wide[tx_size];
        const int     copy_h       = tx_size_high[tx_size];
        uint8_t*      dst = cand_bf->pred->buffer[plane] + ((dst_offset_x + (dst_offset_y)*dst_stride) << is_16bit);
        if (is_16bit) {
            uint16_t* dst16 = (uint16_t*)dst;
            for (int r = 0; r < copy_h; ++r) {
                svt_memcpy(&dst16[r * dst_stride],
                           &cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16],
                           (size_t)copy_w * sizeof(uint16_t));
            }
        } else {
            for (int r = 0; r < copy_h; ++r) {
                for (int c = 0; c < copy_w; ++c) {
                    dst[r * dst_stride + c] = (uint8_t)cand_bf->pred_buf16[plane][r * cand_bf->pred_stride16 + c];
                }
            }
        }
    }
}
