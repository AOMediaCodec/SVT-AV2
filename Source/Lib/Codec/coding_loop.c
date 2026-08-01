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
#include "avm_compat/av2/common/av2_common_int.h"
#include "entropy_coding.h"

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
static PC_TREE_AV2* alloc_pc_tree_av2_node(void) {
    PC_TREE_AV2* node = NULL;
    SVT_NO_THROW_CALLOC(node, 1, sizeof(*node));
    return node;
}

void svt_aom_free_pc_tree_av2(PC_TREE_AV2* tree) {
    if (!tree) {
        return;
    }
    for (int i = 0; i < 4; ++i) {
        svt_aom_free_pc_tree_av2(tree->split[i]);
        tree->split[i] = NULL;
    }
    SVT_FREE(tree);
}

// ---------------------------------------------------------------------------
// AV1->AV2 PC_TREE conversion
//
// Mirrors the (now-retired) copy_ptree_av1_to_av2 (previously in ec_process.c), but builds an
// AV2-shaped PC_TREE_AV2 (with BlkStruct* leaves, pre-encode) directly from MD's AV1-shaped
// PC_TREE, instead of converting the PARTITION_TREE that svt_aom_encode_sb produces after the
// fact. AV2 only allows PARTITION_SPLIT for BLOCK_128X128 and BLOCK_256X256; for smaller block
// sizes where MD chose SV1_PARTITION_SPLIT, this decomposes the node into PARTITION_HORZ with two
// PARTITION_VERT children (or vice versa), matching write_partition()'s own forced-partition
// derivation so the two stay in lockstep.
//
// own_region_type/own_is_chroma_ref are this node's own resulting values (assigned to the
// returned node, and inherited unchanged by any synthetic nodes built inline within this same
// call). parent_region_type is only used for this node's own legality derivation (which decides
// how to decompose SPLIT) and mirrors the parent's own_region_type. Real recursion into a
// SV1_PARTITION_SPLIT child resets that child's own values to (INTRA_REGION, false), exactly as
// the never-explicitly-set (calloc-defaulted) fields of a deeper AV1 PARTITION_TREE node used to
// evaluate - preserving bit-identical legality derivation downstream in write_partition().
static PC_TREE_AV2* convert_pc_tree_av1_to_av2(const PC_TREE* src, BLOCK_SIZE bsize, const AV2_COMMON* av2cm,
                                               REGION_TYPE own_region_type, bool own_is_chroma_ref,
                                               REGION_TYPE parent_region_type) {
    if (!src || src->mi_row >= av2cm->mi_params.mi_rows || src->mi_col >= av2cm->mi_params.mi_cols) {
        return NULL;
    }

    PC_TREE_AV2* dst = alloc_pc_tree_av2_node();
    dst->bsize         = bsize;
    dst->mi_row        = src->mi_row;
    dst->mi_col        = src->mi_col;
    dst->region_type   = own_region_type;
    dst->is_chroma_ref = own_is_chroma_ref;

    const PartitionType av1_partition = src->partition;

    PARTITION_TYPE derived_partition = PARTITION_INVALID;
    {
        const int ssx     = av2cm->seq_params.subsampling_x;
        const int ssy     = av2cm->seq_params.subsampling_y;
        derived_partition = av2_get_normative_forced_partition_type(
            &av2cm->mi_params, SHARED_PART, ssx, ssy, src->mi_row, src->mi_col, bsize, NULL);

        bool                   partition_allowed[ALL_PARTITION_TYPES];
        const CHROMA_REF_INFO cri = {.is_chroma_ref = own_is_chroma_ref};
        init_allowed_partitions_for_signaling(partition_allowed,
                                              av2cm,
                                              SHARED_PART,
                                              parent_region_type,
                                              src->mi_row,
                                              src->mi_col,
                                              ssx,
                                              ssy,
                                              bsize,
                                              &cri);
        if (!(derived_partition != PARTITION_INVALID && partition_allowed[derived_partition])) {
            derived_partition = only_allowed_partition(partition_allowed);
        }
    }

    if (av1_partition == SV1_PARTITION_SPLIT &&
        (!is_square_split_eligible(bsize, bsize) || derived_partition == PARTITION_HORZ ||
         derived_partition == PARTITION_VERT)) {
        // Convert PARTITION_SPLIT into a two-stage HORZ/VERT decomposition when:
        //  1) PARTITION_SPLIT is not AV2-legal for this bsize, or
        //  2) write_partition() would derive a forced HORZ/VERT at this node.
        //
        // Original PARTITION_SPLIT children layout:
        //   split[0]=TL  split[1]=TR
        //   split[2]=BL  split[3]=BR
        const bool use_vert_first = (derived_partition == PARTITION_VERT);

        if (use_vert_first) {
            //   dst (PARTITION_VERT, bsize)
            //   ├── left_horz  (PARTITION_HORZ, vert_subsize) → TL, BL
            //   └── right_horz (PARTITION_HORZ, vert_subsize) → TR, BR
            dst->partition = PARTITION_VERT;

            const BLOCK_SIZE vert_subsize = get_partition_subsize(bsize, PARTITION_VERT);
            const BLOCK_SIZE horz_subsize = get_partition_subsize(vert_subsize, PARTITION_HORZ);
            const int        hbs_w        = mi_size_wide[bsize] / 2;
            assert(av2_to_av1_bsize[vert_subsize] != SV1_BLOCK_INVALID);

            PC_TREE_AV2* left_horz   = alloc_pc_tree_av2_node();
            left_horz->partition     = PARTITION_HORZ;
            left_horz->mi_row        = src->mi_row;
            left_horz->mi_col        = src->mi_col;
            left_horz->bsize         = vert_subsize;
            left_horz->region_type   = own_region_type;
            left_horz->is_chroma_ref = own_is_chroma_ref;

            PC_TREE_AV2* right_horz   = alloc_pc_tree_av2_node();
            right_horz->partition     = PARTITION_HORZ;
            right_horz->mi_row        = src->mi_row;
            right_horz->mi_col        = src->mi_col + hbs_w;
            right_horz->bsize         = vert_subsize;
            right_horz->region_type   = own_region_type;
            right_horz->is_chroma_ref = own_is_chroma_ref;

            dst->split[0] = left_horz;
            dst->split[1] = right_horz;

            left_horz->split[0] = convert_pc_tree_av1_to_av2(
                src->split[0], horz_subsize, av2cm, INTRA_REGION, false, own_region_type);
            left_horz->split[1] = convert_pc_tree_av1_to_av2(
                src->split[2], horz_subsize, av2cm, INTRA_REGION, false, own_region_type);
            right_horz->split[0] = convert_pc_tree_av1_to_av2(
                src->split[1], horz_subsize, av2cm, INTRA_REGION, false, own_region_type);
            right_horz->split[1] = convert_pc_tree_av1_to_av2(
                src->split[3], horz_subsize, av2cm, INTRA_REGION, false, own_region_type);
        } else {
            //   dst (PARTITION_HORZ, bsize)
            //   ├── top_vert (PARTITION_VERT, horz_subsize)  → TL, TR
            //   └── bot_vert (PARTITION_VERT, horz_subsize)  → BL, BR
            dst->partition = PARTITION_HORZ;

            const BLOCK_SIZE horz_subsize = get_partition_subsize(bsize, PARTITION_HORZ);
            const BLOCK_SIZE vert_subsize = get_partition_subsize(horz_subsize, PARTITION_VERT);
            const int        hbs_h        = mi_size_high[bsize] / 2;
            assert(av2_to_av1_bsize[horz_subsize] != SV1_BLOCK_INVALID);

            PC_TREE_AV2* top_vert   = alloc_pc_tree_av2_node();
            top_vert->partition     = PARTITION_VERT;
            top_vert->mi_row        = src->mi_row;
            top_vert->mi_col        = src->mi_col;
            top_vert->bsize         = horz_subsize;
            top_vert->region_type   = own_region_type;
            top_vert->is_chroma_ref = own_is_chroma_ref;

            PC_TREE_AV2* bot_vert   = alloc_pc_tree_av2_node();
            bot_vert->partition     = PARTITION_VERT;
            bot_vert->mi_row        = src->mi_row + hbs_h;
            bot_vert->mi_col        = src->mi_col;
            bot_vert->bsize         = horz_subsize;
            bot_vert->region_type   = own_region_type;
            bot_vert->is_chroma_ref = own_is_chroma_ref;

            dst->split[0] = top_vert;
            dst->split[1] = bot_vert;

            top_vert->split[0] = convert_pc_tree_av1_to_av2(
                src->split[0], vert_subsize, av2cm, INTRA_REGION, false, own_region_type);
            top_vert->split[1] = convert_pc_tree_av1_to_av2(
                src->split[1], vert_subsize, av2cm, INTRA_REGION, false, own_region_type);
            bot_vert->split[0] = convert_pc_tree_av1_to_av2(
                src->split[2], vert_subsize, av2cm, INTRA_REGION, false, own_region_type);
            bot_vert->split[1] = convert_pc_tree_av1_to_av2(
                src->split[3], vert_subsize, av2cm, INTRA_REGION, false, own_region_type);
        }
    } else if (av1_partition == SV1_PARTITION_SPLIT) {
        // PARTITION_SPLIT is valid in AV2 for this bsize; recurse into all 4 children.
        dst->partition                     = PARTITION_SPLIT;
        const BLOCK_SIZE child_bsize_split = get_partition_subsize(bsize, PARTITION_SPLIT);
        for (int i = 0; i < 4; ++i) {
            if (src->split[i]) {
                dst->split[i] = convert_pc_tree_av1_to_av2(
                    src->split[i], child_bsize_split, av2cm, INTRA_REGION, false, own_region_type);
            }
        }
    } else if (av1_partition == SV1_PARTITION_HORZ) {
        // SVT HORZ partition: two vertically-stacked sub-blocks (top / bottom), each a leaf.
        const BLOCK_SIZE horz_subsize = get_partition_subsize(bsize, PARTITION_HORZ);
        const int        hbs_h        = mi_size_high[bsize] / 2;
        assert(av2_to_av1_bsize[horz_subsize] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_HORZ;

        PC_TREE_AV2* top   = alloc_pc_tree_av2_node();
        top->partition     = PARTITION_NONE;
        top->bsize         = horz_subsize;
        top->mi_row        = src->mi_row;
        top->mi_col        = src->mi_col;
        top->blk_data      = src->block_data[PART_H][0];
        top->region_type   = own_region_type;
        top->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]      = top;

        PC_TREE_AV2* bot   = alloc_pc_tree_av2_node();
        bot->partition     = PARTITION_NONE;
        bot->bsize         = horz_subsize;
        bot->mi_row        = src->mi_row + hbs_h;
        bot->mi_col        = src->mi_col;
        bot->blk_data      = src->block_data[PART_H][1];
        bot->region_type   = own_region_type;
        bot->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]      = bot;
    } else if (av1_partition == SV1_PARTITION_VERT) {
        // SVT VERT partition: two horizontally-adjacent sub-blocks (left / right), each a leaf.
        const BLOCK_SIZE vert_subsize = get_partition_subsize(bsize, PARTITION_VERT);
        const int        hbs_w        = mi_size_wide[bsize] / 2;
        assert(av2_to_av1_bsize[vert_subsize] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_VERT;

        PC_TREE_AV2* left   = alloc_pc_tree_av2_node();
        left->partition     = PARTITION_NONE;
        left->bsize         = vert_subsize;
        left->mi_row        = src->mi_row;
        left->mi_col        = src->mi_col;
        left->blk_data      = src->block_data[PART_V][0];
        left->region_type   = own_region_type;
        left->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]       = left;

        PC_TREE_AV2* right   = alloc_pc_tree_av2_node();
        right->partition     = PARTITION_NONE;
        right->bsize         = vert_subsize;
        right->mi_row        = src->mi_row;
        right->mi_col        = src->mi_col + hbs_w;
        right->blk_data      = src->block_data[PART_V][1];
        right->region_type   = own_region_type;
        right->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]        = right;
    } else if (av1_partition == SV1_PARTITION_HORZ_A) {
        // HORZ_A: top row contains two small sub-blocks (TL, TR); bottom row is one wide sub-block.
        //   block_data[0] = TL  at (mi_row,         mi_col)
        //   block_data[1] = TR  at (mi_row,         mi_col + hbs_w)
        //   block_data[2] = BOT at (mi_row + hbs_h, mi_col)
        const BLOCK_SIZE ha_horz_sub = get_partition_subsize(bsize, PARTITION_HORZ);
        const BLOCK_SIZE ha_vert_sub = get_partition_subsize(ha_horz_sub, PARTITION_VERT);
        const int        ha_hbs_h    = mi_size_high[bsize] / 2;
        const int        ha_hbs_w    = mi_size_wide[bsize] / 2;
        assert(av2_to_av1_bsize[ha_horz_sub] != SV1_BLOCK_INVALID);
        assert(av2_to_av1_bsize[ha_vert_sub] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_HORZ;

        PC_TREE_AV2* ha_top   = alloc_pc_tree_av2_node();
        ha_top->partition     = PARTITION_VERT;
        ha_top->bsize         = ha_horz_sub;
        ha_top->mi_row        = src->mi_row;
        ha_top->mi_col        = src->mi_col;
        ha_top->region_type   = own_region_type;
        ha_top->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]         = ha_top;

        PC_TREE_AV2* ha_tl   = alloc_pc_tree_av2_node();
        ha_tl->partition     = PARTITION_NONE;
        ha_tl->bsize         = ha_vert_sub;
        ha_tl->mi_row        = src->mi_row;
        ha_tl->mi_col        = src->mi_col;
        ha_tl->blk_data      = src->block_data[PART_HA][0];
        ha_tl->region_type   = own_region_type;
        ha_tl->is_chroma_ref = own_is_chroma_ref;
        ha_top->split[0]     = ha_tl;

        PC_TREE_AV2* ha_tr   = alloc_pc_tree_av2_node();
        ha_tr->partition     = PARTITION_NONE;
        ha_tr->bsize         = ha_vert_sub;
        ha_tr->mi_row        = src->mi_row;
        ha_tr->mi_col        = src->mi_col + ha_hbs_w;
        ha_tr->blk_data      = src->block_data[PART_HA][1];
        ha_tr->region_type   = own_region_type;
        ha_tr->is_chroma_ref = own_is_chroma_ref;
        ha_top->split[1]     = ha_tr;

        PC_TREE_AV2* ha_bot   = alloc_pc_tree_av2_node();
        ha_bot->partition     = PARTITION_NONE;
        ha_bot->bsize         = ha_horz_sub;
        ha_bot->mi_row        = src->mi_row + ha_hbs_h;
        ha_bot->mi_col        = src->mi_col;
        ha_bot->blk_data      = src->block_data[PART_HA][2];
        ha_bot->region_type   = own_region_type;
        ha_bot->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]         = ha_bot;
    } else if (av1_partition == SV1_PARTITION_HORZ_B) {
        // HORZ_B: top row is one wide sub-block; bottom row contains two small sub-blocks (BL, BR).
        //   block_data[0] = TOP at (mi_row,         mi_col)
        //   block_data[1] = BL  at (mi_row + hbs_h, mi_col)
        //   block_data[2] = BR  at (mi_row + hbs_h, mi_col + hbs_w)
        const BLOCK_SIZE hb_horz_sub = get_partition_subsize(bsize, PARTITION_HORZ);
        const BLOCK_SIZE hb_vert_sub = get_partition_subsize(hb_horz_sub, PARTITION_VERT);
        const int        hb_hbs_h    = mi_size_high[bsize] / 2;
        const int        hb_hbs_w    = mi_size_wide[bsize] / 2;
        assert(av2_to_av1_bsize[hb_horz_sub] != SV1_BLOCK_INVALID);
        assert(av2_to_av1_bsize[hb_vert_sub] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_HORZ;

        PC_TREE_AV2* hb_top   = alloc_pc_tree_av2_node();
        hb_top->partition     = PARTITION_NONE;
        hb_top->bsize         = hb_horz_sub;
        hb_top->mi_row        = src->mi_row;
        hb_top->mi_col        = src->mi_col;
        hb_top->blk_data      = src->block_data[PART_HB][0];
        hb_top->region_type   = own_region_type;
        hb_top->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]         = hb_top;

        PC_TREE_AV2* hb_bot   = alloc_pc_tree_av2_node();
        hb_bot->partition     = PARTITION_VERT;
        hb_bot->bsize         = hb_horz_sub;
        hb_bot->mi_row        = src->mi_row + hb_hbs_h;
        hb_bot->mi_col        = src->mi_col;
        hb_bot->region_type   = own_region_type;
        hb_bot->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]         = hb_bot;

        PC_TREE_AV2* hb_bl   = alloc_pc_tree_av2_node();
        hb_bl->partition     = PARTITION_NONE;
        hb_bl->bsize         = hb_vert_sub;
        hb_bl->mi_row        = src->mi_row + hb_hbs_h;
        hb_bl->mi_col        = src->mi_col;
        hb_bl->blk_data      = src->block_data[PART_HB][1];
        hb_bl->region_type   = own_region_type;
        hb_bl->is_chroma_ref = own_is_chroma_ref;
        hb_bot->split[0]     = hb_bl;

        PC_TREE_AV2* hb_br   = alloc_pc_tree_av2_node();
        hb_br->partition     = PARTITION_NONE;
        hb_br->bsize         = hb_vert_sub;
        hb_br->mi_row        = src->mi_row + hb_hbs_h;
        hb_br->mi_col        = src->mi_col + hb_hbs_w;
        hb_br->blk_data      = src->block_data[PART_HB][2];
        hb_br->region_type   = own_region_type;
        hb_br->is_chroma_ref = own_is_chroma_ref;
        hb_bot->split[1]     = hb_br;
    } else if (av1_partition == SV1_PARTITION_VERT_A) {
        // VERT_A: left column contains two small sub-blocks (TL, BL); right column is one tall sub-block.
        //   block_data[0] = TL    at (mi_row,         mi_col)
        //   block_data[1] = BL    at (mi_row + hbs_h, mi_col)
        //   block_data[2] = RIGHT at (mi_row,         mi_col + hbs_w)
        const BLOCK_SIZE va_vert_sub = get_partition_subsize(bsize, PARTITION_VERT);
        const BLOCK_SIZE va_horz_sub = get_partition_subsize(va_vert_sub, PARTITION_HORZ);
        const int        va_hbs_h    = mi_size_high[bsize] / 2;
        const int        va_hbs_w    = mi_size_wide[bsize] / 2;
        assert(av2_to_av1_bsize[va_vert_sub] != SV1_BLOCK_INVALID);
        assert(av2_to_av1_bsize[va_horz_sub] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_VERT;

        PC_TREE_AV2* va_left   = alloc_pc_tree_av2_node();
        va_left->partition     = PARTITION_HORZ;
        va_left->bsize         = va_vert_sub;
        va_left->mi_row        = src->mi_row;
        va_left->mi_col        = src->mi_col;
        va_left->region_type   = own_region_type;
        va_left->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]          = va_left;

        PC_TREE_AV2* va_tl   = alloc_pc_tree_av2_node();
        va_tl->partition     = PARTITION_NONE;
        va_tl->bsize         = va_horz_sub;
        va_tl->mi_row        = src->mi_row;
        va_tl->mi_col        = src->mi_col;
        va_tl->blk_data      = src->block_data[PART_VA][0];
        va_tl->region_type   = own_region_type;
        va_tl->is_chroma_ref = own_is_chroma_ref;
        va_left->split[0]    = va_tl;

        PC_TREE_AV2* va_bl   = alloc_pc_tree_av2_node();
        va_bl->partition     = PARTITION_NONE;
        va_bl->bsize         = va_horz_sub;
        va_bl->mi_row        = src->mi_row + va_hbs_h;
        va_bl->mi_col        = src->mi_col;
        va_bl->blk_data      = src->block_data[PART_VA][1];
        va_bl->region_type   = own_region_type;
        va_bl->is_chroma_ref = own_is_chroma_ref;
        va_left->split[1]    = va_bl;

        PC_TREE_AV2* va_right   = alloc_pc_tree_av2_node();
        va_right->partition     = PARTITION_NONE;
        va_right->bsize         = va_vert_sub;
        va_right->mi_row        = src->mi_row;
        va_right->mi_col        = src->mi_col + va_hbs_w;
        va_right->blk_data      = src->block_data[PART_VA][2];
        va_right->region_type   = own_region_type;
        va_right->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]           = va_right;
    } else if (av1_partition == SV1_PARTITION_VERT_B) {
        // VERT_B: left column is one tall sub-block; right column contains two small sub-blocks (TR, BR).
        //   block_data[0] = LEFT at (mi_row,         mi_col)
        //   block_data[1] = TR   at (mi_row,         mi_col + hbs_w)
        //   block_data[2] = BR   at (mi_row + hbs_h, mi_col + hbs_w)
        const BLOCK_SIZE vb_vert_sub = get_partition_subsize(bsize, PARTITION_VERT);
        const BLOCK_SIZE vb_horz_sub = get_partition_subsize(vb_vert_sub, PARTITION_HORZ);
        const int        vb_hbs_h    = mi_size_high[bsize] / 2;
        const int        vb_hbs_w    = mi_size_wide[bsize] / 2;
        assert(av2_to_av1_bsize[vb_vert_sub] != SV1_BLOCK_INVALID);
        assert(av2_to_av1_bsize[vb_horz_sub] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_VERT;

        PC_TREE_AV2* vb_left   = alloc_pc_tree_av2_node();
        vb_left->partition     = PARTITION_NONE;
        vb_left->bsize         = vb_vert_sub;
        vb_left->mi_row        = src->mi_row;
        vb_left->mi_col        = src->mi_col;
        vb_left->blk_data      = src->block_data[PART_VB][0];
        vb_left->region_type   = own_region_type;
        vb_left->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]          = vb_left;

        PC_TREE_AV2* vb_right   = alloc_pc_tree_av2_node();
        vb_right->partition     = PARTITION_HORZ;
        vb_right->bsize         = vb_vert_sub;
        vb_right->mi_row        = src->mi_row;
        vb_right->mi_col        = src->mi_col + vb_hbs_w;
        vb_right->region_type   = own_region_type;
        vb_right->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]           = vb_right;

        PC_TREE_AV2* vb_tr   = alloc_pc_tree_av2_node();
        vb_tr->partition     = PARTITION_NONE;
        vb_tr->bsize         = vb_horz_sub;
        vb_tr->mi_row        = src->mi_row;
        vb_tr->mi_col        = src->mi_col + vb_hbs_w;
        vb_tr->blk_data      = src->block_data[PART_VB][1];
        vb_tr->region_type   = own_region_type;
        vb_tr->is_chroma_ref = own_is_chroma_ref;
        vb_right->split[0]   = vb_tr;

        PC_TREE_AV2* vb_br   = alloc_pc_tree_av2_node();
        vb_br->partition     = PARTITION_NONE;
        vb_br->bsize         = vb_horz_sub;
        vb_br->mi_row        = src->mi_row + vb_hbs_h;
        vb_br->mi_col        = src->mi_col + vb_hbs_w;
        vb_br->blk_data      = src->block_data[PART_VB][2];
        vb_br->region_type   = own_region_type;
        vb_br->is_chroma_ref = own_is_chroma_ref;
        vb_right->split[1]   = vb_br;
    } else if (av1_partition == SV1_PARTITION_HORZ_4) {
        // HORZ_4: four equal horizontal strips stacked top-to-bottom.
        //   block_data[i] = strip i at (mi_row + i*quarter_h, mi_col), i = 0..3
        // Only the last strip (i=3) may extend beyond the frame boundary (AV1 spec 5.11.4).
        const BLOCK_SIZE h4_horz1  = get_partition_subsize(bsize, PARTITION_HORZ);
        const BLOCK_SIZE h4_horz2  = get_partition_subsize(h4_horz1, PARTITION_HORZ);
        const int        h4_qtr_h  = mi_size_high[bsize] / 4;
        const int        h4_half_h = mi_size_high[bsize] / 2;
        assert(av2_to_av1_bsize[h4_horz1] != SV1_BLOCK_INVALID);
        assert(av2_to_av1_bsize[h4_horz2] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_HORZ;

        PC_TREE_AV2* h4_top   = alloc_pc_tree_av2_node();
        h4_top->partition     = PARTITION_HORZ;
        h4_top->bsize         = h4_horz1;
        h4_top->mi_row        = src->mi_row;
        h4_top->mi_col        = src->mi_col;
        h4_top->region_type   = own_region_type;
        h4_top->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]         = h4_top;

        PC_TREE_AV2* h4_s0   = alloc_pc_tree_av2_node();
        h4_s0->partition     = PARTITION_NONE;
        h4_s0->bsize         = h4_horz2;
        h4_s0->mi_row        = src->mi_row;
        h4_s0->mi_col        = src->mi_col;
        h4_s0->blk_data      = src->block_data[PART_H4][0];
        h4_s0->region_type   = own_region_type;
        h4_s0->is_chroma_ref = own_is_chroma_ref;
        h4_top->split[0]     = h4_s0;

        PC_TREE_AV2* h4_s1   = alloc_pc_tree_av2_node();
        h4_s1->partition     = PARTITION_NONE;
        h4_s1->bsize         = h4_horz2;
        h4_s1->mi_row        = src->mi_row + h4_qtr_h;
        h4_s1->mi_col        = src->mi_col;
        h4_s1->blk_data      = src->block_data[PART_H4][1];
        h4_s1->region_type   = own_region_type;
        h4_s1->is_chroma_ref = own_is_chroma_ref;
        h4_top->split[1]     = h4_s1;

        PC_TREE_AV2* h4_bot   = alloc_pc_tree_av2_node();
        h4_bot->partition     = PARTITION_HORZ;
        h4_bot->bsize         = h4_horz1;
        h4_bot->mi_row        = src->mi_row + h4_half_h;
        h4_bot->mi_col        = src->mi_col;
        h4_bot->region_type   = own_region_type;
        h4_bot->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]         = h4_bot;

        PC_TREE_AV2* h4_s2   = alloc_pc_tree_av2_node();
        h4_s2->partition     = PARTITION_NONE;
        h4_s2->bsize         = h4_horz2;
        h4_s2->mi_row        = src->mi_row + h4_half_h;
        h4_s2->mi_col        = src->mi_col;
        h4_s2->blk_data      = src->block_data[PART_H4][2];
        h4_s2->region_type   = own_region_type;
        h4_s2->is_chroma_ref = own_is_chroma_ref;
        h4_bot->split[0]     = h4_s2;

        // Strip 3 may be outside the frame boundary; omit the node in that case.
        if (src->mi_row + 3 * h4_qtr_h < av2cm->mi_params.mi_rows) {
            PC_TREE_AV2* h4_s3   = alloc_pc_tree_av2_node();
            h4_s3->partition     = PARTITION_NONE;
            h4_s3->bsize         = h4_horz2;
            h4_s3->mi_row        = src->mi_row + 3 * h4_qtr_h;
            h4_s3->mi_col        = src->mi_col;
            h4_s3->blk_data      = src->block_data[PART_H4][3];
            h4_s3->region_type   = own_region_type;
            h4_s3->is_chroma_ref = own_is_chroma_ref;
            h4_bot->split[1]     = h4_s3;
        }
    } else if (av1_partition == SV1_PARTITION_VERT_4) {
        // VERT_4: four equal vertical strips arranged left-to-right.
        //   block_data[i] = strip i at (mi_row, mi_col + i*quarter_w), i = 0..3
        // Only the last strip (i=3) may extend beyond the frame boundary (AV1 spec 5.11.4).
        const BLOCK_SIZE v4_vert1  = get_partition_subsize(bsize, PARTITION_VERT);
        const BLOCK_SIZE v4_vert2  = get_partition_subsize(v4_vert1, PARTITION_VERT);
        const int        v4_qtr_w  = mi_size_wide[bsize] / 4;
        const int        v4_half_w = mi_size_wide[bsize] / 2;
        assert(av2_to_av1_bsize[v4_vert1] != SV1_BLOCK_INVALID);
        assert(av2_to_av1_bsize[v4_vert2] != SV1_BLOCK_INVALID);

        dst->partition = PARTITION_VERT;

        PC_TREE_AV2* v4_left   = alloc_pc_tree_av2_node();
        v4_left->partition     = PARTITION_VERT;
        v4_left->bsize         = v4_vert1;
        v4_left->mi_row        = src->mi_row;
        v4_left->mi_col        = src->mi_col;
        v4_left->region_type   = own_region_type;
        v4_left->is_chroma_ref = own_is_chroma_ref;
        dst->split[0]          = v4_left;

        PC_TREE_AV2* v4_s0   = alloc_pc_tree_av2_node();
        v4_s0->partition     = PARTITION_NONE;
        v4_s0->bsize         = v4_vert2;
        v4_s0->mi_row        = src->mi_row;
        v4_s0->mi_col        = src->mi_col;
        v4_s0->blk_data      = src->block_data[PART_V4][0];
        v4_s0->region_type   = own_region_type;
        v4_s0->is_chroma_ref = own_is_chroma_ref;
        v4_left->split[0]    = v4_s0;

        PC_TREE_AV2* v4_s1   = alloc_pc_tree_av2_node();
        v4_s1->partition     = PARTITION_NONE;
        v4_s1->bsize         = v4_vert2;
        v4_s1->mi_row        = src->mi_row;
        v4_s1->mi_col        = src->mi_col + v4_qtr_w;
        v4_s1->blk_data      = src->block_data[PART_V4][1];
        v4_s1->region_type   = own_region_type;
        v4_s1->is_chroma_ref = own_is_chroma_ref;
        v4_left->split[1]    = v4_s1;

        PC_TREE_AV2* v4_right   = alloc_pc_tree_av2_node();
        v4_right->partition     = PARTITION_VERT;
        v4_right->bsize         = v4_vert1;
        v4_right->mi_row        = src->mi_row;
        v4_right->mi_col        = src->mi_col + v4_half_w;
        v4_right->region_type   = own_region_type;
        v4_right->is_chroma_ref = own_is_chroma_ref;
        dst->split[1]           = v4_right;

        PC_TREE_AV2* v4_s2   = alloc_pc_tree_av2_node();
        v4_s2->partition     = PARTITION_NONE;
        v4_s2->bsize         = v4_vert2;
        v4_s2->mi_row        = src->mi_row;
        v4_s2->mi_col        = src->mi_col + v4_half_w;
        v4_s2->blk_data      = src->block_data[PART_V4][2];
        v4_s2->region_type   = own_region_type;
        v4_s2->is_chroma_ref = own_is_chroma_ref;
        v4_right->split[0]   = v4_s2;

        // Strip 3 may be outside the frame boundary; omit the node in that case.
        if (src->mi_col + 3 * v4_qtr_w < av2cm->mi_params.mi_cols) {
            PC_TREE_AV2* v4_s3   = alloc_pc_tree_av2_node();
            v4_s3->partition     = PARTITION_NONE;
            v4_s3->bsize         = v4_vert2;
            v4_s3->mi_row        = src->mi_row;
            v4_s3->mi_col        = src->mi_col + 3 * v4_qtr_w;
            v4_s3->blk_data      = src->block_data[PART_V4][3];
            v4_s3->region_type   = own_region_type;
            v4_s3->is_chroma_ref = own_is_chroma_ref;
            v4_right->split[1]   = v4_s3;
        }
    } else {
        assert(av1_partition == SV1_PARTITION_NONE);

        // Partition is valid in AV2 at this bsize. Part none has no children.
        dst->partition = PARTITION_NONE;
        dst->blk_data  = src->block_data[PART_N][0];
    }

    return dst;
}

PC_TREE_AV2* svt_aom_convert_pc_tree_av1_to_av2(PictureControlSet* pcs, const PC_TREE* pc_tree) {
    AV2_COMMON*       av2cm            = pcs->ppcs->av2_cm;
    const REGION_TYPE root_region_type = frame_is_intra_only(av2cm) ? INTRA_REGION : MIXED_INTER_INTRA_REGION;
    return convert_pc_tree_av1_to_av2(
        pc_tree, av2cm->sb_size, av2cm, root_region_type, /*is_chroma_ref=*/true, /*parent_region_type=*/INTRA_REGION);
}

void svt_aom_encode_sb(SequenceControlSet* scs, PictureControlSet* pcs, EncDecContext* ctx, SuperBlock* sb_ptr,
                       PC_TREE_AV2* pc_tree, PARTITION_TREE* ptree, int mi_row, int mi_col) {
    if (!pc_tree || mi_row >= pcs->ppcs->av1_cm->mi_rows || mi_col >= pcs->ppcs->av1_cm->mi_cols) {
        return;
    }

    const BLOCK_SIZE      bsize     = pc_tree->bsize;
    const PARTITION_TYPE partition = pc_tree->partition;

    ptree->partition                     = partition;
    ptree->bsize                         = bsize;
    ptree->mi_row                        = mi_row;
    ptree->mi_col                        = mi_col;
    ptree->region_type                   = pc_tree->region_type;
    ptree->chroma_ref_info.is_chroma_ref = pc_tree->is_chroma_ref;
    ctx->md_ctx->shape                   = (partition == PARTITION_NONE) ? PART_N : PART_H;

    if (pcs->cdf_ctrl.update_se) {
        // Update the partition stats
        svt_aom_update_part_stats(
            pcs, SV1_PARTITION_NONE, av2_to_av1_bsize[bsize], ctx->tile_index, ctx->sb_index, mi_row, mi_col);
    }

    if (partition == PARTITION_NONE) {
        update_b(pcs, ctx, pc_tree->blk_data, &ptree->blk_data, mi_row, mi_col, av2_to_av1_bsize[bsize]);
        return;
    }

    // HORZ / VERT / SPLIT: children already carry their own absolute mi_row/mi_col/bsize (set
    // during the AV1->AV2 pc_tree conversion), so just recurse into whichever are populated.
    const int num_children = (partition == PARTITION_SPLIT) ? 4 : 2;
    for (int i = 0; i < num_children; ++i) {
        PC_TREE_AV2* child = pc_tree->split[i];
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
