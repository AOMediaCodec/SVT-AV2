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
#include "pack_unpack_c.h"
#include "enc_inter_prediction.h"
#include "avm_compat/av2/encoder/block.h"
#include "avm_compat/av2/common/mvref_common.h"
#include "avm_compat/av2/encoder/cdf_update.h"
#include "avm_compat/av2/encoder/encodetxb.h"
#include "avm_compat/av2/encoder/encodemb.h"
#include "recon_intra.h"
#include "entropy_coding.h"
#include "adaptive_mv_pred.h"
#include "avm_compat/av2/common/reconinter.h"

static SvtErrorType ec_rtime_alloc_color_index_map(EcBlkStruct* md_blk_arr_nsq, int num_pix) {
    SVT_MALLOC_ARRAY(md_blk_arr_nsq->color_index_map, num_pix);
    SVT_MALLOC_ARRAY(md_blk_arr_nsq->palette_tok, num_pix);

    return SVT_ErrorNone;
}

// Allocate the final block chunk of the SB if it is not yet (it is kept for the next frames)
static SvtErrorType alloc_final_blk_chunk(SuperBlock* sb, uint32_t chunk) {
    assert(chunk < FINAL_BLK_MAX_CHUNKS);
    if (!sb->final_blk_chunk[chunk]) {
        SVT_MALLOC_ARRAY(sb->final_blk_chunk[chunk], FINAL_BLK_CHUNK_SIZE);
    }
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

// Copy recon to EncDec buffers if EncDec was bypassed. If pred depth only was used and NSQ is OFF data
// was copied directly to EncDec buffers in MD.
// has_luma: false for an SDP chroma-tree block (chroma only)
static void copy_recon(PictureControlSet* pcs, ModeDecisionContext* ctx, BlkStruct* blk_ptr, bool has_luma) {
    const bool         is_16bit = ctx->ed_ctx->is_16bit;
    PictureBufferDesc* recon_buffer;
    svt_aom_get_recon_pic(pcs, &recon_buffer, is_16bit);
    if (ctx->encoder_bit_depth > SVT_EIGHT_BIT) {
        uint32_t  recon_luma_offset = (ctx->blk_org_y * recon_buffer->y_stride) + ctx->blk_org_x;
        uint16_t* ep_recon          = ((uint16_t*)(recon_buffer->y_buffer)) + recon_luma_offset;
        uint16_t* md_recon          = (uint16_t*)(blk_ptr->recon_tmp->y_buffer);

        for (uint32_t i = 0; has_luma && i < ctx->blk_geom->bheight; i++) {
            svt_memcpy(ep_recon + i * recon_buffer->y_stride,
                       md_recon + i * blk_ptr->recon_tmp->y_stride,
                       ctx->blk_geom->bwidth * sizeof(uint16_t));
        }

        if (ctx->has_uv) {
            const CHROMA_REF_INFO* cri            = &blk_ptr->mbmi.chroma_ref_info;
            uint32_t               round_origin_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
            uint32_t               round_origin_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
            const int              ss_x           = pcs->scs->subsampling_x;
            const int              ss_y           = pcs->scs->subsampling_y;
            const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(cri->bsize_base, ss_x, ss_y);
            const int              uv_w           = block_size_wide[plane_bsize_uv];
            const int              uv_h           = block_size_high[plane_bsize_uv];

            // Cr
            uint32_t  recon_cr_offset = ((round_origin_y >> ss_y) * recon_buffer->v_stride) + (round_origin_x >> ss_x);
            uint16_t* ep_recon_cr     = ((uint16_t*)(recon_buffer->v_buffer)) + recon_cr_offset;
            uint16_t* md_recon_cr     = (uint16_t*)(blk_ptr->recon_tmp->v_buffer);

            for (int i = 0; i < uv_h; i++) {
                svt_memcpy(ep_recon_cr + i * recon_buffer->v_stride,
                           md_recon_cr + i * blk_ptr->recon_tmp->v_stride,
                           uv_w * sizeof(uint16_t));
            }

            // Cb
            uint32_t  recon_cb_offset = ((round_origin_y >> ss_y) * recon_buffer->u_stride) + (round_origin_x >> ss_x);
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

        for (uint32_t i = 0; has_luma && i < ctx->blk_geom->bheight; i++) {
            svt_memcpy(ep_recon + i * recon_buffer->y_stride,
                       md_recon + i * blk_ptr->recon_tmp->y_stride,
                       ctx->blk_geom->bwidth * sizeof(uint8_t));
        }

        if (ctx->has_uv) {
            const CHROMA_REF_INFO* cri            = &blk_ptr->mbmi.chroma_ref_info;
            uint32_t               round_origin_x = cri->mi_col_chroma_base << MI_SIZE_LOG2;
            uint32_t               round_origin_y = cri->mi_row_chroma_base << MI_SIZE_LOG2;
            const int              ss_x           = pcs->scs->subsampling_x;
            const int              ss_y           = pcs->scs->subsampling_y;
            const BLOCK_SIZE       plane_bsize_uv = get_plane_block_size(cri->bsize_base, ss_x, ss_y);
            const int              uv_w           = block_size_wide[plane_bsize_uv];
            const int              uv_h           = block_size_high[plane_bsize_uv];

            // Cr
            uint32_t recon_cr_offset = ((round_origin_y >> ss_y) * recon_buffer->v_stride) + (round_origin_x >> ss_x);
            uint8_t* ep_recon_cr     = recon_buffer->v_buffer + recon_cr_offset;
            uint8_t* md_recon_cr     = blk_ptr->recon_tmp->v_buffer;

            for (int i = 0; i < uv_h; i++) {
                svt_memcpy(ep_recon_cr + i * recon_buffer->v_stride,
                           md_recon_cr + i * blk_ptr->recon_tmp->v_stride,
                           uv_w * sizeof(uint8_t));
            }

            // Cb
            uint32_t recon_cb_offset = ((round_origin_y >> ss_y) * recon_buffer->u_stride) + (round_origin_x >> ss_x);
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

// record_block_coeffs() uses md_ctx->av2x, the SB-wide MACROBLOCK/MACROBLOCKD instance,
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

// Record the coefficients, eobs and bobs of this block into the superblock coefficient buffer
// that entropy coding reads, and, when coefficient CDF updates are enabled, adapt the
// coeff-related CDFs over the same walk.
// Runs once per coding block, over the whole block: the luma plane is walked transform block by
// transform block in entropy coder order, so a TX partition is covered sub-TX by sub-TX the way
// tokenize_vartx() covers it in avm. Coefficients are read straight out of the MD per-block
// buffer (BlkStruct::coeff_tmp), which holds the quantized coefficients of the winning candidate
// in the very layout this walk indexes with BLOCK_OFFSET(). coeff_org / cb_offset_uv are the base
// offsets of the block into the destination buffer, so this must run before ctx->coded_area_sb*
// advance past the block.
static void record_block_coeffs(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr, uint32_t coeff_org,
                                uint16_t cb_offset_uv) {
    ModeDecisionContext*     md_ctx       = ctx->md_ctx;
    const PictureBufferDesc* md_coeff     = blk_ptr->coeff_tmp;
    const uint16_t           tile_idx     = ctx->tile_index;
    const uint32_t           chroma_org_x = blk_ptr->mbmi.chroma_ref_info.mi_col_chroma_base << MI_SIZE_LOG2;
    const uint32_t           chroma_org_y = blk_ptr->mbmi.chroma_ref_info.mi_row_chroma_base << MI_SIZE_LOG2;

    AV2_COMMON* const  cm = pcs->ppcs->av2_cm;
    MACROBLOCK* const  x  = md_ctx->av2x;
    MACROBLOCKD* const xd = &x->e_mbd;

    // xd/x are shared with MD and rate estimation, so save the TXB context before
    // overwriting it and restore it before returning.
    Av2xMdCtx saved_txb_ctx;
    save_av2x_txb_ctx(x, &saved_txb_ctx);

    // At this point cm->mi_params.mi_grid_base still describes the last block MD tried.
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
    // at this block's origin, then point pd->above/left_entropy_context at them. The arrays are
    // reset to zero for each picture, which is what AVM assumes outside the frame, so the copy
    // only clamps to the in-picture extent.
    // The transform blocks walked below then hand their cul_level on to each other through
    // these arrays, as they do in AVM.
    // Only the CDF update consumes the contexts derived from these arrays, so when it is off
    // the gather is skipped and the scratch is left zeroed: av2_update_and_record_txb_context()
    // still reads it through get_txb_ctx(), but discards the result.
    const uint8_t   allow_update_cdf = pcs->cdf_ctrl.update_coef;
    ENTROPY_CONTEXT ta[MAX_MB_PLANE][MAX_MIB_SIZE];
    ENTROPY_CONTEXT tl[MAX_MB_PLANE][MAX_MIB_SIZE];
    for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
        struct macroblockd_plane* pd = &xd->plane[plane];
        pd->plane_type               = plane > 0 ? PLANE_TYPE_UV : PLANE_TYPE_Y;
        memset(ta[plane], 0, sizeof(ta[plane]));
        memset(tl[plane], 0, sizeof(tl[plane]));
        pd->above_entropy_context = ta[plane];
        pd->left_entropy_context  = tl[plane];
        if (!allow_update_cdf || (plane && !xd->is_chroma_ref)) {
            continue;
        }
        NeighborArrayUnit* na    = (plane == 0) ? pcs->ep_luma_dc_sign_level_coeff_na_update[tile_idx]
            : (plane == 1)                      ? pcs->ep_cb_dc_sign_level_coeff_na_update[tile_idx]
                                                : pcs->ep_cr_dc_sign_level_coeff_na_update[tile_idx];
        const int          ss_x  = plane ? pcs->scs->subsampling_x : 0;
        const int          ss_y  = plane ? pcs->scs->subsampling_y : 0;
        const uint32_t     org_x = (plane == 0) ? (uint32_t)ctx->blk_org_x : (chroma_org_x >> ss_x);
        const uint32_t     org_y = (plane == 0) ? (uint32_t)ctx->blk_org_y : (chroma_org_y >> ss_y);
        const uint8_t*     top   = svt_aom_na_top_ptr_pu(na, org_x);
        const uint8_t*     left  = svt_aom_na_left_ptr_pu(na, org_y);
        // One entry per 4x4 unit of the plane block, which is what the transform blocks of the
        // plane span and hence the range get_txb_ctx() is indexed over.
        const BLOCK_SIZE plane_bsize = get_mb_plane_block_size(xd, mbmi, plane, ss_x, ss_y);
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
            ta[plane][k] = (k >= valid_w) ? 0 : (ENTROPY_CONTEXT)top[k];
        }
        for (int k = 0; k < h; ++k) {
            tl[plane][k] = (k >= valid_h) ? 0 : (ENTROPY_CONTEXT)left[k];
        }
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
        svt_aom_set_blk_cctx_types(xd, row_offset, col_offset, blk_ptr->cctx_type);
    }

    struct tokenize_b_args args = {cm, x, allow_update_cdf};

    // Luma: one call per transform block of the block, in entropy coder order, with the block
    // index, position and size AVM's tokenize_vartx() would pass. cb_offset[] carries the
    // block's own base in the superblock coefficient buffer, which every offset derived inside
    // the record function is relative to. (An SDP chroma-tree block has no luma.)
    TxbBlockInfo txbs[MAX_TXBS_PER_BLOCK];
    const int    n_txbs = xd->tree_type == CHROMA_PART
        ? 0
        : svt_av2_get_txb_blocks(xd, mbmi, AVM_PLANE_Y, txbs, MAX_TXBS_PER_BLOCK);
    assert(n_txbs > 0 || xd->tree_type == CHROMA_PART);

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

    x->plane[AVM_PLANE_Y].qcoeff              = (tran_low_t*)md_coeff->y_buffer;
    x->plane[AVM_PLANE_Y].eobs                = eobs_y;
    x->plane[AVM_PLANE_Y].bobs                = bobs_y;
    x->mbmi_ext_frame->cb_offset[AVM_PLANE_Y] = (int)coeff_org;
    // FSC TUs code the first nonzero position (BOB); derive it from the final coefficients as av2_quant does.
    // av2_update_and_record_txb_context() records it for entropy coding along with the eob.
    for (int i = 0; i < n_txbs; ++i) {
        const TX_TYPE tx_type  = av2_get_tx_type(xd,
                                                 PLANE_TYPE_Y,
                                                 txbs[i].blk_row,
                                                 txbs[i].blk_col,
                                                 txbs[i].tx_size,
                                                 is_reduced_tx_set_used(cm, PLANE_TYPE_Y));
        const int     is_inter = is_inter_block(mbmi, xd->tree_type);
        if ((cm->seq_params.enable_fsc && mbmi->fsc_mode[PLANE_TYPE_Y] && tx_type.primary_tx == IDTX) ||
            use_inter_fsc(cm, PLANE_TYPE_Y, tx_type.primary_tx, is_inter)) {
            set_bob(x, AVM_PLANE_Y, txbs[i].block, txbs[i].tx_size, IDTX);
        }
    }
    for (int i = 0; i < n_txbs; ++i) {
        xd->mi[0]->txb_idx = txbs[i].txb_idx;
        av2_update_and_record_txb_context(
            AVM_PLANE_Y, txbs[i].block, txbs[i].blk_row, txbs[i].blk_col, bsize, txbs[i].tx_size, &args);
    }

    // Chroma has no TX partitions, but it still takes more than one max-size transform once the
    // luma block is above 128x128
    if (md_ctx->has_uv) {
        const BLOCK_SIZE plane_bsize_av2 = get_mb_plane_block_size(
            xd, mbmi, AVM_PLANE_U, pcs->scs->subsampling_x, pcs->scs->subsampling_y);
        TxbBlockInfo     uv_txbs[MAX_TXBS_PER_BLOCK];
        const int        uv_txb_cnt = svt_av2_get_txb_blocks(xd, mbmi, AVM_PLANE_U, uv_txbs, MAX_TXBS_PER_BLOCK);
        // The chroma block index range is the luma one scaled by the chroma area: sized for 4:4:4, cleared over the
        // range of the color format
        const uint32_t n_uv = MAX_TXB_BLOCK_INDEX_UV(pcs->scs->subsampling_x, pcs->scs->subsampling_y);
        uint16_t       eobs_uv[MAX_MB_PLANE][MAX_TXB_BLOCK_INDEX];
        uint16_t       bobs_uv[MAX_MB_PLANE][MAX_TXB_BLOCK_INDEX];
        for (int plane = AVM_PLANE_U; plane <= AVM_PLANE_V; ++plane) {
            memset(eobs_uv[plane], 0, n_uv * sizeof(eobs_uv[plane][0]));
            memset(bobs_uv[plane], 0, n_uv * sizeof(bobs_uv[plane][0]));
            for (int i = 0; i < uv_txb_cnt; ++i) {
                assert(uv_txbs[i].block < (int)n_uv);
                eobs_uv[plane][uv_txbs[i].block] = blk_ptr->eob_per_tx[plane][i];
            }
            x->plane[plane].qcoeff = (tran_low_t*)((plane == AVM_PLANE_U) ? md_coeff->u_buffer : md_coeff->v_buffer);
            x->plane[plane].eobs   = eobs_uv[plane];
            x->plane[plane].bobs   = bobs_uv[plane];
            x->mbmi_ext_frame->cb_offset[plane] = (int)cb_offset_uv;
            for (int i = 0; i < uv_txb_cnt; ++i) {
                av2_update_and_record_txb_context(plane,
                                                  uv_txbs[i].block,
                                                  uv_txbs[i].blk_row,
                                                  uv_txbs[i].blk_col,
                                                  plane_bsize_av2,
                                                  uv_txbs[i].tx_size,
                                                  &args);
            }
        }
    }

    restore_av2x_txb_ctx(x, &saved_txb_ctx);
}

// Publish the entropy context (cul_level packed with the dc_sign bits) this block hands to its
// neighbours into the encode-pass dc_sign_level_coeff neighbor arrays.
//
// The values come from BlkStruct::ent_ctx, captured per 4x4 unit while MD encoded the winning
// candidate, so they are already TX-partition- and sub-TX-correct: a 32x32 block split into four
// 16x16 sub-TXs leaves four distinct values along each edge, which a single per-block value cannot
// represent. The outgoing cul_level depends only on this block's own coefficients, not on the
// context it was given, so the values are the same ones av2_set_entropy_contexts() would compute
// during the record walk - but they are available even when that walk short-circuits because
// coefficient CDF updates are off. A skip_txfm block carries an all-zero context (zeroed in
// rd_cost.c when skip wins), which is what av2_reset_entropy_context() publishes on the entropy
// coding side, so skipped blocks need no special case here.
//
// Must run AFTER record_block_coeffs(): the arrays are single-row/single-column, so the cells this
// writes are the very cells the record walk reads to find the above/left neighbours of this block.
static void publish_dc_sign_neighbor_arrays(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr) {
    const BlockGeom*            blk_geom = ctx->blk_geom;
    const uint16_t              tile_idx = ctx->tile_index;
    const EntropyCtxData* const ent_ctx  = &blk_ptr->ent_ctx;

    // (an SDP chroma-tree block has no luma)
    if (ctx->md_ctx->av2x->e_mbd.tree_type != CHROMA_PART) {
        NeighborArrayUnit* const na_y = pcs->ep_luma_dc_sign_level_coeff_na_update[tile_idx];
        svt_memcpy(svt_aom_na_top_ptr_pu(na_y, ctx->blk_org_x), ent_ctx->above[AVM_PLANE_Y], blk_geom->bwidth >> 2);
        svt_memcpy(svt_aom_na_left_ptr_pu(na_y, ctx->blk_org_y), ent_ctx->left[AVM_PLANE_Y], blk_geom->bheight >> 2);
    }

    if (ctx->md_ctx->has_uv) {
        // Chroma is indexed from the merged chroma-reference region's origin and spans its plane
        // size, which need not coincide with this block's own origin or size (H3/V3 partitions).
        const CHROMA_REF_INFO* const cri      = &blk_ptr->mbmi.chroma_ref_info;
        const int                    ss_x     = pcs->scs->subsampling_x;
        const int                    ss_y     = pcs->scs->subsampling_y;
        const BLOCK_SIZE             bsize_uv = get_plane_block_size(cri->bsize_base, ss_x, ss_y);
        const uint32_t               org_x_uv = (cri->mi_col_chroma_base << MI_SIZE_LOG2) >> ss_x;
        const uint32_t               org_y_uv = (cri->mi_row_chroma_base << MI_SIZE_LOG2) >> ss_y;
        const int                    w_uv     = block_size_wide[bsize_uv];
        const int                    h_uv     = block_size_high[bsize_uv];

        NeighborArrayUnit* const na_cb = pcs->ep_cb_dc_sign_level_coeff_na_update[tile_idx];
        svt_memcpy(svt_aom_na_top_ptr_pu(na_cb, org_x_uv), ent_ctx->above[AVM_PLANE_U], w_uv >> 2);
        svt_memcpy(svt_aom_na_left_ptr_pu(na_cb, org_y_uv), ent_ctx->left[AVM_PLANE_U], h_uv >> 2);

        NeighborArrayUnit* const na_cr = pcs->ep_cr_dc_sign_level_coeff_na_update[tile_idx];
        svt_memcpy(svt_aom_na_top_ptr_pu(na_cr, org_x_uv), ent_ctx->above[AVM_PLANE_V], w_uv >> 2);
        svt_memcpy(svt_aom_na_left_ptr_pu(na_cr, org_y_uv), ent_ctx->left[AVM_PLANE_V], h_uv >> 2);
    }
}

// Update encode-related data for the passed block
// expects ctx->blk_geom, ctx->blk_ptr, ctx->blk_org_x, ctx->blk_org_y to be set
static void update_b(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr, EcBlkStruct** output_blk_ptr,
                     PC_TREE* pc_tree) {
    const BLOCK_SIZE     blk_bsize = pc_tree->bsize;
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
    // SDP: a chroma-tree block codes chroma only; a luma-tree block has no chroma
    // (is_chroma_ref is 0)
    const bool chroma_tree = pc_tree->tree_type == CHROMA_PART;
    assert(md_ctx->av2x->e_mbd.tree_type == pc_tree->tree_type);

    const bool skip_txfm = blk_ptr->mbmi.skip_txfm[md_ctx->av2x->e_mbd.tree_type == CHROMA_PART];

    if (!pcs->scs->allintra && !chroma_tree) {
        if (!is_inter_mode(blk_ptr->mbmi.mode)) {
            ctx->tot_intra_coded_area += blk_geom->bwidth * blk_geom->bheight;
            pcs->sb_intra[sb_index] = 1;
        } else {
            ctx->tot_inter_coded_area += blk_geom->bwidth * blk_geom->bheight;
            if (is_warp_mode(blk_ptr->mbmi.motion_mode)) {
                ctx->tot_warp_coded_area += blk_geom->bwidth * blk_geom->bheight;
            }
            const MV_REFERENCE_FRAME* const rf = blk_ptr->mbmi.ref_frame;
            if ((!is_tip_ref_frame(rf[0]) && rf[0] >= 2) ||
                (has_second_ref(&blk_ptr->mbmi) && !is_tip_ref_frame(rf[1]) && rf[1] >= 2)) {
                ctx->tot_far_coded_area += blk_geom->bwidth * blk_geom->bheight;
            }
            if (cm->features.fr_mv_precision == MV_PRECISION_ONE_EIGHTH_PEL) {
                bool hp = (blk_ptr->mbmi.mv[0].as_mv.col % 2 != 0 || blk_ptr->mbmi.mv[0].as_mv.row % 2 != 0);
                if (!hp && has_second_ref(&blk_ptr->mbmi)) {
                    hp = (blk_ptr->mbmi.mv[1].as_mv.col % 2 != 0 || blk_ptr->mbmi.mv[1].as_mv.row % 2 != 0);
                }
                if (hp) {
                    ctx->tot_hp_coded_area += blk_geom->bwidth * blk_geom->bheight;
                }
            }
            bool is_zero_mv = 0;
            if (abs(blk_ptr->mbmi.mv[0].as_mv.col) < 8 && abs(blk_ptr->mbmi.mv[0].as_mv.row) < 8) {
                is_zero_mv = 1;
            }
            if (has_second_ref(&blk_ptr->mbmi)) {
                if (abs(blk_ptr->mbmi.mv[1].as_mv.col) < 8 && abs(blk_ptr->mbmi.mv[1].as_mv.row) < 8) {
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
    if (pcs->prune_bawp_by_gop_usage && !frame_is_intra_only(cm) && !chroma_tree &&
        is_inter_block(&blk_ptr->mbmi, md_ctx->av2x->e_mbd.tree_type) &&
        !is_intrabc_block(&blk_ptr->mbmi, md_ctx->av2x->e_mbd.tree_type) && cm->features.enable_bawp &&
        av2_allow_bawp(cm, &blk_ptr->mbmi, mi_row, mi_col)) {
        const uint64_t area = (block_size_wide[blk_bsize] * block_size_high[blk_bsize]) >> 4;
        ctx->tot_bawp_eligible_area += area;
        if (blk_ptr->mbmi.bawp_flag[0]) {
            ctx->tot_bawp_used_area += area;
        }
    }
    ctx->tot_total_rate += blk_ptr->total_rate;

    // If needed, copy recon and qcoeffs from MD buffers to EC buffers and update coeff-related CDFs
    if (md_ctx->bypass_encdec && !(md_ctx->fixed_partition) &&
        !(pcs->ppcs->av2_cm->seq_params.enable_cfl_intra || pcs->ppcs->av2_cm->seq_params.enable_mhccp ||
          pcs->ppcs->av2_cm->seq_params.enable_mrls)) {
        copy_recon(pcs, md_ctx, blk_ptr, !chroma_tree);
    }

    // Where this block starts in the destination superblock coefficient buffer. Both offsets are
    // consumed by record_block_coeffs() below and only advance past the block afterwards.
    const uint32_t blk_coeff_org    = ctx->coded_area_sb;
    const uint16_t blk_cb_offset_uv = ctx->coded_area_sb_cb_offset_uv;

#if USE_REAL_COEFFS
    // Record this block coefficients and eobs into pcs->coeff_buffer_base, which entropy coding
    // reads. A skipped block codes no coefficients, so the entropy coder never reads its eobs (see
    // the skip_txfm branch of write_modes_b()). coeff_tmp only exists on the bypass-encdec path,
    // the only path that produces coefficients for the encode pass.
    // Runs before the neighbor arrays are updated below: the coefficient CDFs it adapts are
    // conditioned on the above/left context of this block, which lives in the very cells that
    // publishing overwrites.
    if (!skip_txfm && blk_ptr->coeff_tmp) {
        record_block_coeffs(pcs, ctx, blk_ptr, blk_coeff_org, blk_cb_offset_uv);
    }
#endif

    // Hand this block's own entropy context to its neighbours, now that the context it inherited
    // has been consumed.
    publish_dc_sign_neighbor_arrays(pcs, ctx, blk_ptr);

    // Advance the superblock coefficient-buffer offsets past this block. Both advance for every
    // block, skip_txfm included, to stay in step with the cb_offset bookkeeping of the entropy
    // coder, which it also advances for skipped blocks.
    if (!chroma_tree) {
        ctx->coded_area_sb += blk_geom->bwidth * blk_geom->bheight;
    }
    if (md_ctx->has_uv) {
        // The chroma destination offset advances by the luma-equivalent area of the merged
        // chroma-reference region, mirroring the cb_offset bookkeeping in libavm write_modes_b().
        const BLOCK_SIZE uv_bsize_base = pc_tree->chroma_ref_info.bsize_base;
        ctx->coded_area_sb_cb_offset_uv += (uint16_t)(block_size_wide[uv_bsize_base] * block_size_high[uv_bsize_base]);
    }

    if (!md_ctx->bypass_encdec) {
        md_ctx->blk_org_x = ctx->blk_org_x;
        md_ctx->blk_org_y = ctx->blk_org_y;
        md_ctx->blk_geom  = ctx->blk_geom;
        update_seg_map(pcs, blk_ptr, md_ctx->blk_geom->bsize, md_ctx->blk_org_x, md_ctx->blk_org_y);
    }
    if (pcs->cdf_ctrl.update_se) {
        // Update the CDFs based on the current block
        ctx->md_ctx->av2x->e_mbd.tile_ctx = &pcs->ec_ctx_array[sb_index];
        svt_aom_update_stats(pcs, ctx, mi_row, mi_col);
    }

    // Copy final symbols and mode info from MD array to SB ptr
    // ENCDEC palette info buffer
    assert(sb_ptr->final_blk_cnt < FINAL_BLK_MAX_CNT);
    // The chunk of the block, allocated on first use
    if (alloc_final_blk_chunk(sb_ptr, sb_ptr->final_blk_cnt >> FINAL_BLK_CHUNK_LOG2) != SVT_ErrorNone) {
        SVT_ERROR("final block chunk allocation failed\n");
        assert(0);
    }
    EcBlkStruct* const final_blk = svt_aom_final_blk(sb_ptr, sb_ptr->final_blk_cnt);
    final_blk->color_index_map   = NULL;
    final_blk->palette_tok       = NULL;
    // (luma palette only: not for an SDP chroma-tree block)
    if (!chroma_tree && av2_allow_palette(PLANE_TYPE_Y, cm->features.allow_screen_content_tools, blk_geom->bsize)) {
        const int num_pix = blk_geom->bwidth * blk_geom->bheight;
        if (num_pix <= MAX_PALETTE_SQUARE) {
            EcBlkStruct* ec_blk = final_blk;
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
    EcBlkStruct* dst_cu = final_blk;
    *output_blk_ptr     = final_blk;
    svt_aom_move_blk_data(src_cu, dst_cu, cm, mi_row, mi_col, !chroma_tree);
    sb_ptr->final_blk_cnt++;

    // Loop-restoration tx-skip map: set this block's per-4x4 flags (with SDP, each tree sets its own planes)
    if (pcs->ppcs->enable_restoration && cm->mi_params.tx_skip[0]) {
        // svt_av2_get_txb_blocks() reads the block's position and in-picture extent off xd, which on
        // entry still describes the last block MD tried. Recompute them as set_mi_row_col() does; the
        // rest of set_mi_row_col() is not needed here, as it only rebuilds neighbour pointers.
        MACROBLOCKD* xd       = &md_ctx->av2x->e_mbd;
        xd->mi                = cm->mi_params.mi_grid_base + get_mi_grid_idx(&cm->mi_params, mi_row, mi_col);
        xd->mi_row            = mi_row;
        xd->mi_col            = mi_col;
        xd->mb_to_top_edge    = -GET_MV_SUBPEL(mi_row * MI_SIZE);
        xd->mb_to_bottom_edge = GET_MV_SUBPEL((cm->mi_params.mi_rows - mi_size_high[blk_bsize] - mi_row) * MI_SIZE);
        xd->mb_to_left_edge   = -GET_MV_SUBPEL(mi_col * MI_SIZE);
        xd->mb_to_right_edge  = GET_MV_SUBPEL((cm->mi_params.mi_cols - mi_size_wide[blk_bsize] - mi_col) * MI_SIZE);
        xd->is_chroma_ref     = pc_tree->chroma_ref_info.is_chroma_ref;
        svt_aom_lr_set_block_txskip(cm, xd, dst_cu, mi_row, mi_col);
    }

    // MFMV Update
    // scs->mfmv_enabled is related to memory allocation.
    if (pcs->scs->mfmv_enabled && cm->seq_params.order_hint_info.enable_ref_frame_mvs && pcs->slice_type != I_SLICE &&
        svt_aom_pic_is_ref(pcs->ppcs) && !chroma_tree) {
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
                       PC_TREE* pc_tree, PARTITION_TREE* ptree, const PARTITION_TREE* ptree_luma, int mi_row,
                       int mi_col) {
    if (!pc_tree || mi_row >= pcs->ppcs->av1_cm->mi_rows || mi_col >= pcs->ppcs->av1_cm->mi_cols) {
        return;
    }

    const BLOCK_SIZE     bsize     = pc_tree->bsize;
    const PARTITION_TYPE partition = pc_tree->partition;

    ptree->partition              = partition;
    ptree->bsize                  = bsize;
    ptree->mi_row                 = mi_row;
    ptree->mi_col                 = mi_col;
    ptree->region_type            = pc_tree->region_type;
    ptree->chroma_ref_info        = pc_tree->chroma_ref_info;
    ptree->sb_root_partition_info = pc_tree->sb_root_partition_info;
    // Extended SDP:
    ptree->extended_sdp_allowed_flag = pc_tree->extended_sdp_allowed_flag;

    MACROBLOCKD* const xd      = &ctx->md_ctx->av2x->e_mbd;
    const BLOCK_SIZE   subsize = get_partition_subsize(bsize, partition);
    // SDP: the tree being encoded (set by the caller for the whole tree)
    assert(xd->tree_type == pc_tree->tree_type);
    const bool chroma_tree = pc_tree->tree_type == CHROMA_PART;
    // SDP chroma tree: above 64x64 the partition is shared with the luma tree
    const bool shared_node = chroma_tree && is_bsize_above_decoupled_thresh(bsize) && bsize > BLOCK_64X64;

    // Extended SDP :
    if (pc_tree->intra_region) {
        AV2_COMMON* const    cm     = pcs->ppcs->av2_cm;
        PC_TREE* const       luma   = pc_tree->region_luma;
        PC_TREE* const       chroma = pc_tree->region_chroma;
        const PARTITION_TYPE r_part = luma->partition;
        const BLOCK_SIZE     r_sub  = get_partition_subsize(bsize, r_part);
        assert(xd->tree_type == SHARED_PART && r_part != PARTITION_NONE);
        ptree->partition   = r_part;
        ptree->region_type = INTRA_REGION;
        if (pcs->cdf_ctrl.update_se) {
            xd->tile_ctx = &pcs->ec_ctx_array[ctx->sb_index];
            update_partition_stats(cm,
                                   xd,
                                   pc_tree->parent->region_type,
                                   /*allow_update_cdf=*/1,
                                   &cm->mi_params,
                                   NULL,
                                   &pc_tree->chroma_ref_info,
                                   r_part,
                                   mi_row,
                                   mi_col,
                                   bsize,
                                   /*ctx=*/0);
            update_cdf(xd->tile_ctx->region_type_cdf[get_intra_region_context(bsize)], INTRA_REGION, REGION_TYPES);
        }
        xd->tree_type = LUMA_PART;
        for (int i = 0; i < svt_aom_num_av2_partition_subblocks(r_part); ++i) {
            PC_TREE* child = luma->split[r_part][i];
            if (!child) {
                continue;
            }
            if (!ptree->sub_tree[i]) {
                ptree->sub_tree[i] = av2_alloc_ptree_node(ptree, i);
            }
            svt_aom_encode_sb(scs, pcs, ctx, sb_ptr, child, ptree->sub_tree[i], NULL, child->mi_row, child->mi_col);
        }
        xd->tree_type = CHROMA_PART;
        update_b(pcs, ctx, chroma->blk_data, &ptree->blk_data, chroma);
        xd->tree_type = SHARED_PART;
        update_ext_partition_context(xd, mi_row, mi_col, r_sub, bsize, r_part);
        return;
    }

    if (pcs->cdf_ctrl.update_se && is_partition_point(bsize) && !shared_node) {
        AV2_COMMON* const                 cm        = pcs->ppcs->av2_cm;
        const CommonModeInfoParams* const mi_params = &cm->mi_params;

        xd->tile_ctx = &pcs->ec_ctx_array[ctx->sb_index];
        update_partition_stats(cm,
                               xd,
                               (pc_tree->parent ? pc_tree->parent->region_type : INTRA_REGION),
                               /*allow_update_cdf=*/1,
                               mi_params,
                               ptree_luma,
                               &pc_tree->chroma_ref_info,
                               partition,
                               mi_row,
                               mi_col,
                               bsize,
                               /*ctx=*/0);
    }

    // Extended SDP: update CDF used for region_type signaling
    if (pcs->cdf_ctrl.update_se && !chroma_tree &&
        svt_av2_region_type_coded(pcs->ppcs->av2_cm,
                                  bsize == pcs->ppcs->av2_cm->sb_size,
                                  pc_tree->parent ? pc_tree->parent->region_type : INTRA_REGION,
                                  pc_tree->extended_sdp_allowed_flag,
                                  bsize,
                                  partition,
                                  mi_row,
                                  mi_col)) {
        xd->tile_ctx = &pcs->ec_ctx_array[ctx->sb_index];
        update_cdf(xd->tile_ctx->region_type_cdf[get_intra_region_context(bsize)], pc_tree->region_type, REGION_TYPES);
    }

    if (partition == PARTITION_NONE) {
        update_b(pcs, ctx, pc_tree->blk_data, &ptree->blk_data, pc_tree);
    } else {
        // SDP chroma tree: the children follow the luma children while the trees share the partitions
        const bool track_ptree_luma = chroma_tree &&
            is_luma_chroma_share_same_partition(CHROMA_PART, ptree_luma, bsize);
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
            svt_aom_encode_sb(scs,
                              pcs,
                              ctx,
                              sb_ptr,
                              child,
                              ptree->sub_tree[i],
                              track_ptree_luma ? ptree_luma->sub_tree[i] : NULL,
                              child->mi_row,
                              child->mi_col);
        }
    }

    // update partition context
    update_ext_partition_context(xd, mi_row, mi_col, subsize, bsize, partition);
}
