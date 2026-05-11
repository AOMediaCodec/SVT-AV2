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
#include <stdio.h>
#include "enc_handle.h"
#include "entropy_coding.h"
#include "ec_process.h"
#include "enc_dec_results.h"
#include "ec_results.h"
#include "rc_tasks.h"
#include "svt_log.h"
#include "common_dsp_rtcd.h"
#include "avm_compat/av2/common/entropymode.h"
#include "avm_compat/avm_dsp/bitwriter.h"

static void rest_context_dctor(EbPtr p) {
    EbThreadContext*      thread_ctx = (EbThreadContext*)p;
    EntropyCodingContext* obj        = (EntropyCodingContext*)thread_ctx->priv;
    EB_FREE_ARRAY(obj);
}

/******************************************************
 * Enc Dec Context Constructor
 ******************************************************/
SvtErrorType svt_aom_entropy_coding_context_ctor(EbThreadContext* thread_ctx, const EbEncHandle* enc_handle_ptr,
                                                 int index) {
    EntropyCodingContext* context_ptr;
    EB_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = rest_context_dctor;

    context_ptr->is_16bit = enc_handle_ptr->scs_instance->scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;

    // Input/Output System Resource Manager FIFOs
    context_ptr->enc_dec_input_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->rest_results_resource_ptr, index);
    context_ptr->entropy_coding_output_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->entropy_coding_results_resource_ptr, index);

    return SVT_ErrorNone;
}

/***********************************************
 * Entropy Coding Reset Neighbor Arrays
 ***********************************************/
static void entropy_coding_reset_neighbor_arrays(PictureControlSet* pcs, uint16_t tile_idx) {
    svt_aom_neighbor_array_unit_reset(pcs->partition_context_na[tile_idx]);

    // Zero-init so libavm's get_txb_ctx reads 0 (no-neighbour) at boundaries
    // instead of the 0xFF sentinel used by SVT's svt_aom_get_txb_ctx.
    svt_aom_neighbor_array_unit_reset_zero(pcs->luma_dc_sign_level_coeff_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->cb_dc_sign_level_coeff_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->cr_dc_sign_level_coeff_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset(pcs->txfm_context_array[tile_idx]);
    svt_aom_neighbor_array_unit_reset(pcs->segmentation_id_pred_array[tile_idx]);
    return;
}

/**************************************************
 * Reset Entropy Coding Picture
 **************************************************/
static void reset_entropy_coding_picture(EntropyCodingContext* ctx, PictureControlSet* pcs, SequenceControlSet* scs) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    const uint16_t           tile_cnt = ppcs->av1_cm->tiles_info.tile_rows * ppcs->av1_cm->tiles_info.tile_cols;
    ctx->is_16bit                     = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    const FrameHeader* frm_hdr        = &ppcs->frm_hdr;
    // Asuming cb and cr offset to be the same for chroma QP in both slice and pps for lambda computation
    const uint32_t entropy_coding_qp = frm_hdr->quantization_params.base_q_idx;

    for (uint16_t tile_idx = 0; tile_idx < tile_cnt; tile_idx++) {
        ppcs->prev_qindex[tile_idx] = entropy_coding_qp;
    }
    if (frm_hdr->allow_intrabc) {
        assert(frm_hdr->delta_lf_params.delta_lf_present == 0);
    }
    if (frm_hdr->delta_lf_params.delta_lf_present) {
        ppcs->prev_delta_lf_from_base = 0;

        const int frame_lf_count = ppcs->monochrome == 0 ? FRAME_LF_COUNT : FRAME_LF_COUNT - 2;
        for (int lf_id = 0; lf_id < frame_lf_count; ++lf_id) {
            ppcs->prev_delta_lf[lf_id] = 0;
        }
    }

    // pass the ent
    for (uint16_t tile_idx = 0; tile_idx < tile_cnt; tile_idx++) {
        EntropyCoder*        ec                   = pcs->ec_info[tile_idx]->ec;
        OutputBitstreamUnit* output_bitstream_ptr = ec->ec_output_bitstream_ptr;
        //****************************************************************//
        ec->ec_writer.allow_update_cdf = !ppcs->large_scale_tile && !frm_hdr->disable_cdf_update;
        avm_start_encode(&ec->ec_writer, output_bitstream_ptr->buffer_av1);
        // ADD Reset here
        const uint8_t primary_ref_frame = frm_hdr->primary_ref_frame;
        if (primary_ref_frame != PRIMARY_REF_NONE) {
            // primary ref stored as REF_FRAME_MINUS1, while get_list_idx/get_ref_frame_idx take arg of ref frame
            // Therefore, add 1 to the primary ref frame (e.g. LAST --> SV1_LAST_FRAME)
            const uint8_t      list_idx = get_list_idx(primary_ref_frame + 1);
            const uint8_t      ref_idx  = get_ref_frame_idx(primary_ref_frame + 1);
            EbReferenceObject* ref      = (EbReferenceObject*)pcs->ref_pic_ptr_array[list_idx][ref_idx]->object_ptr;
            svt_memcpy(ec->fc, &ref->frame_context, sizeof(FRAME_CONTEXT));
        } else {
            pcs->ppcs->av2_cm->fc                             = ec->fc;
            pcs->ppcs->av2_cm->quant_params.base_qindex       = entropy_coding_qp;
            pcs->ppcs->av2_cm->seq_params.reduced_tx_part_set = true;
            svt_av2_set_default_frame_contexts(pcs->ppcs->av2_cm);
        }

        entropy_coding_reset_neighbor_arrays(pcs, tile_idx);
    }
}

/* Entropy Coding */

/*********************************************************************************
 *
 * @brief
 *  The Entropy Coding process is responsible for producing an AV1 conformant bitstream for each
 *frame.
 *
 * @par Description:
 *  The entropy coder is a frame-based process and is based on multi-symbol arithmetic range coding.
 *  It takes as input the coding decisions and information for each block and produces as output the
 *bitstream for each frame.
 *
 * @param[in] Coding Decisions
 *  Coding decisions and information for each block.
 *
 * @param[out] bitstream
 *  Bitstream for each block
 *
 ********************************************************************************/
void* svt_aom_entropy_coding_kernel(void* input_ptr) {
    // Context & SCS & PCS
    EbThreadContext*      thread_ctx  = (EbThreadContext*)input_ptr;
    EntropyCodingContext* context_ptr = (EntropyCodingContext*)thread_ctx->priv;

    // Input
    EbObjectWrapper* rest_results_wrapper;

    // Output
    EbObjectWrapper*      entropy_coding_results_wrapper_ptr;
    EntropyCodingResults* entropy_coding_results_ptr;

    for (;;) {
        // Get Mode Decision Results
        EB_GET_FULL_OBJECT(context_ptr->enc_dec_input_fifo_ptr, &rest_results_wrapper);

        RestResults*        rest_results = (RestResults*)rest_results_wrapper->object_ptr;
        PictureControlSet*  pcs          = (PictureControlSet*)rest_results->pcs_wrapper->object_ptr;
        SequenceControlSet* scs          = pcs->scs;
        // SB Constants

        uint8_t sb_size = (uint8_t)scs->sb_size;

        uint8_t          sb_size_log2    = (uint8_t)svt_log2f(sb_size);
        uint32_t         pic_width_in_sb = (pcs->ppcs->aligned_width + sb_size - 1) >> sb_size_log2;
        uint16_t         tile_idx        = rest_results->tile_index;
        Av1Common* const cm              = pcs->ppcs->av1_cm;
        const uint16_t   tile_cnt        = cm->tiles_info.tile_rows * cm->tiles_info.tile_cols;
        const uint16_t   tile_col        = tile_idx % cm->tiles_info.tile_cols;
        const uint16_t   tile_row        = tile_idx / cm->tiles_info.tile_cols;
        const uint16_t   tile_sb_start_x = cm->tiles_info.tile_col_start_mi[tile_col] >> scs->seq_header.sb_size_log2;
        const uint16_t   tile_sb_start_y = cm->tiles_info.tile_row_start_mi[tile_row] >> scs->seq_header.sb_size_log2;

        uint16_t tile_width_in_sb = (cm->tiles_info.tile_col_start_mi[tile_col + 1] -
                                     cm->tiles_info.tile_col_start_mi[tile_col]) >>
            scs->seq_header.sb_size_log2;
        uint16_t tile_height_in_sb = (cm->tiles_info.tile_row_start_mi[tile_row + 1] -
                                      cm->tiles_info.tile_row_start_mi[tile_row]) >>
            scs->seq_header.sb_size_log2;

        bool frame_entropy_done = false;

        svt_block_on_mutex(pcs->entropy_coding_pic_mutex);
        if (pcs->entropy_coding_pic_reset_flag) {
            pcs->entropy_coding_pic_reset_flag = false;

            reset_entropy_coding_picture(context_ptr, pcs, scs);
        }
        svt_release_mutex(pcs->entropy_coding_pic_mutex);

        if (!svt_aom_is_pic_skipped(pcs->ppcs)) {
            for (uint32_t y_sb_index = 0; y_sb_index < tile_height_in_sb; ++y_sb_index) {
                for (uint32_t x_sb_index = 0; x_sb_index < tile_width_in_sb; ++x_sb_index) {
                    uint16_t    sb_index = (uint16_t)((x_sb_index + tile_sb_start_x) +
                                                   (y_sb_index + tile_sb_start_y) * pic_width_in_sb);
                    SuperBlock* sb_ptr   = pcs->sb_ptr_array[sb_index];

                    const uint32_t sb_origin_x = (x_sb_index + tile_sb_start_x) << sb_size_log2;
                    const uint32_t sb_origin_y = (y_sb_index + tile_sb_start_y) << sb_size_log2;
                    if (x_sb_index == 0 && y_sb_index == 0) {
                        svt_av2_reset_loop_restoration(context_ptr);
                        context_ptr->tok = pcs->tile_tok[tile_row][tile_col];
                    }

                    //EbPictureBufferDesc* coeff_picture_ptr = pcs->ppcs->enc_dec_ptr->quantized_coeff[sb_index];
                    //context_ptr->coded_area_sb    = 0;
                    //context_ptr->coded_area_sb_uv = 0;

#if 1
                    // Start temporary initializations
                    int         mi_row = sb_origin_y >> MI_SIZE_LOG2;
                    int         mi_col = sb_origin_x >> MI_SIZE_LOG2;
                    MACROBLOCK  xc     = {0};
                    MACROBLOCK* x      = &xc;
                    //MACROBLOCKD  xdc;
                    MACROBLOCKD*     xd           = &x->e_mbd;
                    CB_COEFF_BUFFER* cb_coef_buff = calloc(1, sizeof(CB_COEFF_BUFFER));
                    // Dummy non-zero coefficients for DC + a few AC positions. - replaced with actual coeffs below
                    // The dummy SB uses BLOCK_64X64 with TX_MODE_LARGEST:
                    //   luma   -> TX_64X64, but 64x64 uses tx32's scan order (see av2_scan_orders), default diagonal scan: scan[1]=32, scan[2]=1, scan[3]=64
                    //   chroma -> TX_32X32, default diagonal scan: scan[1]=32, scan[2]=1, scan[3]=64
                    // tcoeff is stored in raster order; scan[i] gives the raster index.
                    //cb_coef_buff->eobs[0][0]    = 4;
                    //cb_coef_buff->tcoeff[0][0]  = 11;   // luma DC   (scan[0]=0)
                    //cb_coef_buff->tcoeff[0][32] = 3;   // luma AC   (scan[1]=32)
                    //cb_coef_buff->tcoeff[0][1]  = 7;   // luma AC   (scan[2]=1)
                    //cb_coef_buff->tcoeff[0][64] = 1;   // luma AC   (scan[3]=64)
                    //cb_coef_buff->eobs[1][0]    = 3;
                    //cb_coef_buff->tcoeff[1][0]  = 9;   // Cb DC     (scan[0]=0)
                    //cb_coef_buff->tcoeff[1][32] = 5;   // Cb AC     (scan[1]=32)
                    //cb_coef_buff->tcoeff[1][1]  = 2;   // Cb AC     (scan[2]=1)
                    ////cb_coef_buff->tcoeff[1][64] = 1;   // Cb AC     (scan[3]=64)
                    //cb_coef_buff->eobs[2][0]    = 4;
                    //cb_coef_buff->tcoeff[2][0]  = 8;   // Cr DC     (scan[0]=0)
                    //cb_coef_buff->tcoeff[2][32] = 6;   // Cr AC     (scan[1]=32)
                    //cb_coef_buff->tcoeff[2][1]  = 0;   // Cr AC     (scan[2]=1)
                    //cb_coef_buff->tcoeff[2][64] = 4;   // Cr AC     (scan[3]=64)
                    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;
                    x->cb_coef_buff                          = cb_coef_buff;
                    x->mbmi_ext_frame                        = &mbmi_ext_frame;
                    x->mbmi_ext_frame->cb_offset[0]          = 0;
                    x->mbmi_ext_frame->cb_offset[1]          = 0;
                    x->mbmi_ext_frame->cb_offset[2]          = 0;
                    xd->tree_type                            = SHARED_PART;
                    xd->tile_ctx                             = pcs->ec_info[tile_idx]->ec->fc;
                    xd->above_right_mbmi                     = NULL;
                    xd->bottom_left_mbmi                     = NULL;
                    xd->is_chroma_ref                        = 1;
                    xd->plane[0].subsampling_x               = 0;
                    xd->plane[0].subsampling_y               = 0;
                    xd->plane[1].subsampling_x               = 1;
                    xd->plane[1].subsampling_y               = 1;
                    xd->plane[2].subsampling_x               = 1;
                    xd->plane[2].subsampling_y               = 1;
                    xd->lossless[0]                          = 0;
                    xd->eob_u_flag                           = 0;
                    MB_MODE_INFO mbmi                        = {0};
                    mbmi.y_mode_idx                          = 0;
                    mbmi.joint_y_mode_delta_angle            = 0;
                    mbmi.uv_mode                             = 0;
                    mbmi.uv_mode_idx                         = 0;
                    mbmi.sb_type[PLANE_TYPE_Y]               = BLOCK_64X64;
                    mbmi.sb_type[PLANE_TYPE_UV]              = BLOCK_64X64;
                    mbmi.segment_id                          = 0;
                    mbmi.tx_partition_type[0]                = 0;
                    mbmi.txb_idx                             = 0;
                    mbmi.fsc_mode[0]                         = 0;
                    mbmi.fsc_mode[1]                         = 0;
                    mbmi.ref_frame[0]                        = INTRA_FRAME;
                    mbmi.ref_frame[1]                        = NONE_FRAME;
                    mbmi.chroma_ref_info.bsize_base          = BLOCK_64X64;
                    MB_MODE_INFO* mbmi_ptr                   = &mbmi;
                    xd->mi                                   = &mbmi_ptr;
                    xd->mi[0]                                = &mbmi;
                    AV2_COMMON* av2cm                        = pcs->ppcs->av2_cm;
                    av2cm->current_frame.frame_type          = KEY_FRAME;
                    av2cm->bridge_frame_info.is_bridge_frame = 0;
                    av2cm->bru.enabled                       = 0;
                    av2cm->mi_params.mi_rows                 = pcs->ppcs->av1_cm->mi_rows;
                    av2cm->mi_params.mi_cols                 = pcs->ppcs->av1_cm->mi_cols;
                    av2cm->seq_params.subsampling_x          = 1;
                    av2cm->seq_params.subsampling_y          = 1;
                    av2cm->seq_params.monochrome             = 0;
                    av2cm->seq_params.enable_fsc             = 0;
                    av2cm->sb_size                           = BLOCK_64X64;
                    av2cm->features.tx_mode                  = TX_MODE_LARGEST;
                    av2cm->features.coded_lossless           = 0;
                    av2cm->features.tcq_mode                 = 0;
                    av2cm->features.allow_parity_hiding      = 0;
                    av2cm->features.reduced_tx_set_used      = 0;

                    if (!frame_is_intra_only(av2cm)) {
                        sb_ptr->ptree->region_type = MIXED_INTER_INTRA_REGION;
                    } else {
                        sb_ptr->ptree->region_type = INTRA_REGION;
                    }
                    sb_ptr->ptree->chroma_ref_info.is_chroma_ref = true;

                    xd->above_partition_context[/*plane*/ 0] =
                        (PARTITION_CONTEXT*)pcs->partition_context_na[tile_idx]->top_array;
                    uint32_t left_neigh_idx = get_neighbor_array_unit_left_index(pcs->partition_context_na[tile_idx],
                                                                                 mi_row << 2);
                    svt_memcpy(&xd->left_partition_context[/*plane*/ 0][0],
                               pcs->partition_context_na[tile_idx]->left_array + left_neigh_idx,
                               sizeof(PARTITION_CONTEXT) * (64 >> MI_SIZE_LOG2));
                    if (mi_row == 0) {
                        memset(xd->above_partition_context[/*plane*/ 0],
                               0,
                               sizeof(PARTITION_CONTEXT) * pcs->partition_context_na[tile_idx]->top_array_size);
                    }
                    if (mi_col == 0) {
                        memset(xd->left_partition_context[/*plane*/ 0], 0, sizeof(PARTITION_CONTEXT) * 64);
                    }

                    // Assign neighbour arrays for TX. The above entropy context is with respect to the frame.
                    // The left entropy context is with respect to the superblock (hence we apply an offset).
                    left_neigh_idx = get_neighbor_array_unit_left_index(pcs->luma_dc_sign_level_coeff_na[tile_idx],
                                                                        mi_row << 2);
                    xd->above_entropy_context[0] =
                        (ENTROPY_CONTEXT*)pcs->luma_dc_sign_level_coeff_na[tile_idx]->top_array +
                        mi_col; // offset by column position
                    xd->left_entropy_context[0] =
                        (ENTROPY_CONTEXT*)pcs->luma_dc_sign_level_coeff_na[tile_idx]->left_array + left_neigh_idx;

                    left_neigh_idx = get_neighbor_array_unit_left_index(pcs->cb_dc_sign_level_coeff_na[tile_idx],
                                                                        mi_row << 2);
                    xd->above_entropy_context[1] =
                        (ENTROPY_CONTEXT*)pcs->cb_dc_sign_level_coeff_na[tile_idx]->top_array +
                        (mi_col >> 1); // chroma offset
                    xd->left_entropy_context[1] =
                        (ENTROPY_CONTEXT*)pcs->cb_dc_sign_level_coeff_na[tile_idx]->left_array + left_neigh_idx;

                    left_neigh_idx = get_neighbor_array_unit_left_index(pcs->cr_dc_sign_level_coeff_na[tile_idx],
                                                                        mi_row << 2);
                    xd->above_entropy_context[2] =
                        (ENTROPY_CONTEXT*)pcs->cr_dc_sign_level_coeff_na[tile_idx]->top_array +
                        (mi_col >> 1); // chroma offset
                    xd->left_entropy_context[2] =
                        (ENTROPY_CONTEXT*)pcs->cr_dc_sign_level_coeff_na[tile_idx]->left_array + left_neigh_idx;

                    // the contexts under the pd should point to the correct block. Typically, they would be assigned from xd->above/left_entropy_context
                    // using an offset (see set_entropy_context). In that case, the contexts under xd would point to the start of the frame/sb. Here the
                    // offset are applied before setting the contexts under pd, so no additional offsets are necessary (they are essentially applied above).
                    xd->plane[0].above_entropy_context = xd->above_entropy_context[0];
                    xd->plane[0].left_entropy_context  = xd->left_entropy_context[0];
                    xd->plane[1].above_entropy_context = xd->above_entropy_context[1];
                    xd->plane[1].left_entropy_context  = xd->left_entropy_context[1];
                    xd->plane[2].above_entropy_context = xd->above_entropy_context[2];
                    xd->plane[2].left_entropy_context  = xd->left_entropy_context[2];

#if USE_REAL_COEFFS
                    // Copy coeffs from encdec
                    cb_coef_buff->eobs[0][0] = sb_ptr->ptree->blk_data[0]->eob.y[0];
                    cb_coef_buff->eobs[1][0] = sb_ptr->ptree->blk_data[0]->eob.u[0];
                    cb_coef_buff->eobs[2][0] = sb_ptr->ptree->blk_data[0]->eob.v[0];

                    svt_memcpy(cb_coef_buff->tcoeff[0],
                               pcs->ppcs->enc_dec_ptr->quantized_coeff[sb_index]->y_buffer,
                               64 * 64 * sizeof(tran_low_t));
                    svt_memcpy(cb_coef_buff->tcoeff[1],
                               pcs->ppcs->enc_dec_ptr->quantized_coeff[sb_index]->u_buffer,
                               64 * 64 * sizeof(tran_low_t));
                    svt_memcpy(cb_coef_buff->tcoeff[2],
                               pcs->ppcs->enc_dec_ptr->quantized_coeff[sb_index]->v_buffer,
                               64 * 64 * sizeof(tran_low_t));
#else
                    cb_coef_buff->eobs[0][0] = 0;
                    cb_coef_buff->eobs[1][0] = 0;
                    cb_coef_buff->eobs[2][0] = 0;
#endif
                    // End temporary initializations
#endif

                    svt_avm_write_modes_sb(av2cm,
                                           x,
                                           context_ptr,
                                           pcs,
                                           tile_idx,
                                           pcs->ec_info[tile_idx]->ec,
                                           //coeff_picture_ptr,
                                           sb_ptr->ptree,
                                           sb_origin_y >> MI_SIZE_LOG2,
                                           sb_origin_x >> MI_SIZE_LOG2,
                                           av2cm->sb_size);
                    free(cb_coef_buff);
                }
            }
        }
        bool pic_ready = true;

        // Current tile ready
        avm_stop_encode(&pcs->ec_info[tile_idx]->ec->ec_writer);

        svt_block_on_mutex(pcs->entropy_coding_pic_mutex);
        pcs->ec_info[tile_idx]->entropy_coding_tile_done = true;
        for (uint16_t i = 0; i < tile_cnt; i++) {
            if (pcs->ec_info[i]->entropy_coding_tile_done == false) {
                pic_ready = false;
                break;
            }
        }
        svt_release_mutex(pcs->entropy_coding_pic_mutex);
        if (pic_ready) {
            if (pcs->ppcs->superres_total_recode_loop == 0) {
                // Release the reference Pictures from both lists
                for (REF_FRAME_MINUS1 ref = LAST; ref < ALT + 1; ref++) {
                    const uint8_t list_idx = get_list_idx(ref + 1);
                    const uint8_t ref_idx  = get_ref_frame_idx(ref + 1);
                    if (pcs->ref_pic_ptr_array[list_idx][ref_idx] != NULL) {
                        svt_release_object(pcs->ref_pic_ptr_array[list_idx][ref_idx]);
                    }
                }

                //free palette data
                if (pcs->tile_tok[0][0]) {
                    EB_FREE_ARRAY(pcs->tile_tok[0][0]);
                }
            }
            frame_entropy_done = true;
        }

        if (frame_entropy_done) {
            if (pcs->ppcs->valid_qindex_area) {
                pcs->ppcs->avg_qp = ((pcs->ppcs->tot_qindex / pcs->ppcs->valid_qindex_area) + 2) >> 2;
            }
            // Get Empty Entropy Coding Results
            svt_get_empty_object(context_ptr->entropy_coding_output_fifo_ptr, &entropy_coding_results_wrapper_ptr);
            entropy_coding_results_ptr = (EntropyCodingResults*)entropy_coding_results_wrapper_ptr->object_ptr;
            entropy_coding_results_ptr->pcs_wrapper = rest_results->pcs_wrapper;

            // Post EntropyCoding Results
            svt_post_full_object(entropy_coding_results_wrapper_ptr);
        }

        // Release Mode Decision Results
        svt_release_object(rest_results_wrapper);
    }

    return NULL;
}
