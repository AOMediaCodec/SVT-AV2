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
#include <string.h>

#include "coding_loop.h"
#include "utility.h"
#include "enc_rest.h"
#include "rd_cost.h"
#include "deblocking_filter.h"
#include "pic_operators.h"
#include "segmentation.h"
#include "enc_dec_process.h"
#include "svt_av2_error_codes.h"
#include "transforms.h"
#include "inv_transforms.h"
#include "md_config_process.h"
#include "enc_intra_prediction.h"
#include "aom_dsp_rtcd.h"
#include "full_loop.h"
#include "pack_unpack_c.h"
#include "enc_inter_prediction.h"
#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/encoder/cdf_update.h"
#include "avm_compat/av2/encoder/encodetxb.h"
#include "entropy_coding.h"
#include "adaptive_mv_pred.h"

static SvtErrorType ec_rtime_alloc_color_index_map(EcBlkStruct* md_blk_arr_nsq, int num_pix) {
    SVT_MALLOC_ARRAY(md_blk_arr_nsq->color_index_map, num_pix);
    SVT_MALLOC_ARRAY(md_blk_arr_nsq->palette_tok, num_pix);

    return SVT_ErrorNone;
}

/*******************************************
* Residual Kernel 8-16bit
    Computes the residual data
*******************************************/
void svt_aom_residual_kernel(uint8_t* input, uint32_t input_offset, uint32_t input_stride, uint8_t* pred,
                             uint32_t pred_offset, uint32_t pred_stride, int16_t* residual, uint32_t residual_offset,
                             uint32_t residual_stride, bool hbd, uint32_t area_width, uint32_t area_height) {
    if (hbd) {
        svt_residual_kernel16bit(((uint16_t*)input) + input_offset,
                                 input_stride,
                                 ((uint16_t*)pred) + pred_offset,
                                 pred_stride,
                                 residual + residual_offset,
                                 residual_stride,
                                 area_width,
                                 area_height);
    } else {
        svt_residual_kernel8bit(&(input[input_offset]),
                                input_stride,
                                &(pred[pred_offset]),
                                pred_stride,
                                residual + residual_offset,
                                residual_stride,
                                area_width,
                                area_height);
    }
}

/*******************************************************************************
 * Updates all the syntax stats/CDF for the current block
 ******************************************************************************/
static void svt_aom_update_stats(PictureControlSet* pcs, EncDecContext* ctx, int mi_row, int mi_col) {
    AV2_COMMON* const                 cm        = pcs->ppcs->av2_cm;
    const CommonModeInfoParams* const mi_params = &cm->mi_params;
    MACROBLOCK* const                 x         = ctx->md_ctx->av2x;
    MACROBLOCKD* const                xd        = &x->e_mbd;
    BlkStruct* const                  blk_ptr   = ctx->blk_ptr;

    if (mi_row >= mi_params->mi_rows || mi_col >= mi_params->mi_cols) {
        return;
    }

    // Point xd at the current block and rebuild its spatial neighbour state. The encode pass
    // shares a single xd with MD, and svt_aom_update_mi_map() only runs during the partition
    // search, so on entry xd still describes the last block MD tried. This mirrors the preamble
    // of the EC pass (write_modes_b in entropy_coding.c); update_stats() reads xd->neighbors[],
    // xd->is_chroma_ref, xd->mi_row/mi_col and x->mbmi_ext_frame, none of which are otherwise
    // valid here. Note x->mbmi_ext_frame is only ever assigned in the EC pass, so it is NULL on
    // the MACROBLOCK owned by MD; point it at the block's own copy (update_stats only reads it).
    xd->mi            = mi_params->mi_grid_base + get_mi_grid_idx(mi_params, mi_row, mi_col);
    xd->mi_stride     = mi_params->mi_stride;
    x->mbmi_ext_frame = &blk_ptr->mbmi_ext_frame;

    MB_MODE_INFO* const mbmi  = xd->mi[0];
    const BLOCK_SIZE    bsize = mbmi->sb_type[xd->tree_type == CHROMA_PART];

    // Give the vendored AVM helpers (av2_get_ref_mv() and friends) the finalized stack back; the one
    // left in xd by MD describes the last candidate it tried.
    svt_aom_restore_ref_mv_stack(xd, &blk_ptr->mbmi_ext_frame, mbmi);

    set_mi_row_col(cm,
                   xd,
                   &xd->tile,
                   mi_row,
                   mi_size_high[bsize],
                   mi_col,
                   mi_size_wide[bsize],
                   mi_params->mi_rows,
                   mi_params->mi_cols,
                   &mbmi->chroma_ref_info);

    update_stats(cm, x);

    av2_update_txfm_stats(cm, x, pcs->cdf_ctrl.update_se /*allow_update_cdf*/);
}

void svt_aom_store16bit_input_src(PictureBufferDesc* input_sample16bit_buffer, PictureControlSet* pcs, uint32_t sb_x,
                                  uint32_t sb_y, uint32_t sb_w, uint32_t sb_h) {
    uint32_t  row_it;
    uint16_t* from_ptr;
    uint16_t* to_ptr;

    from_ptr = (uint16_t*)input_sample16bit_buffer->y_buffer;
    to_ptr   = (uint16_t*)pcs->input_frame16bit->y_buffer + sb_x + (sb_y * pcs->input_frame16bit->y_stride);

    for (row_it = 0; row_it < sb_h; row_it++) {
        svt_memcpy(to_ptr + row_it * pcs->input_frame16bit->y_stride,
                   from_ptr + row_it * input_sample16bit_buffer->y_stride,
                   sb_w * 2);
    }

    sb_x = sb_x / 2;
    sb_y = sb_y / 2;
    sb_w = sb_w / 2;
    sb_h = sb_h / 2;

    from_ptr = (uint16_t*)input_sample16bit_buffer->u_buffer;
    to_ptr   = (uint16_t*)pcs->input_frame16bit->u_buffer + sb_x + (sb_y * pcs->input_frame16bit->u_stride);

    for (row_it = 0; row_it < sb_h; row_it++) {
        svt_memcpy(to_ptr + row_it * pcs->input_frame16bit->u_stride,
                   from_ptr + row_it * input_sample16bit_buffer->u_stride,
                   sb_w * 2);
    }

    from_ptr = (uint16_t*)input_sample16bit_buffer->v_buffer;
    to_ptr   = (uint16_t*)pcs->input_frame16bit->v_buffer + sb_x + (sb_y * pcs->input_frame16bit->v_stride);

    for (row_it = 0; row_it < sb_h; row_it++) {
        svt_memcpy(to_ptr + row_it * pcs->input_frame16bit->v_stride,
                   from_ptr + row_it * input_sample16bit_buffer->v_stride,
                   sb_w * 2);
    }
}

void svt_aom_update_mi_map_enc_dec(BlkStruct* blk_ptr, ModeDecisionContext* ctx, PictureControlSet* pcs);

// Copy recon to EncDec buffers if EncDec was bypassed. If pred depth only was used and NSQ is OFF data
// was copied directly to EncDec buffers in MD.
static void copy_recon(PictureControlSet* pcs, ModeDecisionContext* ctx, BlkStruct* blk_ptr) {
    const bool         is_16bit = ctx->ed_ctx->is_16bit;
    PictureBufferDesc* recon_buffer;
    svt_aom_get_recon_pic(pcs, &recon_buffer, is_16bit);
    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT) {
        uint32_t  recon_luma_offset = (ctx->blk_org_y * recon_buffer->y_stride) + ctx->blk_org_x;
        uint16_t* ep_recon          = ((uint16_t*)(recon_buffer->y_buffer)) + recon_luma_offset;
        uint16_t* md_recon          = (uint16_t*)(blk_ptr->recon_tmp->y_buffer);

        for (uint32_t i = 0; i < ctx->blk_geom->bheight; i++) {
            svt_memcpy(ep_recon + i * recon_buffer->y_stride,
                       md_recon + i * blk_ptr->recon_tmp->y_stride,
                       ctx->blk_geom->bwidth * sizeof(uint16_t));
        }

        if (ctx->has_uv) {
            const CHROMA_REF_INFO* cri            = &blk_ptr->mbmi.chroma_ref_info;
            uint32_t               round_origin_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
            uint32_t               round_origin_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
            const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(cri->bsize_base, 1, 1);
            const int              uv_w           = block_size_wide[plane_bsize_uv];
            const int              uv_h           = block_size_high[plane_bsize_uv];

            // Cr
            uint32_t  recon_cr_offset = ((round_origin_y >> 1) * recon_buffer->v_stride) + (round_origin_x >> 1);
            uint16_t* ep_recon_cr     = ((uint16_t*)(recon_buffer->v_buffer)) + recon_cr_offset;
            uint16_t* md_recon_cr     = (uint16_t*)(blk_ptr->recon_tmp->v_buffer);

            for (int i = 0; i < uv_h; i++) {
                svt_memcpy(ep_recon_cr + i * recon_buffer->v_stride,
                           md_recon_cr + i * blk_ptr->recon_tmp->v_stride,
                           uv_w * sizeof(uint16_t));
            }

            // Cb
            uint32_t  recon_cb_offset = ((round_origin_y >> 1) * recon_buffer->u_stride) + (round_origin_x >> 1);
            uint16_t* ep_recon_cb     = ((uint16_t*)(recon_buffer->u_buffer)) + recon_cb_offset;
            uint16_t* md_recon_cb     = (uint16_t*)(blk_ptr->recon_tmp->u_buffer);

            for (int i = 0; i < uv_h; i++) {
                svt_memcpy(ep_recon_cb + i * recon_buffer->u_stride,
                           md_recon_cb + i * blk_ptr->recon_tmp->u_stride,
                           uv_w * sizeof(uint16_t));
            }
        }
    } else {
        uint32_t recon_luma_offset = (ctx->blk_org_y * recon_buffer->y_stride) + ctx->blk_org_x;
        uint8_t* ep_recon          = recon_buffer->y_buffer + recon_luma_offset;
        uint8_t* md_recon          = blk_ptr->recon_tmp->y_buffer;

        for (uint32_t i = 0; i < ctx->blk_geom->bheight; i++) {
            svt_memcpy(ep_recon + i * recon_buffer->y_stride,
                       md_recon + i * blk_ptr->recon_tmp->y_stride,
                       ctx->blk_geom->bwidth * sizeof(uint8_t));
        }

        if (ctx->has_uv) {
            const CHROMA_REF_INFO* cri            = &blk_ptr->mbmi.chroma_ref_info;
            uint32_t               round_origin_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
            uint32_t               round_origin_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
            const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(cri->bsize_base, 1, 1);
            const int              uv_w           = block_size_wide[plane_bsize_uv];
            const int              uv_h           = block_size_high[plane_bsize_uv];

            // Cr
            uint32_t recon_cr_offset = ((round_origin_y >> 1) * recon_buffer->v_stride) + (round_origin_x >> 1);
            uint8_t* ep_recon_cr     = recon_buffer->v_buffer + recon_cr_offset;
            uint8_t* md_recon_cr     = blk_ptr->recon_tmp->v_buffer;

            for (int i = 0; i < uv_h; i++) {
                svt_memcpy(ep_recon_cr + i * recon_buffer->v_stride,
                           md_recon_cr + i * blk_ptr->recon_tmp->v_stride,
                           uv_w * sizeof(uint8_t));
            }

            // Cb
            uint32_t recon_cb_offset = ((round_origin_y >> 1) * recon_buffer->u_stride) + (round_origin_x >> 1);
            uint8_t* ep_recon_cb     = recon_buffer->u_buffer + recon_cb_offset;
            uint8_t* md_recon_cb     = blk_ptr->recon_tmp->u_buffer;

            for (int i = 0; i < uv_h; i++) {
                svt_memcpy(ep_recon_cb + i * recon_buffer->u_stride,
                           md_recon_cb + i * blk_ptr->recon_tmp->u_stride,
                           uv_w * sizeof(uint8_t));
            }
        }
    }
}

// Copy quantized coeffs to EncDec buffers if EncDec was bypassed. If pred depth only was used and NSQ is OFF data
// was copied directly to EncDec buffers in MD.
static void copy_qcoeffs(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr, uint32_t blk_coded_area,
                         uint32_t blk_coded_area_uv) {
    const BlockGeom*   blk_geom        = ctx->blk_geom;
    PictureBufferDesc* coeff_buffer_sb = pcs->ppcs->enc_dec_ptr->quantized_coeff[ctx->sb_index];
    const uint8_t      txb_itr         = ctx->txb_itr;
    const uint8_t      uv_pass         = txb_itr == 0;

    int32_t* ep_coeff = ((int32_t*)coeff_buffer_sb->y_buffer) + ctx->coded_area_sb;
    int32_t* md_coeff = ((int32_t*)blk_ptr->coeff_tmp->y_buffer) + blk_coded_area;

    if ((blk_ptr->y_has_coeff & (1 << txb_itr))) {
        const TxSize tx_size   = blk_size_to_tx_size[blk_geom->bsize];
        const int    tx_width  = SV1_tx_size_wide[tx_size];
        const int    tx_height = SV1_tx_size_high[tx_size];
        svt_memcpy(ep_coeff, md_coeff, sizeof(int32_t) * tx_height * tx_width);
    }

    if (ctx->md_ctx->has_uv && uv_pass) {
        const BlockSize bsize_base_av1 = av2_to_av1_bsize[blk_ptr->mbmi.chroma_ref_info.bsize_base];
        const TxSize    tx_size_uv     = svt_av2_get_max_uv_txsize(bsize_base_av1, 1, 1);
        const int       tx_width_uv    = SV1_tx_size_wide[tx_size_uv];
        const int       tx_height_uv   = SV1_tx_size_high[tx_size_uv];
        int32_t*        ep_coeff_cb    = ((int32_t*)coeff_buffer_sb->u_buffer) + ctx->coded_area_sb_uv;
        int32_t*        md_coeff_cb    = ((int32_t*)blk_ptr->coeff_tmp->u_buffer) + blk_coded_area_uv;

        if ((blk_ptr->u_has_coeff & (1 << txb_itr))) {
            svt_memcpy(ep_coeff_cb, md_coeff_cb, sizeof(int32_t) * tx_height_uv * tx_width_uv);
        }

        int32_t* ep_coeff_cr = ((int32_t*)coeff_buffer_sb->v_buffer) + ctx->coded_area_sb_uv;
        int32_t* md_coeff_cr = ((int32_t*)blk_ptr->coeff_tmp->v_buffer) + blk_coded_area_uv;

        if ((blk_ptr->v_has_coeff & (1 << txb_itr))) {
            svt_memcpy(ep_coeff_cr, md_coeff_cr, sizeof(int32_t) * tx_height_uv * tx_width_uv);
        }
    }
}

#if USE_REAL_COEFFS
// Copy coeffs from SVT-style buffer (pcs->ppcs->enc_dec_ptr->quantized_coeff) to
// AV2-style buffer (pcs->coeff_buffer_base)
static void copy_coeff_eob_to_cb_buffer(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr,
                                        const PC_TREE* pc_tree) {
    const BlockGeom*   blk_geom        = ctx->blk_geom;
    PictureBufferDesc* coeff_buffer_sb = pcs->ppcs->enc_dec_ptr->quantized_coeff[ctx->sb_index];
    CB_COEFF_BUFFER*   cb              = &pcs->coeff_buffer_base[ctx->sb_index];
    const uint8_t      txb_itr         = ctx->txb_itr;
    const uint8_t      uv_pass         = txb_itr == 0;

    // Avoid duplicating tcoeff/eobs already written by update_coeff_cdf()'s AVM stats path
    // (update_coef). The chroma offset below still advances unconditionally, as this
    // function is its only updater.
    if (!pcs->cdf_ctrl.update_coef) {
        const TxSize tx_size   = blk_size_to_tx_size[blk_geom->bsize];
        const int    tx_width  = SV1_tx_size_wide[tx_size];
        const int    tx_height = SV1_tx_size_high[tx_size];
        const int    luma_off  = (int)ctx->coded_area_sb;
        const int    txb_off   = luma_off / (TX_SIZE_W_MIN * TX_SIZE_H_MIN);

        svt_memcpy(cb->tcoeff[0] + luma_off,
                   (const int32_t*)coeff_buffer_sb->y_buffer + luma_off,
                   (size_t)tx_width * tx_height * sizeof(int32_t));
        // blocks[] holds block-relative 4x4 indices covering every TU of the block, so the
        // scatter must be done once, from the block base offset. ctx->coded_area_sb advances
        // per TU; redoing it at txb_itr > 0 shifts all eobs by one TU and clobbers the next
        // TU's eob (e.g. BLOCK_64X128 / 128X128), corrupting the bitstream.
        if (txb_itr == 0) {
            MACROBLOCKD*      xd     = &ctx->md_ctx->av2x->e_mbd;
            const AV2_COMMON* cm     = pcs->ppcs->av2_cm;
            const BLOCK_SIZE  bsize  = blk_ptr->mbmi.sb_type[xd->tree_type == CHROMA_PART];
            const int         mi_row = (int)(ctx->blk_org_y >> 2);
            const int         mi_col = (int)(ctx->blk_org_x >> 2);
            const int         bh     = mi_size_high[bsize];
            const int         bw     = mi_size_wide[bsize];
            xd->mi_row               = mi_row;
            xd->mi_col               = mi_col;
            xd->mb_to_top_edge       = -GET_MV_SUBPEL(mi_row * MI_SIZE);
            xd->mb_to_bottom_edge    = GET_MV_SUBPEL((cm->mi_params.mi_rows - bh - mi_row) * MI_SIZE);
            xd->mb_to_left_edge      = -GET_MV_SUBPEL(mi_col * MI_SIZE);
            xd->mb_to_right_edge     = GET_MV_SUBPEL((cm->mi_params.mi_cols - bw - mi_col) * MI_SIZE);

            //blocks[i] is the accumulated 4×4-unit count in TX traversal order
            int       blocks[MAX_TXBS_PER_BLOCK];
            const int n_txbs = svt_av2_get_txb_block_indices(
                xd, &blk_ptr->mbmi, AVM_PLANE_Y, blocks, MAX_TXBS_PER_BLOCK);
            assert(n_txbs > 0);
            for (int i = 0; i < n_txbs; ++i) {
                cb->eobs[0][txb_off + blocks[i]] = blk_ptr->eob_per_tx[0][i];
            }
        }

        if (ctx->md_ctx->has_uv && uv_pass) {
            // Use the chroma-merged bsize_base here (not blk_geom->bsize, this block's own possibly
            // narrow size) - matches av2_get_tx_size()'s chroma-ref-aware derivation used by entropy
            // coding/the decoder to determine how many UV coefficients actually exist for this TXB.
            // Using blk_geom->bsize under-copies (and mis-sizes) the UV coefficient area for a
            // chroma-owning narrow (4xN/Nx4) block produced by a 3-way (or any) partition.
            const BlockSize bsize_base_av1 = av2_to_av1_bsize[pc_tree->chroma_ref_info.bsize_base];
            const TxSize    tx_size_uv     = svt_av2_get_max_uv_txsize(bsize_base_av1, 1, 1);
            const int       tx_width_uv    = SV1_tx_size_wide[tx_size_uv];
            const int       tx_height_uv   = SV1_tx_size_high[tx_size_uv];
            const int       chroma_src_off = (int)ctx->coded_area_sb_uv;
            const int       cb_offset_uv   = (int)ctx->coded_area_sb_cb_offset_uv;
            const int       txb_off_uv     = cb_offset_uv / (TX_SIZE_W_MIN * TX_SIZE_H_MIN);

            svt_memcpy(cb->tcoeff[1] + cb_offset_uv,
                       (const int32_t*)coeff_buffer_sb->u_buffer + chroma_src_off,
                       (size_t)tx_width_uv * tx_height_uv * sizeof(int32_t));
            svt_memcpy(cb->tcoeff[2] + cb_offset_uv,
                       (const int32_t*)coeff_buffer_sb->v_buffer + chroma_src_off,
                       (size_t)tx_width_uv * tx_height_uv * sizeof(int32_t));

            cb->eobs[1][txb_off_uv] = blk_ptr->eob.u[txb_itr];
            cb->eobs[2][txb_off_uv] = blk_ptr->eob.v[txb_itr];
        }
    }

    if (ctx->md_ctx->has_uv && uv_pass) {
        const BLOCK_SIZE bsize_base = pc_tree->chroma_ref_info.bsize_base;
        ctx->coded_area_sb_cb_offset_uv += (uint16_t)(block_size_wide[bsize_base] * block_size_high[bsize_base]);
    }
}
#endif // USE_REAL_COEFFS

// update_coeff_cdf() uses md_ctx->av2x, the SB-wide MACROBLOCK/MACROBLOCKD instance,
// as scratch when calling AVM's av2_update_and_record_txb_context(). Unlike AVM, SVT
// reuses xd/x for other MD work, so their state must be restored exactly after the call.
typedef struct Av2xMdCtx {
    MB_MODE_INFO**          mi;
    int                     mi_stride;
    TX_TYPE*                tx_type_map;
    int                     tx_type_map_stride;
    CctxType*               cctx_type_map;
    int                     cctx_type_map_stride;
    FRAME_CONTEXT*          tile_ctx;
    CB_COEFF_BUFFER*        cb_coef_buff;
    MB_MODE_INFO_EXT_FRAME* mbmi_ext_frame;
    int                     mb_to_top_edge;
    int                     mb_to_bottom_edge;
    int                     mb_to_left_edge;
    int                     mb_to_right_edge;
    int                     mi_row;
    int                     mi_col;
    int                     is_chroma_ref;
    ENTROPY_CONTEXT*        above_ctx[MAX_MB_PLANE];
    ENTROPY_CONTEXT*        left_ctx[MAX_MB_PLANE];
    PLANE_TYPE              plane_type[MAX_MB_PLANE];
    tran_low_t*             qcoeff[MAX_MB_PLANE];
    uint16_t*               eobs[MAX_MB_PLANE];
    uint16_t*               bobs[MAX_MB_PLANE];
} Av2xMdCtx;

static void save_av2x_txb_ctx(MACROBLOCK* x, Av2xMdCtx* md_state) {
    MACROBLOCKD* xd                = &x->e_mbd;
    md_state->mi                   = xd->mi;
    md_state->mi_stride            = xd->mi_stride;
    md_state->tx_type_map          = xd->tx_type_map;
    md_state->tx_type_map_stride   = xd->tx_type_map_stride;
    md_state->cctx_type_map        = xd->cctx_type_map;
    md_state->cctx_type_map_stride = xd->cctx_type_map_stride;
    md_state->tile_ctx             = xd->tile_ctx;
    md_state->cb_coef_buff         = x->cb_coef_buff;
    md_state->mbmi_ext_frame       = x->mbmi_ext_frame;
    md_state->mb_to_top_edge       = xd->mb_to_top_edge;
    md_state->mb_to_bottom_edge    = xd->mb_to_bottom_edge;
    md_state->mb_to_left_edge      = xd->mb_to_left_edge;
    md_state->mb_to_right_edge     = xd->mb_to_right_edge;
    md_state->mi_row               = xd->mi_row;
    md_state->mi_col               = xd->mi_col;
    md_state->is_chroma_ref        = xd->is_chroma_ref;
    for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
        md_state->above_ctx[plane]  = xd->plane[plane].above_entropy_context;
        md_state->left_ctx[plane]   = xd->plane[plane].left_entropy_context;
        md_state->plane_type[plane] = xd->plane[plane].plane_type;
        md_state->qcoeff[plane]     = x->plane[plane].qcoeff;
        md_state->eobs[plane]       = x->plane[plane].eobs;
        md_state->bobs[plane]       = x->plane[plane].bobs;
    }
}

static void restore_av2x_txb_ctx(MACROBLOCK* x, const Av2xMdCtx* md_state) {
    MACROBLOCKD* xd          = &x->e_mbd;
    xd->mi                   = md_state->mi;
    xd->mi_stride            = md_state->mi_stride;
    xd->tx_type_map          = md_state->tx_type_map;
    xd->tx_type_map_stride   = md_state->tx_type_map_stride;
    xd->cctx_type_map        = md_state->cctx_type_map;
    xd->cctx_type_map_stride = md_state->cctx_type_map_stride;
    xd->tile_ctx             = md_state->tile_ctx;
    x->cb_coef_buff          = md_state->cb_coef_buff;
    x->mbmi_ext_frame        = md_state->mbmi_ext_frame;
    xd->mb_to_top_edge       = md_state->mb_to_top_edge;
    xd->mb_to_bottom_edge    = md_state->mb_to_bottom_edge;
    xd->mb_to_left_edge      = md_state->mb_to_left_edge;
    xd->mb_to_right_edge     = md_state->mb_to_right_edge;
    xd->mi_row               = md_state->mi_row;
    xd->mi_col               = md_state->mi_col;
    xd->is_chroma_ref        = md_state->is_chroma_ref;
    for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
        xd->plane[plane].above_entropy_context = md_state->above_ctx[plane];
        xd->plane[plane].left_entropy_context  = md_state->left_ctx[plane];
        xd->plane[plane].plane_type            = md_state->plane_type[plane];
        x->plane[plane].qcoeff                 = md_state->qcoeff[plane];
        x->plane[plane].eobs                   = md_state->eobs[plane];
        x->plane[plane].bobs                   = md_state->bobs[plane];
    }
}

// Perform MD CDF update  for coeff-related CDFs and record this block's coefficients,
// eobs and bobs into the superblock coefficient buffer that entropy coding reads.
// Runs once per coding block, over the whole block: the luma plane is walked transform block by
// transform block in entropy coder order, so a TX partition is covered sub-TX by sub-TX the way
// avm's tokenize_vartx() covers it. Must therefore be called after every transform unit of the
// block has been written to coeff_buffer_sb, with the block's base offsets into the superblock
// coefficient buffers (ctx->coded_area_sb* have advanced past the block by then).
static void update_coeff_cdf(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr, uint32_t coeff_org,
                             uint32_t coeff_org_uv, uint16_t cb_offset_uv) {
    ModeDecisionContext* md_ctx          = ctx->md_ctx;
    PictureBufferDesc*   coeff_buffer_sb = pcs->ppcs->enc_dec_ptr->quantized_coeff[ctx->sb_index];
    const uint16_t       tile_idx        = ctx->tile_index;
    const BlockSize      bsize_base_av1  = av2_to_av1_bsize[blk_ptr->mbmi.chroma_ref_info.bsize_base];
    const TxSize         tx_size_uv      = svt_av2_get_max_uv_txsize(bsize_base_av1, 1, 1);
    const uint32_t       chroma_org_x    = blk_ptr->mbmi.chroma_ref_info.mi_col_chroma_base << MI_SIZE_LOG2;
    const uint32_t       chroma_org_y    = blk_ptr->mbmi.chroma_ref_info.mi_row_chroma_base << MI_SIZE_LOG2;

    {
        AV2_COMMON* const  cm = pcs->ppcs->av2_cm;
        MACROBLOCK* const  x  = md_ctx->av2x;
        MACROBLOCKD* const xd = &x->e_mbd;

        // xd/x are shared with MD and rate estimation, so save the TXB context before
        // overwriting it and restore it before returning.
        Av2xMdCtx saved_txb_ctx;
        save_av2x_txb_ctx(x, &saved_txb_ctx);

        // The mi grid is only refreshed by svt_aom_update_mi_map_enc_dec() after the transform-block
        // loop, so at this point cm->mi_params.mi_grid_base still describes the last block MD tried.
        // Point xd->mi at this block's own mode info instead; the record function only ever reads
        // xd->mi[0], never its neighbours.
        MB_MODE_INFO* mi_scratch[1] = {&blk_ptr->mbmi};

        const int mi_row   = ctx->blk_org_y >> MI_SIZE_LOG2;
        const int mi_col   = ctx->blk_org_x >> MI_SIZE_LOG2;
        const int grid_idx = get_mi_grid_idx(&cm->mi_params, mi_row, mi_col);

        xd->mi                   = mi_scratch;
        xd->mi_stride            = cm->mi_params.mi_stride;
        xd->cctx_type_map        = cm->mi_params.cctx_type_map + grid_idx;
        xd->cctx_type_map_stride = cm->mi_params.mi_stride;
        xd->tile_ctx             = &pcs->ec_ctx_array[ctx->sb_index];
        x->cb_coef_buff          = &pcs->coeff_buffer_base[ctx->sb_index];
        x->mbmi_ext_frame        = &blk_ptr->mbmi_ext_frame;

        MB_MODE_INFO* const mbmi  = xd->mi[0];
        const BLOCK_SIZE    bsize = mbmi->sb_type[xd->tree_type == CHROMA_PART];

        // av2_set_entropy_contexts()/max_block_wide() derive the in-picture extent of this block
        // from xd->mb_to_right_edge / mb_to_bottom_edge, which on entry still describe the last
        // block MD tried. Recompute them for this block, as set_mi_row_col() does. The rest of
        // set_mi_row_col() is skipped on purpose: it walks xd->mi[-1] / xd->mi[-mi_stride] to
        // rebuild the neighbour pointers, and the one-element scratch above has no neighbours.
        xd->mb_to_top_edge    = -GET_MV_SUBPEL(mi_row * MI_SIZE);
        xd->mb_to_bottom_edge = GET_MV_SUBPEL((cm->mi_params.mi_rows - mi_size_high[bsize] - mi_row) * MI_SIZE);
        xd->mb_to_left_edge   = -GET_MV_SUBPEL(mi_col * MI_SIZE);
        xd->mb_to_right_edge  = GET_MV_SUBPEL((cm->mi_params.mi_cols - mi_size_wide[bsize] - mi_col) * MI_SIZE);
        xd->mi_row            = mi_row;
        xd->mi_col            = mi_col;
        xd->is_chroma_ref     = mbmi->chroma_ref_info.is_chroma_ref;

        // Copy SVT's encode-pass DC-sign/level neighbour state into per-plane scratch arrays based
        // at this block's origin, then point pd->above/left_entropy_context at them. A straight
        // pointer into the NeighborArrayUnit (as done in the MD pass in tx_loop.c) is
        // not usable here because SVT leaves out-of-picture entries at INVALID_NEIGHBOR_DATA,
        // which the vendored get_txb_ctx() - unlike svt_aom_get_txb_ctx() - does not guard against.
        // AVM's counterpart assumes zeroed context outside the frame, so sanitise on copy.
        // The transform blocks walked below then hand their cul_level on to each other through
        // these arrays, as they do in AVM.
        ENTROPY_CONTEXT ta[MAX_MB_PLANE][MAX_MIB_SIZE];
        ENTROPY_CONTEXT tl[MAX_MB_PLANE][MAX_MIB_SIZE];
        for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
            NeighborArrayUnit*        na = (plane == 0) ? pcs->ep_luma_dc_sign_level_coeff_na_update[tile_idx]
                : (plane == 1)                          ? pcs->ep_cb_dc_sign_level_coeff_na_update[tile_idx]
                                                        : pcs->ep_cr_dc_sign_level_coeff_na_update[tile_idx];
            struct macroblockd_plane* pd = &xd->plane[plane];
            pd->plane_type               = plane > 0 ? PLANE_TYPE_UV : PLANE_TYPE_Y;
            const uint32_t org_x         = (plane == 0) ? (uint32_t)ctx->blk_org_x : (chroma_org_x >> 1);
            const uint32_t org_y         = (plane == 0) ? (uint32_t)ctx->blk_org_y : (chroma_org_y >> 1);
            const uint8_t* top           = svt_aom_na_top_ptr_pu(na, org_x);
            const uint8_t* left          = svt_aom_na_left_ptr_pu(na, org_y);
            memset(ta[plane], 0, sizeof(ta[plane]));
            memset(tl[plane], 0, sizeof(tl[plane]));
            // One entry per 4x4 unit of the plane block, which is what the transform blocks of the
            // plane span and hence the range get_txb_ctx() is indexed over.
            const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, plane ? 1 : 0, plane ? 1 : 0);
            const int        w           = MIN(mi_size_wide[plane_bsize], MAX_MIB_SIZE);
            const int        h           = MIN(mi_size_high[plane_bsize], MAX_MIB_SIZE);
            // Clamp to the in-picture extent for this plane. A TXB near the right/bottom edge of a
            // frame whose dimensions aren't a multiple of the block size can extend past mi_cols /
            // mi_rows; entries beyond that must read as "no neighbour" (0), matching what
            // av2_set_entropy_contexts() enforces on the encode side via mb_to_right/bottom_edge.
            const int plane_w_px = (int)(cm->mi_params.mi_cols << MI_SIZE_LOG2) >> pd->subsampling_x;
            const int plane_h_px = (int)(cm->mi_params.mi_rows << MI_SIZE_LOG2) >> pd->subsampling_y;
            const int valid_w    = MAX(0, (plane_w_px - (int)org_x) >> MI_SIZE_LOG2);
            const int valid_h    = MAX(0, (plane_h_px - (int)org_y) >> MI_SIZE_LOG2);
            for (int k = 0; k < w; ++k) {
                ta[plane][k] = (k >= valid_w || top[k] == INVALID_NEIGHBOR_DATA) ? 0 : (ENTROPY_CONTEXT)top[k];
            }
            for (int k = 0; k < h; ++k) {
                tl[plane][k] = (k >= valid_h || left[k] == INVALID_NEIGHBOR_DATA) ? 0 : (ENTROPY_CONTEXT)left[k];
            }
            pd->above_entropy_context = ta[plane];
            pd->left_entropy_context  = tl[plane];
        }

        // AVM reads the tx type of each transform block through xd->tx_type_map. Hand it a copy of
        // this block's map in the search scratch rather than the frame map, so that the eob==1 intra
        // fixup inside av2_update_and_record_txb_context() does not reach entropy coding, which
        // reads the frame map published by svt_aom_move_blk_data(); both have to agree on the tx
        // type or their CDF updates diverge.
        const int tx_cols      = mi_size_wide[bsize];
        const int tx_rows      = mi_size_high[bsize];
        xd->tx_type_map        = x->txfm_search_info.tx_type_map_;
        xd->tx_type_map_stride = tx_cols;
        svt_memcpy(xd->tx_type_map, blk_ptr->tx_type_map, (size_t)tx_rows * tx_cols * sizeof(*xd->tx_type_map));
        // Publish this block's CCTX type the way AVM does (see av2_set_offsets / update_cctx_array): fill the
        // whole chroma transform area of the chroma reference block, offset back to the area origin for
        // sub-8x8 blocks, so av2_get_cctx_type(), which applies no offset, finds it at the block's own cell.
        if (md_ctx->has_uv) {
            int row_offset, col_offset;
            get_chroma_mi_offsets(xd, &row_offset, &col_offset);
            update_cctx_array(xd, 0, 0, row_offset, col_offset, tx_size_uv, blk_ptr->cctx_type[0]);
        }

        struct tokenize_b_args args = {cm, x, pcs->cdf_ctrl.update_coef /*allow_update_cdf*/};

        // Luma: one call per transform block of the block, in entropy coder order, with the block
        // index, position and size AVM's tokenize_vartx() would pass. cb_offset[] carries the
        // block's own base in the superblock coefficient buffer, which every offset derived inside
        // the record function is relative to.
        TxbBlockInfo txbs[MAX_TXBS_PER_BLOCK];
        const int    n_txbs = svt_av2_get_txb_blocks(xd, mbmi, AVM_PLANE_Y, txbs, MAX_TXBS_PER_BLOCK);
        assert(n_txbs > 0);

        // AVM indexes eobs/bobs by the 4x4-unit index of the transform block, while MD hands them
        // over compacted into entropy coder order; scatter them back. Only the entries the walk
        // below visits are read, so the rest is left untouched.
        uint16_t eobs_y[MAX_TXB_BLOCK_INDEX];
        uint16_t bobs_y[MAX_TXB_BLOCK_INDEX];
        for (int i = 0; i < n_txbs; ++i) {
            assert(txbs[i].block < MAX_TXB_BLOCK_INDEX);
            eobs_y[txbs[i].block] = blk_ptr->eob_per_tx[AVM_PLANE_Y][i];
            bobs_y[txbs[i].block] = 0;
        }

        x->plane[AVM_PLANE_Y].qcoeff              = ((tran_low_t*)coeff_buffer_sb->y_buffer) + coeff_org;
        x->plane[AVM_PLANE_Y].eobs                = eobs_y;
        x->plane[AVM_PLANE_Y].bobs                = bobs_y;
        x->mbmi_ext_frame->cb_offset[AVM_PLANE_Y] = (int)coeff_org;
        for (int i = 0; i < n_txbs; ++i) {
            av2_update_and_record_txb_context(
                AVM_PLANE_Y, txbs[i].block, txbs[i].blk_row, txbs[i].blk_col, bsize, txbs[i].tx_size, &args);
        }

        // Chroma has no TX partitions, so one transform block per plane covers the whole plane
        // block and the AVM block index is always 0.
        if (md_ctx->has_uv) {
            uint16_t         eob_scratch[MAX_MB_PLANE];
            uint16_t         bob_scratch[MAX_MB_PLANE] = {0, 0, 0};
            const BLOCK_SIZE plane_bsize_av2           = get_mb_plane_block_size(xd, mbmi, AVM_PLANE_U, 1, 1);
            for (int plane = AVM_PLANE_U; plane <= AVM_PLANE_V; ++plane) {
                eob_scratch[plane]     = blk_ptr->eob_per_tx[plane][0];
                x->plane[plane].qcoeff = ((tran_low_t*)((plane == AVM_PLANE_U) ? coeff_buffer_sb->u_buffer
                                                                               : coeff_buffer_sb->v_buffer)) +
                    coeff_org_uv;
                x->plane[plane].eobs                = &eob_scratch[plane];
                x->plane[plane].bobs                = &bob_scratch[plane];
                x->mbmi_ext_frame->cb_offset[plane] = (int)cb_offset_uv;
                av2_update_and_record_txb_context(
                    plane, 0 /*block*/, 0 /*blk_row*/, 0 /*blk_col*/, plane_bsize_av2, tx_size_uv, &args);
            }
        }

        restore_av2x_txb_ctx(x, &saved_txb_ctx);
    }
}

static void update_dc_sign_neighbor_arrays(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr) {
    ModeDecisionContext* md_ctx         = ctx->md_ctx;
    const BlockGeom*     blk_geom       = ctx->blk_geom;
    const uint8_t        txb_itr        = ctx->txb_itr;
    const uint8_t        uv_pass        = ctx->txb_itr == 0;
    const uint16_t       tile_idx       = ctx->tile_index;
    const TxSize         tx_size        = blk_size_to_tx_size[blk_geom->bsize];
    const int            tx_width       = SV1_tx_size_wide[tx_size];
    const int            tx_height      = SV1_tx_size_high[tx_size];
    const BlockSize      bsize_base_av1 = av2_to_av1_bsize[blk_ptr->mbmi.chroma_ref_info.bsize_base];
    const TxSize         tx_size_uv     = svt_av2_get_max_uv_txsize(bsize_base_av1, 1, 1);
    const int            tx_width_uv    = SV1_tx_size_wide[tx_size_uv];
    const int            tx_height_uv   = SV1_tx_size_high[tx_size_uv];
    const Position       tx_off         = svt_aom_get_txb_org(blk_geom->bsize, txb_itr);
    const uint16_t       txb_origin_x   = ctx->blk_org_x + tx_off.x;
    const uint16_t       txb_origin_y   = ctx->blk_org_y + tx_off.y;
    const uint32_t       chroma_org_x   = blk_ptr->mbmi.chroma_ref_info.mi_col_chroma_base << MI_SIZE_LOG2;
    const uint32_t       chroma_org_y   = blk_ptr->mbmi.chroma_ref_info.mi_row_chroma_base << MI_SIZE_LOG2;

    // Update the luma DC Sign Level Coeff Neighbor Array
    uint8_t dc_sign_level_coeff = (uint8_t)blk_ptr->quant_dc.y[txb_itr];

    svt_aom_neighbor_array_unit_mode_write_pu(pcs->ep_luma_dc_sign_level_coeff_na_update[tile_idx],
                                              (uint8_t*)&dc_sign_level_coeff,
                                              txb_origin_x,
                                              txb_origin_y,
                                              tx_width,
                                              tx_height,
                                              NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);

    // Update the Cb DC Sign Level Coeff Neighbor Array
    if (md_ctx->has_uv && uv_pass) {
        dc_sign_level_coeff = (uint8_t)blk_ptr->quant_dc.u[txb_itr];

        svt_aom_neighbor_array_unit_mode_write_pu(pcs->ep_cb_dc_sign_level_coeff_na_update[tile_idx],
                                                  (uint8_t*)&dc_sign_level_coeff,
                                                  chroma_org_x >> 1,
                                                  chroma_org_y >> 1,
                                                  tx_width_uv,
                                                  tx_height_uv,
                                                  NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);

        // Update the Cr DC Sign Level Coeff Neighbor Array
        dc_sign_level_coeff = (uint8_t)blk_ptr->quant_dc.v[txb_itr];

        svt_aom_neighbor_array_unit_mode_write_pu(pcs->ep_cr_dc_sign_level_coeff_na_update[tile_idx],
                                                  (uint8_t*)&dc_sign_level_coeff,
                                                  chroma_org_x >> 1,
                                                  chroma_org_y >> 1,
                                                  tx_width_uv,
                                                  tx_height_uv,
                                                  NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
    }
}

// Update encode-related data for the passed block
// expects ctx->blk_geom, ctx->blk_ptr, ctx->blk_org_x, ctx->blk_org_y to be set
static void update_b(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr, EcBlkStruct** output_blk_ptr,
                     PC_TREE* pc_tree) {
    const BlockSize      blk_bsize = av2_to_av1_bsize[pc_tree->bsize];
    const int            mi_row    = pc_tree->mi_row;
    const int            mi_col    = pc_tree->mi_col;
    ModeDecisionContext* md_ctx    = ctx->md_ctx;
    ctx->blk_geom = md_ctx->blk_geom = get_blk_geom_mds(pcs->scs->blk_geom_mds, blk_bsize);
    ctx->blk_ptr = md_ctx->blk_ptr = blk_ptr;
    ctx->blk_org_x = md_ctx->blk_org_x = mi_col << MI_SIZE_LOG2;
    ctx->blk_org_y = md_ctx->blk_org_y = mi_row << MI_SIZE_LOG2;
    md_ctx->has_uv                     = pc_tree->chroma_ref_info.is_chroma_ref;

    const BlockGeom* blk_geom = ctx->blk_geom;
    SuperBlock*      sb_ptr   = md_ctx->sb_ptr;
    int              sb_index = ctx->sb_index;
    AV2_COMMON*      cm       = pcs->ppcs->av2_cm;

    const bool skip_txfm = blk_ptr->mbmi.skip_txfm[md_ctx->av2x->e_mbd.tree_type == CHROMA_PART];

    if (!pcs->scs->allintra) {
        if (is_intra_mode(blk_ptr->block_mi.mode)) {
            ctx->tot_intra_coded_area += blk_geom->bwidth * blk_geom->bheight;
            pcs->sb_intra[sb_index] = 1;
        } else {
            if (cm->features.fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL) {
                bool hp = (blk_ptr->block_mi.mv[0].x % 2 != 0 || blk_ptr->block_mi.mv[0].y % 2 != 0);
                if (!hp && SV1_has_second_ref(&blk_ptr->block_mi)) {
                    hp = (blk_ptr->block_mi.mv[1].x % 2 != 0 || blk_ptr->block_mi.mv[1].y % 2 != 0);
                }
                if (hp) {
                    ctx->tot_hp_coded_area += blk_geom->bwidth * blk_geom->bheight;
                }
            }
            bool is_zero_mv = 0;
            if (abs(blk_ptr->block_mi.mv[0].x) < 8 && abs(blk_ptr->block_mi.mv[0].y) < 8) {
                is_zero_mv = 1;
            }
            if (SV1_has_second_ref(&blk_ptr->block_mi)) {
                if (abs(blk_ptr->block_mi.mv[1].x) < 8 && abs(blk_ptr->block_mi.mv[1].y) < 8) {
                    is_zero_mv = 1;
                }
            }
            if (is_zero_mv) {
                ctx->tot_cnt_zero_mv += blk_geom->bwidth * blk_geom->bheight;
            }
        }

        if (blk_ptr->block_has_coeff == 0) {
            ctx->tot_skip_coded_area += blk_geom->bwidth * blk_geom->bheight;
        }
        pcs->sb_min_sq_size[sb_index] = MIN(blk_geom->sq_size, pcs->sb_min_sq_size[sb_index]);
        pcs->sb_max_sq_size[sb_index] = MAX(blk_geom->sq_size, pcs->sb_max_sq_size[sb_index]);
    }
    ctx->tot_total_rate += blk_ptr->total_rate;

    // If needed, copy recon and qcoeffs from MD buffers to EC buffers and update coeff-related CDFs
    if (md_ctx->bypass_encdec && !(md_ctx->fixed_partition) &&
        !(pcs->ppcs->av2_cm->seq_params.enable_cfl_intra || pcs->ppcs->av2_cm->seq_params.enable_mhccp ||
          pcs->ppcs->av2_cm->seq_params.enable_mrls)) {
        copy_recon(pcs, md_ctx, blk_ptr);
    }

    // Initialize the Transform Loop
    const uint16_t txb_count = tx_blocks_per_bsize[blk_geom->bsize];
    const TxSize   tx_size   = blk_size_to_tx_size[blk_geom->bsize];
    const int      tx_width  = SV1_tx_size_wide[tx_size];
    const int      tx_height = SV1_tx_size_high[tx_size];
    // Use the chroma-merged bsize_base (not this block's own, possibly narrow, blk_geom->bsize) to
    // derive the UV TX size - matches av2_get_tx_size()'s chroma-ref-aware derivation used by
    // entropy coding/the decoder. Using blk_geom->bsize here under-sizes the UV TX area for a
    // chroma-owning narrow (4xN/Nx4) block produced by a 3-way (or any) partition.
    const BlockSize uv_bsize_for_size = av2_to_av1_bsize[pc_tree->chroma_ref_info.bsize_base];
    const TxSize    tx_size_uv        = svt_av2_get_max_uv_txsize(uv_bsize_for_size, 1, 1);
    const int       tx_width_uv       = SV1_tx_size_wide[tx_size_uv];
    const int       tx_height_uv      = SV1_tx_size_high[tx_size_uv];
    uint32_t        blk_coded_area    = 0;
    uint32_t        blk_coded_area_uv = 0;
    // Where this block starts in the superblock coefficient buffers; the ctx->coded_area_sb*
    // offsets advance per transform unit below, but update_coeff_cdf() covers the whole block.
    const uint32_t blk_coeff_org    = ctx->coded_area_sb;
    const uint32_t blk_coeff_org_uv = ctx->coded_area_sb_uv;
    const uint16_t blk_cb_offset_uv = ctx->coded_area_sb_cb_offset_uv;
    for (ctx->txb_itr = 0; ctx->txb_itr < txb_count; ctx->txb_itr++) {
        const uint8_t uv_pass = ctx->txb_itr == 0;

        // Copy quantized coeffs to EncDec buffers if EncDec was bypassed; if pred depth only was used
        // and NSQ is OFF data was copied directly to EncDec buffers in MD
        if (md_ctx->bypass_encdec && !(md_ctx->fixed_partition)) {
            copy_qcoeffs(pcs, ctx, blk_ptr, blk_coded_area, blk_coded_area_uv);
        }
        if (!skip_txfm) {
            update_dc_sign_neighbor_arrays(pcs, ctx, blk_ptr);
        } else if (ctx->txb_itr == 0) {
            uint8_t zero_dc_sign = 0;
            svt_aom_neighbor_array_unit_mode_write_pu(pcs->ep_luma_dc_sign_level_coeff_na_update[ctx->tile_index],
                                                      &zero_dc_sign,
                                                      ctx->blk_org_x,
                                                      ctx->blk_org_y,
                                                      blk_geom->bwidth,
                                                      blk_geom->bheight,
                                                      NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
        }
#if USE_REAL_COEFFS
        // Copy coeffs from SVT-style buffer (pcs->ppcs->enc_dec_ptr->quantized_coeff) to
        // AV2-style buffer (pcs->coeff_buffer_base)
        copy_coeff_eob_to_cb_buffer(pcs, ctx, blk_ptr, pc_tree);
#endif

        blk_coded_area += tx_width * tx_height;
        ctx->coded_area_sb += tx_width * tx_height;

        if (md_ctx->has_uv && uv_pass) {
            blk_coded_area_uv += tx_width_uv * tx_height_uv;
            ctx->coded_area_sb_uv += tx_width_uv * tx_height_uv;
        }
    }

    // Perform coeff CDF update
    if (pcs->cdf_ctrl.update_coef && !skip_txfm) {
        update_coeff_cdf(pcs, ctx, blk_ptr, blk_coeff_org, blk_coeff_org_uv, blk_cb_offset_uv);
    }

    if (!md_ctx->bypass_encdec) {
        md_ctx->blk_org_x = ctx->blk_org_x;
        md_ctx->blk_org_y = ctx->blk_org_y;
        md_ctx->blk_geom  = ctx->blk_geom;
        svt_aom_update_mi_map_enc_dec(blk_ptr, md_ctx, pcs);
    }
    if (pcs->cdf_ctrl.update_se) {
        // Update the CDFs based on the current block
        ctx->md_ctx->av2x->e_mbd.tile_ctx = &pcs->ec_ctx_array[sb_index];
        svt_aom_update_stats(pcs, ctx, mi_row, mi_col);
    }

    // Copy final symbols and mode info from MD array to SB ptr
    // ENCDEC palette info buffer
    sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt].color_index_map = NULL;
    sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt].palette_tok     = NULL;
    if (av2_allow_palette(PLANE_TYPE_Y, cm->features.allow_screen_content_tools, av1_to_av2_bsize[blk_geom->bsize])) {
        const int num_pix = blk_geom->bwidth * blk_geom->bheight;
        if (num_pix <= MAX_PALETTE_SQUARE) {
            EcBlkStruct* ec_blk = &sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt];
            ec_rtime_alloc_color_index_map(ec_blk, num_pix);
            // avm av2_copy_pmc(): copy the color index map
            if (blk_ptr->color_index_map != NULL) {
                svt_memcpy(ec_blk->color_index_map, blk_ptr->color_index_map, num_pix);
            }
            if (blk_ptr->palette_tok != NULL) {
                svt_memcpy(ec_blk->palette_tok, blk_ptr->palette_tok, num_pix * sizeof(TokenExtra));
            }
        }
    }
    BlkStruct*   src_cu = blk_ptr;
    EcBlkStruct* dst_cu = &sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt];
    *output_blk_ptr     = &sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt];
    svt_aom_move_blk_data(src_cu, dst_cu, cm, mi_row, mi_col);
    sb_ptr->final_blk_cnt++;

    // Loop-restoration tx-skip map: set this block's per-4x4 flags
    if (pcs->ppcs->enable_restoration && cm->mi_params.tx_skip[0]) {
        svt_aom_lr_set_block_txskip(cm, dst_cu, mi_row, mi_col);
    }

    // MFMV Update
    // scs->mfmv_enabled is related to memory allocation. Currently MFMV is always signalled true in the
    // sequence header, but may actually be off in certain presets, which would be controlled by scs->mfmv_enabled
    if (pcs->scs->mfmv_enabled && cm->seq_params.order_hint_info.enable_ref_frame_mvs && pcs->slice_type != I_SLICE &&
        pcs->ppcs->is_ref) {
        MACROBLOCKD*                      xd          = &md_ctx->av2x->e_mbd;
        const CommonModeInfoParams* const mi_params   = &cm->mi_params;
        const int                         mi_grid_idx = get_mi_grid_idx(mi_params, mi_row, mi_col);
        // 'xd->mi' should point to an offset in 'mi_grid_base';
        xd->mi                                      = mi_params->mi_grid_base + mi_grid_idx;
        const MB_MODE_INFO* const mi                = xd->mi[0];
        const int                 bw                = mi_size_wide[mi->sb_type[xd->tree_type == CHROMA_PART]];
        const int                 bh                = mi_size_high[mi->sb_type[xd->tree_type == CHROMA_PART]];
        const int                 x_inside_boundary = AVMMIN(bw, cm->mi_params.mi_cols - mi_col);
        const int                 y_inside_boundary = AVMMIN(bh, cm->mi_params.mi_rows - mi_row);
        if (enable_refined_mvs_in_tmvp(cm, xd, mi)) {
            svt_refinemv_rebuild_subblock_mvs(pcs, md_ctx, blk_ptr);
            av2_copy_frame_refined_mvs(cm, xd, mi, mi_row, mi_col, x_inside_boundary, y_inside_boundary);
        } else {
            av2_copy_frame_mvs(cm, xd, mi, mi_row, mi_col, x_inside_boundary, y_inside_boundary);
        }
    }
}

/*******************************************
* Encode Pass
*
* Summary: Performs an AV1 conformant encode/reconstruction
*   for a block based on the pre-determined mode info.
*
* Inputs:
*   SourcePic
*   Coding Results
*   SB Location
*   Sequence Control Set
*   Picture Control Set
*
* Outputs:
*   Reconstructed Samples
*   Coefficient Samples
*
*******************************************/
void svt_aom_encode_sb(SequenceControlSet* scs, PictureControlSet* pcs, EncDecContext* ctx, SuperBlock* sb_ptr,
                       PC_TREE* pc_tree, PARTITION_TREE* ptree, int mi_row, int mi_col) {
    if (!pc_tree || mi_row >= pcs->ppcs->av1_cm->mi_rows || mi_col >= pcs->ppcs->av1_cm->mi_cols) {
        return;
    }

    const BLOCK_SIZE     bsize     = pc_tree->bsize;
    const PARTITION_TYPE partition = pc_tree->partition;

    ptree->partition       = partition;
    ptree->bsize           = bsize;
    ptree->mi_row          = mi_row;
    ptree->mi_col          = mi_col;
    ptree->region_type     = pc_tree->region_type;
    ptree->chroma_ref_info = pc_tree->chroma_ref_info;

    // TODO: Remove ctx->shape; it is only present in unused AV1 paths
    ctx->md_ctx->shape = (Part)PARTITION_NONE;

    MACROBLOCKD* const xd      = &ctx->md_ctx->av2x->e_mbd;
    const BLOCK_SIZE   subsize = get_partition_subsize(bsize, partition);

    if (pcs->cdf_ctrl.update_se && is_partition_point(bsize)) {
        AV2_COMMON* const                 cm        = pcs->ppcs->av2_cm;
        const CommonModeInfoParams* const mi_params = &cm->mi_params;

        xd->tile_ctx = &pcs->ec_ctx_array[ctx->sb_index];
        update_partition_stats(cm,
                               xd,
                               (pc_tree->parent ? pc_tree->parent->region_type : INTRA_REGION),
                               /*allow_update_cdf=*/1,
                               mi_params,
                               /*ptree_luma=*/NULL,
                               &pc_tree->chroma_ref_info,
                               partition,
                               mi_row,
                               mi_col,
                               bsize,
                               /*ctx=*/0);
    }

    if (partition == PARTITION_NONE) {
        update_b(pcs, ctx, pc_tree->blk_data, &ptree->blk_data, pc_tree);
    } else {
        // Recurse into whichever sub-blocks are populated for the CHOSEN partition.
        const int num_children = svt_aom_num_av2_partition_subblocks(partition);
        for (int i = 0; i < num_children; ++i) {
            PC_TREE* child = pc_tree->split[partition][i];
            if (!child) {
                continue;
            }
            // Allocate the child ptree node on the fly, the first time it's needed.
            if (!ptree->sub_tree[i]) {
                ptree->sub_tree[i] = av2_alloc_ptree_node(ptree, i);
            }
            svt_aom_encode_sb(scs, pcs, ctx, sb_ptr, child, ptree->sub_tree[i], child->mi_row, child->mi_col);
        }
    }

    // update partition context
    update_ext_partition_context(xd, mi_row, mi_col, subsize, bsize, partition);
}
