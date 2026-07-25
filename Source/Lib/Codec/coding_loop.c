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

static SvtErrorType ec_rtime_alloc_palette_info(EcBlkStruct* md_blk_arr_nsq) {
    SVT_MALLOC_ARRAY(md_blk_arr_nsq->palette_info, 1);
    SVT_MALLOC_ARRAY(md_blk_arr_nsq->palette_info->color_idx_map, MAX_PALETTE_SQUARE);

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
static void svt_aom_update_stats(PictureControlSet* pcs, BlkStruct* blk_ptr, int mi_row, int mi_col) {
    UNUSED(pcs);
    UNUSED(blk_ptr);
    UNUSED(mi_row);
    UNUSED(mi_col);
}

/*******************************************************************************
 * Updates the partition stats/CDF for the current block
 ******************************************************************************/
static void svt_aom_update_part_stats(PictureControlSet* pcs, const PartitionType partition, const BlockSize bsize,
                                      const uint16_t tile_idx, const uint32_t sb_index, const int mi_row,
                                      const int mi_col) {
    UNUSED(pcs);
    UNUSED(partition);
    UNUSED(bsize);
    UNUSED(tile_idx);
    UNUSED(sb_index);
    UNUSED(mi_row);
    UNUSED(mi_col);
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
            uint32_t round_origin_x = ROUND_UV(ctx->blk_org_x); // for Chroma blocks with size of 4
            uint32_t round_origin_y = ROUND_UV(ctx->blk_org_y); // for Chroma blocks with size of 4

            // Cr
            uint32_t  recon_cr_offset = ((round_origin_y >> 1) * recon_buffer->v_stride) + (round_origin_x >> 1);
            uint16_t* ep_recon_cr     = ((uint16_t*)(recon_buffer->v_buffer)) + recon_cr_offset;
            uint16_t* md_recon_cr     = (uint16_t*)(blk_ptr->recon_tmp->v_buffer);

            for (uint32_t i = 0; i < ctx->blk_geom->bheight_uv; i++) {
                svt_memcpy(ep_recon_cr + i * recon_buffer->v_stride,
                           md_recon_cr + i * blk_ptr->recon_tmp->v_stride,
                           ctx->blk_geom->bwidth_uv * sizeof(uint16_t));
            }

            // Cb
            uint32_t  recon_cb_offset = ((round_origin_y >> 1) * recon_buffer->u_stride) + (round_origin_x >> 1);
            uint16_t* ep_recon_cb     = ((uint16_t*)(recon_buffer->u_buffer)) + recon_cb_offset;
            uint16_t* md_recon_cb     = (uint16_t*)(blk_ptr->recon_tmp->u_buffer);

            for (uint32_t i = 0; i < ctx->blk_geom->bheight_uv; i++) {
                svt_memcpy(ep_recon_cb + i * recon_buffer->u_stride,
                           md_recon_cb + i * blk_ptr->recon_tmp->u_stride,
                           ctx->blk_geom->bwidth_uv * sizeof(uint16_t));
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
            uint32_t round_origin_x = ROUND_UV(ctx->blk_org_x); // for Chroma blocks with size of 4
            uint32_t round_origin_y = ROUND_UV(ctx->blk_org_y); // for Chroma blocks with size of 4

            // Cr
            uint32_t recon_cr_offset = ((round_origin_y >> 1) * recon_buffer->v_stride) + (round_origin_x >> 1);
            uint8_t* ep_recon_cr     = recon_buffer->v_buffer + recon_cr_offset;
            uint8_t* md_recon_cr     = blk_ptr->recon_tmp->v_buffer;

            for (uint32_t i = 0; i < ctx->blk_geom->bheight_uv; i++) {
                svt_memcpy(ep_recon_cr + i * recon_buffer->v_stride,
                           md_recon_cr + i * blk_ptr->recon_tmp->v_stride,
                           ctx->blk_geom->bwidth_uv * sizeof(uint8_t));
            }

            // Cb
            uint32_t recon_cb_offset = ((round_origin_y >> 1) * recon_buffer->u_stride) + (round_origin_x >> 1);
            uint8_t* ep_recon_cb     = recon_buffer->u_buffer + recon_cb_offset;
            uint8_t* md_recon_cb     = blk_ptr->recon_tmp->u_buffer;

            for (uint32_t i = 0; i < ctx->blk_geom->bheight_uv; i++) {
                svt_memcpy(ep_recon_cb + i * recon_buffer->u_stride,
                           md_recon_cb + i * blk_ptr->recon_tmp->u_stride,
                           ctx->blk_geom->bwidth_uv * sizeof(uint8_t));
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
    const uint8_t      tx_depth        = blk_ptr->block_mi.tx_depth;
    const uint8_t      txb_itr         = ctx->txb_itr;
    const uint8_t      uv_pass         = tx_depth && txb_itr ? 0 : 1; //NM: 128x128 exeption

    int32_t* ep_coeff = ((int32_t*)coeff_buffer_sb->y_buffer) + ctx->coded_area_sb_update;
    int32_t* md_coeff = ((int32_t*)blk_ptr->coeff_tmp->y_buffer) + blk_coded_area;

    if ((blk_ptr->y_has_coeff & (1 << txb_itr))) {
        const TxSize tx_size   = tx_depth_to_tx_size[tx_depth][blk_geom->bsize];
        const int    tx_width  = SV1_tx_size_wide[tx_size];
        const int    tx_height = SV1_tx_size_high[tx_size];
        svt_memcpy(ep_coeff, md_coeff, sizeof(int32_t) * tx_height * tx_width);
    }

    if (ctx->md_ctx->has_uv && uv_pass) {
        const TxSize tx_size_uv   = av1_get_max_uv_txsize(blk_geom->bsize, 1, 1);
        const int    tx_width_uv  = SV1_tx_size_wide[tx_size_uv];
        const int    tx_height_uv = SV1_tx_size_high[tx_size_uv];
        int32_t*     ep_coeff_cb  = ((int32_t*)coeff_buffer_sb->u_buffer) + ctx->coded_area_sb_uv_update;
        int32_t*     md_coeff_cb  = ((int32_t*)blk_ptr->coeff_tmp->u_buffer) + blk_coded_area_uv;

        if ((blk_ptr->u_has_coeff & (1 << txb_itr))) {
            svt_memcpy(ep_coeff_cb, md_coeff_cb, sizeof(int32_t) * tx_height_uv * tx_width_uv);
        }

        int32_t* ep_coeff_cr = ((int32_t*)coeff_buffer_sb->v_buffer) + ctx->coded_area_sb_uv_update;
        int32_t* md_coeff_cr = ((int32_t*)blk_ptr->coeff_tmp->v_buffer) + blk_coded_area_uv;

        if ((blk_ptr->v_has_coeff & (1 << txb_itr))) {
            svt_memcpy(ep_coeff_cr, md_coeff_cr, sizeof(int32_t) * tx_height_uv * tx_width_uv);
        }
    }
}

// Perform CDF update (MD feature) for coeff-related CDFs
void update_coeff_cdf(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr) {
    ModeDecisionContext* md_ctx          = ctx->md_ctx;
    const BlockGeom*     blk_geom        = ctx->blk_geom;
    PictureBufferDesc*   coeff_buffer_sb = pcs->ppcs->enc_dec_ptr->quantized_coeff[ctx->sb_index];
    const uint8_t        tx_depth        = blk_ptr->block_mi.tx_depth;
    const uint8_t        txb_itr         = ctx->txb_itr;
    const uint8_t        uv_pass         = tx_depth && ctx->txb_itr ? 0 : 1; //NM: 128x128 exeption
    const uint16_t       tile_idx        = ctx->tile_index;
    const int            is_inter        = SV1_is_inter_block(&blk_ptr->block_mi);
    const TxSize         tx_size         = tx_depth_to_tx_size[tx_depth][blk_geom->bsize];
    const int            tx_width        = SV1_tx_size_wide[tx_size];
    const int            tx_height       = SV1_tx_size_high[tx_size];
    const TxSize         tx_size_uv      = av1_get_max_uv_txsize(blk_geom->bsize, 1, 1);
    const int            tx_width_uv     = SV1_tx_size_wide[tx_size_uv];
    const int            tx_height_uv    = SV1_tx_size_high[tx_size_uv];
    const uint16_t       txb_origin_x    = ctx->blk_org_x + tx_org[blk_geom->bsize][is_inter][tx_depth][txb_itr].x;
    const uint16_t       txb_origin_y    = ctx->blk_org_y + tx_org[blk_geom->bsize][is_inter][tx_depth][txb_itr].y;

    md_ctx->luma_txb_skip_context = 0;
    md_ctx->luma_dc_sign_context  = 0;
    svt_aom_get_txb_ctx(pcs,
                        COMPONENT_LUMA,
                        pcs->ep_luma_dc_sign_level_coeff_na_update[tile_idx],
                        txb_origin_x,
                        txb_origin_y,
                        blk_geom->bsize,
                        tx_size,
                        &md_ctx->luma_txb_skip_context,
                        &md_ctx->luma_dc_sign_context);

    if (md_ctx->has_uv && uv_pass) {
        md_ctx->cb_txb_skip_context = 0;
        md_ctx->cb_dc_sign_context  = 0;
        svt_aom_get_txb_ctx(pcs,
                            COMPONENT_CHROMA,
                            pcs->ep_cb_dc_sign_level_coeff_na_update[tile_idx],
                            ROUND_UV(txb_origin_x) >> 1,
                            ROUND_UV(txb_origin_y) >> 1,
                            blk_geom->bsize_uv,
                            tx_size_uv,
                            &md_ctx->cb_txb_skip_context,
                            &md_ctx->cb_dc_sign_context);

        md_ctx->cr_txb_skip_context = 0;
        md_ctx->cr_dc_sign_context  = 0;
        svt_aom_get_txb_ctx(pcs,
                            COMPONENT_CHROMA,
                            pcs->ep_cr_dc_sign_level_coeff_na_update[tile_idx],
                            ROUND_UV(txb_origin_x) >> 1,
                            ROUND_UV(txb_origin_y) >> 1,
                            blk_geom->bsize_uv,
                            tx_size_uv,
                            &md_ctx->cr_txb_skip_context,
                            &md_ctx->cr_dc_sign_context);
    }

    ModeDecisionCandidateBuffer** cand_bf_ptr_array_base = md_ctx->cand_bf_ptr_array;
    ModeDecisionCandidateBuffer** cand_bf_ptr_array      = &(cand_bf_ptr_array_base[0]);
    ModeDecisionCandidateBuffer*  cand_bf;

    // Set the Candidate Buffer
    cand_bf = cand_bf_ptr_array[0];
    // Rate estimation function uses the values from CandidatePtr. The right values are copied from blk_ptr to CandidatePtr
    cand_bf->cand->block_mi.mode = blk_ptr->block_mi.mode;
    if (blk_ptr->block_has_coeff) {
        uint64_t y_txb_coeff_bits;
        uint64_t cb_txb_coeff_bits;
        uint64_t cr_txb_coeff_bits;
        svt_aom_txb_estimate_coeff_bits(md_ctx,
                                        1, //allow_update_cdf,
                                        &pcs->ec_ctx_array[ctx->sb_index],
                                        pcs,
                                        cand_bf,
                                        ctx->coded_area_sb_update,
                                        ctx->coded_area_sb_uv_update,
                                        coeff_buffer_sb,
                                        blk_ptr->eob.y[txb_itr],
                                        blk_ptr->eob.u[txb_itr],
                                        blk_ptr->eob.v[txb_itr],
                                        &y_txb_coeff_bits,
                                        &cb_txb_coeff_bits,
                                        &cr_txb_coeff_bits,
                                        tx_size,
                                        tx_size_uv,
                                        blk_ptr->tx_type[txb_itr],
                                        blk_ptr->tx_type_uv,
                                        (md_ctx->has_uv && uv_pass) ? COMPONENT_ALL : COMPONENT_LUMA);
    }

    // Update the luma DC Sign Level Coeff Neighbor Array
    uint8_t dc_sign_level_coeff = (uint8_t)blk_ptr->quant_dc.y[txb_itr];

    svt_aom_neighbor_array_unit_mode_write(pcs->ep_luma_dc_sign_level_coeff_na_update[tile_idx],
                                           (uint8_t*)&dc_sign_level_coeff,
                                           txb_origin_x,
                                           txb_origin_y,
                                           tx_width,
                                           tx_height,
                                           NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);

    // Update the Cb DC Sign Level Coeff Neighbor Array
    if (md_ctx->has_uv && uv_pass) {
        dc_sign_level_coeff = (uint8_t)blk_ptr->quant_dc.u[txb_itr];

        svt_aom_neighbor_array_unit_mode_write(pcs->ep_cb_dc_sign_level_coeff_na_update[tile_idx],
                                               (uint8_t*)&dc_sign_level_coeff,
                                               ROUND_UV(txb_origin_x) >> 1,
                                               ROUND_UV(txb_origin_y) >> 1,
                                               tx_width_uv,
                                               tx_height_uv,
                                               NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);

        // Update the Cr DC Sign Level Coeff Neighbor Array
        dc_sign_level_coeff = (uint8_t)blk_ptr->quant_dc.v[txb_itr];

        svt_aom_neighbor_array_unit_mode_write(pcs->ep_cr_dc_sign_level_coeff_na_update[tile_idx],
                                               (uint8_t*)&dc_sign_level_coeff,
                                               ROUND_UV(txb_origin_x) >> 1,
                                               ROUND_UV(txb_origin_y) >> 1,
                                               tx_width_uv,
                                               tx_height_uv,
                                               NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);
    }
}

// Update encode-related data for the passed block
// expects ctx->blk_geom, ctx->blk_ptr, ctx->blk_org_x, ctx->blk_org_y to be set
static void update_b(PictureControlSet* pcs, EncDecContext* ctx, BlkStruct* blk_ptr, EcBlkStruct** output_blk_ptr,
                     const int mi_row, const int mi_col, const BlockSize blk_bsize) {
    ModeDecisionContext* md_ctx = ctx->md_ctx;
    ctx->blk_geom = md_ctx->blk_geom = get_blk_geom_mds(pcs->scs->blk_geom_mds, blk_bsize);
    ctx->blk_ptr = md_ctx->blk_ptr = blk_ptr;
    ctx->blk_org_x = md_ctx->blk_org_x = mi_col << MI_SIZE_LOG2;
    ctx->blk_org_y = md_ctx->blk_org_y = mi_row << MI_SIZE_LOG2;
    md_ctx->has_uv                     = is_chroma_reference(mi_row, mi_col, md_ctx->blk_geom->bsize, 1, 1);

    const BlockGeom* blk_geom = ctx->blk_geom;
    SuperBlock*      sb_ptr   = md_ctx->sb_ptr;
    int              sb_index = ctx->sb_index;
    const uint16_t   tile_idx = ctx->tile_index;
    AV2_COMMON*      cm       = pcs->ppcs->av2_cm;

    if (!pcs->scs->allintra) {
        if (is_intra_mode(blk_ptr->block_mi.mode)) {
            ctx->tot_intra_coded_area += blk_geom->bwidth * blk_geom->bheight;
            pcs->sb_intra[sb_index] = 1;
        } else {
            if (pcs->ppcs->frm_hdr.allow_high_precision_mv) {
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
    svt_block_on_mutex(pcs->ppcs->pcs_total_rate_mutex);
    pcs->ppcs->pcs_total_rate += blk_ptr->total_rate;
    svt_release_mutex(pcs->ppcs->pcs_total_rate_mutex);

    // If needed, copy recon and qcoeffs from MD buffers to EC buffers and update coeff-related CDFs
    if (pcs->cdf_ctrl.update_coef || (md_ctx->bypass_encdec && !(md_ctx->fixed_partition))) {
        if (md_ctx->bypass_encdec && !(md_ctx->fixed_partition) &&
            !(pcs->ppcs->av2_cm->seq_params.enable_cfl_intra || pcs->ppcs->av2_cm->seq_params.enable_mhccp)) {
            copy_recon(pcs, md_ctx, blk_ptr);
        }

        // Initialize the Transform Loop
        const uint8_t  tx_depth          = blk_ptr->block_mi.tx_depth;
        const uint16_t txb_count         = tx_blocks_per_depth[blk_geom->bsize][tx_depth];
        const TxSize   tx_size           = tx_depth_to_tx_size[tx_depth][blk_geom->bsize];
        const int      tx_width          = SV1_tx_size_wide[tx_size];
        const int      tx_height         = SV1_tx_size_high[tx_size];
        const TxSize   tx_size_uv        = av1_get_max_uv_txsize(blk_geom->bsize, 1, 1);
        const int      tx_width_uv       = SV1_tx_size_wide[tx_size_uv];
        const int      tx_height_uv      = SV1_tx_size_high[tx_size_uv];
        uint32_t       blk_coded_area    = 0;
        uint32_t       blk_coded_area_uv = 0;
        for (ctx->txb_itr = 0; ctx->txb_itr < txb_count; ctx->txb_itr++) {
            const uint8_t uv_pass = tx_depth && ctx->txb_itr ? 0 : 1; //NM: 128x128 exeption

            // Copy quantized coeffs to EncDec buffers if EncDec was bypassed; if pred depth only was used
            // and NSQ is OFF data was copied directly to EncDec buffers in MD
            if (md_ctx->bypass_encdec && !(md_ctx->fixed_partition)) {
                copy_qcoeffs(pcs, ctx, blk_ptr, blk_coded_area, blk_coded_area_uv);
            }

            // Perform CDF update (MD feature) if enabled
            if (pcs->cdf_ctrl.update_coef) {
                update_coeff_cdf(pcs, ctx, blk_ptr);
            }

            blk_coded_area += tx_width * tx_height;
            ctx->coded_area_sb_update += tx_width * tx_height;

            if (md_ctx->has_uv && uv_pass) {
                blk_coded_area_uv += tx_width_uv * tx_height_uv;
                ctx->coded_area_sb_uv_update += tx_width_uv * tx_height_uv;
            }
        }
    }
    if (!md_ctx->bypass_encdec) {
        md_ctx->blk_org_x = ctx->blk_org_x;
        md_ctx->blk_org_y = ctx->blk_org_y;
        md_ctx->blk_geom  = ctx->blk_geom;
        svt_aom_update_mi_map_enc_dec(blk_ptr, md_ctx, pcs);
    }
    if (pcs->cdf_ctrl.update_se) {
        // Update the partition Neighbor Array
        PartitionContext partition;
        partition.above = SV1_partition_context_lookup[blk_geom->bsize].above;
        partition.left  = SV1_partition_context_lookup[blk_geom->bsize].left;

        svt_aom_neighbor_array_unit_mode_write(pcs->ep_partition_context_na[tile_idx],
                                               (uint8_t*)&partition,
                                               ctx->blk_org_x,
                                               ctx->blk_org_y,
                                               blk_geom->bwidth,
                                               blk_geom->bheight,
                                               NEIGHBOR_ARRAY_UNIT_TOP_AND_LEFT_ONLY_MASK);

        // Update the CDFs based on the current block
        blk_ptr->av1xd->tile_ctx           = &pcs->ec_ctx_array[sb_index];
        uint32_t txfm_context_left_index   = get_neighbor_array_unit_left_index(pcs->ep_txfm_context_na[tile_idx],
                                                                              ctx->blk_org_y);
        uint32_t txfm_context_above_index  = get_neighbor_array_unit_top_index(pcs->ep_txfm_context_na[tile_idx],
                                                                              ctx->blk_org_x);
        blk_ptr->av1xd->above_txfm_context = (TXFM_CONTEXT*)&(
            pcs->ep_txfm_context_na[tile_idx]->top_array[txfm_context_above_index]);
        blk_ptr->av1xd->left_txfm_context = (TXFM_CONTEXT*)&(
            pcs->ep_txfm_context_na[tile_idx]->left_array[txfm_context_left_index]);
        svt_aom_tx_size_bits(pcs,
                             ctx->blk_ptr->segment_id,
                             md_ctx->md_rate_est_ctx,
                             blk_ptr->av1xd,
                             blk_ptr->av1xd->mi[0],
                             tx_depth_to_tx_size[blk_ptr->block_mi.tx_depth][blk_geom->bsize],
                             pcs->ppcs->frm_hdr.tx_mode,
                             blk_geom->bsize,
                             !blk_ptr->block_has_coeff,
                             &pcs->ec_ctx_array[sb_index],
                             1 /*allow_update_cdf*/);
        svt_aom_update_stats(pcs, blk_ptr, ctx->blk_org_y >> MI_SIZE_LOG2, ctx->blk_org_x >> MI_SIZE_LOG2);
    }

    // Copy final symbols and mode info from MD array to SB ptr
    // Data will be overwritten each iteration, so copying is useful. Data is updated at EntropyCoding.
    sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt].av1xd = NULL;
    // ENCDEC palette info buffer
    {
        if (svt_av2_allow_palette(pcs->ppcs->palette_level, blk_geom->bsize)) {
            ec_rtime_alloc_palette_info(&sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt]);
        } else {
            sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt].palette_info = NULL;
        }
    }
    BlkStruct*   src_cu = blk_ptr;
    EcBlkStruct* dst_cu = &sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt];
    *output_blk_ptr     = &sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt];
    svt_aom_move_blk_data(pcs, ctx, src_cu, dst_cu);
    sb_ptr->final_blk_arr[sb_ptr->final_blk_cnt++].av1xd = sb_ptr->av1xd;

    // Loop-restoration tx-skip map: set this block's per-4x4 flags
    if (pcs->ppcs->enable_restoration && cm->mi_params.tx_skip[0]) {
        svt_aom_lr_set_block_txskip(cm, dst_cu, ctx->blk_org_y >> MI_SIZE_LOG2, ctx->blk_org_x >> MI_SIZE_LOG2);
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
        //if (enable_refined_mvs_in_tmvp(cm, xd, mi)) {
        //    av2_copy_frame_refined_mvs(cm, xd, mi, mi_row, mi_col, x_inside_boundary,
        //        y_inside_boundary);
        //}
        //else {
        av2_copy_frame_mvs(cm, xd, mi, mi_row, mi_col, x_inside_boundary, y_inside_boundary);
        //}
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
// Returns the BlockSize of the nsi'th block within the given shape of a bsize parent, without
// needing the (unused here) mi_row/mi_col offset also computed by partition_mi_offset.
static INLINE BlockSize get_part_child_bsize(const BlockSize bsize, const Part shape, const unsigned int nsi) {
    int mi_row = 0, mi_col = 0;
    return partition_mi_offset(bsize, shape, nsi, &mi_row, &mi_col);
}

void svt_aom_encode_sb(SequenceControlSet* scs, PictureControlSet* pcs, EncDecContext* ctx, SuperBlock* sb_ptr,
                       PC_TREE* pc_tree, PARTITION_TREE* ptree, int mi_row, int mi_col) {
    if (mi_row >= pcs->ppcs->av1_cm->mi_rows || mi_col >= pcs->ppcs->av1_cm->mi_cols) {
        return;
    }

    const BlockSize bsize = pc_tree->bsize;
    assert(bsize < SV1_BLOCK_SIZES_ALL);
    const int           hbs          = SV1_mi_size_wide[bsize] >> 1;
    const PartitionType partition    = pc_tree->partition;
    const int           quarter_step = SV1_mi_size_wide[bsize] >> 2;

    ptree->partition1  = partition;
    ptree->partition   = partition == SV1_PARTITION_SPLIT ? PARTITION_SPLIT
          : partition == SV1_PARTITION_NONE               ? PARTITION_NONE
                                                          : partition;
    ptree->bsize       = bsize;
    ptree->mi_row      = mi_row;
    ptree->mi_col      = mi_col;
    ctx->md_ctx->shape = from_part_to_shape[partition];
    if (pcs->cdf_ctrl.update_se) {
        // Update the partition stats
        svt_aom_update_part_stats(pcs, partition, bsize, ctx->tile_index, ctx->sb_index, mi_row, mi_col);
    }

    switch (partition) {
    case SV1_PARTITION_NONE:
        update_b(pcs, ctx, pc_tree->block_data[PART_N][0], &ptree->blk_data[0], mi_row, mi_col, bsize);
        break;
    case SV1_PARTITION_HORZ:
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_H][0],
                 &ptree->blk_data[0],
                 mi_row,
                 mi_col,
                 get_part_child_bsize(bsize, PART_H, 0));
        if (mi_row + hbs < pcs->ppcs->av1_cm->mi_rows) {
            update_b(pcs,
                     ctx,
                     pc_tree->block_data[PART_H][1],
                     &ptree->blk_data[1],
                     mi_row + hbs,
                     mi_col,
                     get_part_child_bsize(bsize, PART_H, 1));
        }
        break;
    case SV1_PARTITION_VERT:
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_V][0],
                 &ptree->blk_data[0],
                 mi_row,
                 mi_col,
                 get_part_child_bsize(bsize, PART_V, 0));
        if (mi_col + hbs < pcs->ppcs->av1_cm->mi_cols) {
            update_b(pcs,
                     ctx,
                     pc_tree->block_data[PART_V][1],
                     &ptree->blk_data[1],
                     mi_row,
                     mi_col + hbs,
                     get_part_child_bsize(bsize, PART_V, 1));
        }
        break;
    case SV1_PARTITION_SPLIT:
        for (int i = 0; i < SUB_PARTITIONS_SPLIT; ++i) {
            const int x_idx = (i & 1) * hbs;
            const int y_idx = (i >> 1) * hbs;
            if (mi_row + y_idx >= pcs->ppcs->av1_cm->mi_rows || mi_col + x_idx >= pcs->ppcs->av1_cm->mi_cols) {
                continue;
            }
            // Allocate the child ptree node on the fly, the first time it's needed.
            if (!ptree->sub_tree[i]) {
                ptree->sub_tree[i] = av2_alloc_ptree_node(ptree, i);
            }
            svt_aom_encode_sb(
                scs, pcs, ctx, sb_ptr, pc_tree->split[i], ptree->sub_tree[i], mi_row + y_idx, mi_col + x_idx);
        }
        break;
    case SV1_PARTITION_HORZ_A:
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_HA][0],
                 &ptree->blk_data[0],
                 mi_row,
                 mi_col,
                 get_part_child_bsize(bsize, PART_HA, 0));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_HA][1],
                 &ptree->blk_data[1],
                 mi_row,
                 mi_col + hbs,
                 get_part_child_bsize(bsize, PART_HA, 1));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_HA][2],
                 &ptree->blk_data[2],
                 mi_row + hbs,
                 mi_col,
                 get_part_child_bsize(bsize, PART_HA, 2));
        break;
    case SV1_PARTITION_HORZ_B:
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_HB][0],
                 &ptree->blk_data[0],
                 mi_row,
                 mi_col,
                 get_part_child_bsize(bsize, PART_HB, 0));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_HB][1],
                 &ptree->blk_data[1],
                 mi_row + hbs,
                 mi_col,
                 get_part_child_bsize(bsize, PART_HB, 1));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_HB][2],
                 &ptree->blk_data[2],
                 mi_row + hbs,
                 mi_col + hbs,
                 get_part_child_bsize(bsize, PART_HB, 2));
        break;
    case SV1_PARTITION_VERT_A:
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_VA][0],
                 &ptree->blk_data[0],
                 mi_row,
                 mi_col,
                 get_part_child_bsize(bsize, PART_VA, 0));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_VA][1],
                 &ptree->blk_data[1],
                 mi_row + hbs,
                 mi_col,
                 get_part_child_bsize(bsize, PART_VA, 1));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_VA][2],
                 &ptree->blk_data[2],
                 mi_row,
                 mi_col + hbs,
                 get_part_child_bsize(bsize, PART_VA, 2));
        break;
    case SV1_PARTITION_VERT_B:
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_VB][0],
                 &ptree->blk_data[0],
                 mi_row,
                 mi_col,
                 get_part_child_bsize(bsize, PART_VB, 0));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_VB][1],
                 &ptree->blk_data[1],
                 mi_row,
                 mi_col + hbs,
                 get_part_child_bsize(bsize, PART_VB, 1));
        update_b(pcs,
                 ctx,
                 pc_tree->block_data[PART_VB][2],
                 &ptree->blk_data[2],
                 mi_row + hbs,
                 mi_col + hbs,
                 get_part_child_bsize(bsize, PART_VB, 2));
        break;
    case SV1_PARTITION_HORZ_4:
        for (int i = 0; i < SUB_PARTITIONS_PART4; ++i) {
            int this_mi_row = mi_row + i * quarter_step;
            if (i > 0 && this_mi_row >= pcs->ppcs->av1_cm->mi_rows) {
                // Only the last block is able to be outside the picture boundary. If one of the first
                // 3 blocks is outside the boundary, H4 is not a valid partition (see AV1 spec 5.11.4)
                assert(i == 3);
                break;
            }
            update_b(pcs,
                     ctx,
                     pc_tree->block_data[PART_H4][i],
                     &ptree->blk_data[i],
                     this_mi_row,
                     mi_col,
                     get_part_child_bsize(bsize, PART_H4, i));
        }
        break;
    case SV1_PARTITION_VERT_4:
        for (int i = 0; i < SUB_PARTITIONS_PART4; ++i) {
            int this_mi_col = mi_col + i * quarter_step;
            if (i > 0 && this_mi_col >= pcs->ppcs->av1_cm->mi_cols) {
                // Only the last block is able to be outside the picture boundary. If one of the first
                // 3 blocks is outside the boundary, H4 is not a valid partition (see AV1 spec 5.11.4)
                assert(i == 3);
                break;
            }
            update_b(pcs,
                     ctx,
                     pc_tree->block_data[PART_V4][i],
                     &ptree->blk_data[i],
                     mi_row,
                     this_mi_col,
                     get_part_child_bsize(bsize, PART_V4, i));
        }
        break;
    default:
        assert(0 && "Invalid partition type.");
        break;
    }
}
