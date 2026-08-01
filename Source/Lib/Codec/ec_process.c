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

static void rest_context_dctor(Ptr p) {
    ThreadContext*        thread_ctx = (ThreadContext*)p;
    EntropyCodingContext* obj        = (EntropyCodingContext*)thread_ctx->priv;
    SVT_FREE(obj->av2x);
    SVT_FREE_ARRAY(obj);
}

/******************************************************
 * Enc Dec Context Constructor
 ******************************************************/
SvtErrorType svt_aom_entropy_coding_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                 int index) {
    EntropyCodingContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = rest_context_dctor;

    context_ptr->is_16bit = enc_handle_ptr->scs_instance->scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;

    SVT_CALLOC(context_ptr->av2x, 1, sizeof(*context_ptr->av2x));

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
    // Zero-init so libavm's get_txb_ctx reads 0 (no-neighbour) at boundaries
    // instead of the 0xFF sentinel used by SVT's svt_aom_get_txb_ctx.
    svt_aom_neighbor_array_unit_reset_zero(pcs->partition_context_na[tile_idx]);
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

        AV2_COMMON* cm = pcs->ppcs->av2_cm;
        if (cm->features.primary_ref_frame == PRIMARY_REF_NONE ||
            cm->features.cross_frame_context == CROSS_FRAME_CONTEXT_DISABLED) {
            cm->fc = ec->fc;
            svt_av2_set_default_frame_contexts(cm);
        } else {
            // primary ref stored as REF_FRAME_MINUS1, while get_list_idx/get_ref_frame_idx take arg of ref frame
            // Therefore, add 1 to the primary ref frame (e.g. LAST --> SV1_LAST_FRAME)
            uint8_t          list_idx = get_list_idx(cm->features.primary_ref_frame + 1);
            uint8_t          ref_idx  = get_ref_frame_idx(cm->features.primary_ref_frame + 1);
            ReferenceObject* ref      = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx][ref_idx]->object_ptr;
            svt_memcpy(ec->fc, &ref->frame_context, sizeof(FRAME_CONTEXT));
            cm->fc = ec->fc;

            // see get_primary_ref_frame_buf
            int ref_frame_used = PRIMARY_REF_NONE;
            int map_idx        = INVALID_IDX; // map_idx is the dpb_idx
            get_secondary_reference_frame_idx(cm, &ref_frame_used, &map_idx);
            if (ref_frame_used != PRIMARY_REF_NONE) {
                list_idx = get_list_idx(ref_frame_used + 1); // offset b/c LAST --> SV1_LAST_FRAME
                ref_idx  = get_ref_frame_idx(ref_frame_used + 1);
                ref      = (ReferenceObject*)pcs->ref_pic_ptr_array[list_idx][ref_idx]->object_ptr;
                avg_primary_secondary_references(cm, ref_frame_used, &ref->frame_context);
            }
        }

        entropy_coding_reset_neighbor_arrays(pcs, tile_idx);
    }
}

#if USE_REAL_COEFFS
// ---------------------------------------------------------------------------
// copy_coeff_eob_from_ptree
//
// Traverses the AV2 partition tree and, for each PARTITION_NONE leaf, copies:
//   tcoeff : quantized coefficients from quantized_coeff[sb_index] to
//             coeff_buffer_base[sb_index].tcoeff, using the libavm cb_offset
//             convention (chroma destination indexed by luma area, not chroma
//             area).
//   eobs   : from blk_data->eob to coeff_buffer_base[sb_index].eobs.
//
// coeff_offset_y  : running luma-area offset in samples (in-out).
// coeff_offset_uv : running chroma-area offset in samples (in-out).
// ---------------------------------------------------------------------------
static void copy_coeff_eob_from_ptree(PictureControlSet* pcs, uint32_t sb_index, const PARTITION_TREE* ptree,
                                      BLOCK_SIZE bsize, int* coeff_offset_y, int* coeff_offset_uv) {
    if (!ptree) {
        return;
    }

    if (ptree->partition == PARTITION_NONE) {
        const EcBlkStruct* blk_data = ptree->blk_data;
        if (blk_data) {
            CB_COEFF_BUFFER*   cb         = &pcs->coeff_buffer_base[sb_index];
            PictureBufferDesc* qc         = pcs->ppcs->enc_dec_ptr->quantized_coeff[sb_index];
            const int          luma_off   = *coeff_offset_y;
            const int          chroma_off = *coeff_offset_uv;

            // Block pixel dimensions
            const int blk_w    = block_size_wide[bsize];
            const int blk_h    = block_size_high[bsize];
            const int blk_area = blk_w * blk_h;

            // Chroma area (assumes 4:2:0 subsampling)
            const int chroma_area = (blk_w >> 1) * (blk_h >> 1);

            // --- Copy luma coefficients ---
            // Both source (quantized_coeff->y_buffer) and destination
            // (tcoeff[0]) use the same luma-area offset convention.
            svt_memcpy(cb->tcoeff[0] + luma_off,
                       (const tran_low_t*)qc->y_buffer + luma_off,
                       (size_t)blk_area * sizeof(tran_low_t));

            // --- Copy chroma coefficients ---
            // Source (quantized_coeff) uses chroma-area offset; destination
            // (coeff_buffer_base) uses luma-area offset (libavm convention).
            svt_memcpy(cb->tcoeff[1] + luma_off,
                       (const tran_low_t*)qc->u_buffer + chroma_off,
                       (size_t)chroma_area * sizeof(tran_low_t));
            svt_memcpy(cb->tcoeff[2] + luma_off,
                       (const tran_low_t*)qc->v_buffer + chroma_off,
                       (size_t)chroma_area * sizeof(tran_low_t));

            // --- Copy EOBs ---
            // txb_off indexes into eobs[] using the luma-area / 16 convention.
            const int txb_off    = luma_off / (TX_SIZE_W_MIN * TX_SIZE_H_MIN);
            cb->eobs[0][txb_off] = blk_data->eob.y[0];
            cb->eobs[1][txb_off] = blk_data->eob.u[0];
            cb->eobs[2][txb_off] = blk_data->eob.v[0];

            *coeff_offset_y += block_size_wide[bsize] * block_size_high[bsize];
            *coeff_offset_uv += (block_size_wide[bsize] >> 1) * (block_size_high[bsize] >> 1);
        }
    } else {
        const BLOCK_SIZE subsize = get_partition_subsize(bsize, ptree->partition);
        switch (ptree->partition) {
        case PARTITION_HORZ:
        case PARTITION_VERT:
            copy_coeff_eob_from_ptree(pcs, sb_index, ptree->sub_tree[0], subsize, coeff_offset_y, coeff_offset_uv);
            copy_coeff_eob_from_ptree(pcs, sb_index, ptree->sub_tree[1], subsize, coeff_offset_y, coeff_offset_uv);
            break;
        case PARTITION_SPLIT:
            copy_coeff_eob_from_ptree(pcs, sb_index, ptree->sub_tree[0], subsize, coeff_offset_y, coeff_offset_uv);
            copy_coeff_eob_from_ptree(pcs, sb_index, ptree->sub_tree[1], subsize, coeff_offset_y, coeff_offset_uv);
            copy_coeff_eob_from_ptree(pcs, sb_index, ptree->sub_tree[2], subsize, coeff_offset_y, coeff_offset_uv);
            copy_coeff_eob_from_ptree(pcs, sb_index, ptree->sub_tree[3], subsize, coeff_offset_y, coeff_offset_uv);
            break;
        default:
            assert(0 && "Unexpected partition type in AV2 ptree");
            break;
        }
    }
}
#endif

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
    ThreadContext*        thread_ctx  = (ThreadContext*)input_ptr;
    EntropyCodingContext* context_ptr = (EntropyCodingContext*)thread_ctx->priv;

    // Input
    ObjectWrapper* rest_results_wrapper;

    // Output
    ObjectWrapper*        entropy_coding_results_wrapper_ptr;
    EntropyCodingResults* entropy_coding_results_ptr;

    for (;;) {
        // Get Mode Decision Results
        SVT_GET_FULL_OBJECT(context_ptr->enc_dec_input_fifo_ptr, &rest_results_wrapper);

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
                    uint16_t sb_index     = (uint16_t)((x_sb_index + tile_sb_start_x) +
                                                   (y_sb_index + tile_sb_start_y) * pic_width_in_sb);
                    context_ptr->sb_index = sb_index;
                    SuperBlock* sb_ptr    = pcs->sb_ptr_array[sb_index];

                    const uint32_t sb_origin_x = (x_sb_index + tile_sb_start_x) << sb_size_log2;
                    const uint32_t sb_origin_y = (y_sb_index + tile_sb_start_y) << sb_size_log2;
                    if (x_sb_index == 0 && y_sb_index == 0) {
                        context_ptr->tok = pcs->tile_tok[tile_row][tile_col];
                    }

                    //PictureBufferDesc* coeff_picture_ptr = pcs->ppcs->enc_dec_ptr->quantized_coeff[sb_index];
                    //context_ptr->coded_area_sb    = 0;
                    //context_ptr->coded_area_sb_uv = 0;

                    av2_zero(context_ptr->is_mi_coded);
                    context_ptr->is_mi_coded_stride = pcs->ppcs->av2_cm->mib_size;

#if 1
                    // Start temporary initializations
                    int mi_row = sb_origin_y >> MI_SIZE_LOG2;
                    //int                    mi_col       = sb_origin_x >> MI_SIZE_LOG2;
                    AV2_COMMON*            av2cm        = pcs->ppcs->av2_cm;
                    MACROBLOCK* x = context_ptr->av2x;
                    MACROBLOCKD*           xd           = &x->e_mbd;
                    CB_COEFF_BUFFER*       cb_coef_buff = &pcs->coeff_buffer_base[context_ptr->sb_index];
                    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;
                    x->cb_coef_buff                 = cb_coef_buff;
                    x->mbmi_ext_frame               = &mbmi_ext_frame;
                    x->mbmi_ext_frame->cb_offset[0] = 0;
                    x->mbmi_ext_frame->cb_offset[1] = 0;
                    x->mbmi_ext_frame->cb_offset[2] = 0;
                    xd->is_mi_coded[0]              = context_ptr->is_mi_coded[0];
                    xd->is_mi_coded[1]              = context_ptr->is_mi_coded[1];
                    xd->is_mi_coded_stride          = context_ptr->is_mi_coded_stride;
                    xd->tree_type                   = SHARED_PART;
                    xd->current_base_qindex         = av2cm->quant_params.base_qindex;
                    xd->tile_ctx                    = pcs->ec_info[tile_idx]->ec->fc;
                    xd->tile.mi_row_start           = 0;
                    xd->tile.mi_col_start           = 0;
                    xd->tile.mi_row_end             = av2cm->mi_params.mi_rows;
                    xd->tile.mi_col_end             = av2cm->mi_params.mi_cols;
                    xd->above_right_mbmi            = NULL;
                    xd->bottom_left_mbmi            = NULL;
                    xd->is_chroma_ref               = 1;
                    xd->plane[0].subsampling_x      = 0;
                    xd->plane[0].subsampling_y      = 0;
                    xd->plane[1].subsampling_x      = 1;
                    xd->plane[1].subsampling_y      = 1;
                    xd->plane[2].subsampling_x      = 1;
                    xd->plane[2].subsampling_y      = 1;
                    xd->lossless[0]                 = 0;
                    xd->eob_u_flag                  = 0;

                    // Assign neighbour arrays for partition. The above partition context is with respect to the frame.
                    // The left partition context is with respect to the superblock (hence we apply an offset).
                    xd->above_partition_context[/*plane*/ 0] =
                        (PARTITION_CONTEXT*)pcs->partition_context_na[tile_idx]->top_array;
                    xd->left_partition_context[/*plane*/ 0] =
                        (PARTITION_CONTEXT*)(pcs->partition_context_na[tile_idx]->left_array);
                    // Mirror decoder's av2_zero_left_context: reset left partition context at
                    // the start of each new SB row (x_sb_index == 0) to prevent stale values
                    // from the last block of the previous row overflowing into this row's region.
                    // zero out the SB size, since these are pointers to a frame-level buffer, instead of MAX_MIB_SIZE.
                    // Must zero at offset (mi_row & MAX_MIB_MASK) because partition_plane_context
                    // accesses left_partition_context[mi_row & MAX_MIB_MASK], not index 0.
                    if (x_sb_index == 0) {
                        // TODO: is copying full SB height too much for blocks at the bottom boundary
                        // if larger SB sizes were used?
                        int bh = mi_size_high[av2cm->sb_size]; // granularity of array is mi size
                        memset(
                            xd->left_partition_context[0] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(PARTITION_CONTEXT));
                    }

                    // Assign neighbour arrays for TX. The above entropy context is with respect to the frame.
                    // The left entropy context array is wrt (mi_row & MAX_MIB_MASK), and therefore, requires an
                    // offset when zeroing out below. Referencing xd->left_entropy_context wrt (mi_row & MAX_MIB_MASK)
                    // is to maintain consistency with libavm.
                    xd->above_entropy_context[0] =
                        (ENTROPY_CONTEXT*)pcs->luma_dc_sign_level_coeff_na[tile_idx]->top_array;
                    xd->left_entropy_context[0] =
                        (ENTROPY_CONTEXT*)pcs->luma_dc_sign_level_coeff_na[tile_idx]->left_array;

                    xd->above_entropy_context[1] =
                        (ENTROPY_CONTEXT*)pcs->cb_dc_sign_level_coeff_na[tile_idx]->top_array;
                    xd->left_entropy_context[1] =
                        (ENTROPY_CONTEXT*)pcs->cb_dc_sign_level_coeff_na[tile_idx]->left_array;

                    xd->above_entropy_context[2] =
                        (ENTROPY_CONTEXT*)pcs->cr_dc_sign_level_coeff_na[tile_idx]->top_array;
                    xd->left_entropy_context[2] =
                        (ENTROPY_CONTEXT*)pcs->cr_dc_sign_level_coeff_na[tile_idx]->left_array;

                    // Mirror decoder's av2_zero_left_context: reset left entropy context at the
                    // start of each new SB row to prevent stale overflow values from the previous row.
                    // zero out the SB size, since these are pointers to a frame-level buffer, instead of MAX_MIB_SIZE.
                    // Luma: set_entropy_context accesses left_entropy_context[0][mi_row & MAX_MIB_MASK],
                    // so zero at that offset (same issue as partition context above).
                    // UV (planes 1,2): indexing halves the offset, so the existing base-0 zero covers the
                    // actual access range — no offset adjustment needed.
                    if (x_sb_index == 0) {
                        // TODO: is copying full SB height too much for blocks at the bottom boundary
                        // if larger SB sizes were used?
                        int bh = mi_size_high[av2cm->sb_size]; // granularity of array is mi size
                        memset(xd->left_entropy_context[0] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(ENTROPY_CONTEXT));
                        // NB chroma neighbour arrays are allocated with the same size as the luma arrays, so offsetting
                        // with mi_row (with no subsampling) is ok, even for small pics. The chroma arrays are accessed
                        // with idx chroma_ref_info->mi_row_chroma_base, which is set to mi_row, so the offset below is ok.
                        memset(xd->left_entropy_context[1] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(ENTROPY_CONTEXT));
                        memset(xd->left_entropy_context[2] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(ENTROPY_CONTEXT));
                    }

                    // set_entropy_context (in write_modes_b) will set pd->above/left_entropy_context
                    // per-block using (mi_col, mi_row & MAX_MIB_MASK), so these initial values are
                    // overridden before use. Still set them for consistency.
                    //xd->plane[0].above_entropy_context = xd->above_entropy_context[0] + mi_col;
                    //xd->plane[0].left_entropy_context  = xd->left_entropy_context[0]; // left array wrt SB, so no offset
                    //xd->plane[1].above_entropy_context = xd->above_entropy_context[1] + (mi_col >> 1);
                    //xd->plane[1].left_entropy_context  = xd->left_entropy_context[1]; // left array wrt SB, so no offset
                    //xd->plane[2].above_entropy_context = xd->above_entropy_context[2] + (mi_col >> 1);
                    //xd->plane[2].left_entropy_context  = xd->left_entropy_context[2]; // left array wrt SB, so no offset

                    // End temporary initializations
#endif

                    // sb_ptr->ptree is already AV2-conformant at this point: it was built directly
                    // in AV2 form by svt_aom_encode_sb (coding_loop.c) during EncDec, from an
                    // AV2-shaped PC_TREE_AV2 (see svt_aom_convert_pc_tree_av1_to_av2), so no
                    // AV1->AV2 conversion is needed here anymore.
                    PARTITION_TREE* av2_ptree = sb_ptr->ptree;

#if USE_REAL_COEFFS
                    // Copy quantized coefficients and EOBs from SVT structures into
                    // the AV2 CB_COEFF_BUFFER consumed by the entropy coder.
                    {
                        int coeff_offset_y  = 0;
                        int coeff_offset_uv = 0;
                        copy_coeff_eob_from_ptree(
                            pcs, sb_index, av2_ptree, av2cm->sb_size, &coeff_offset_y, &coeff_offset_uv);
                    }
#else
                    memset(cb_coef_buff->eobs, 0, sizeof(cb_coef_buff->eobs));
#endif

                    if (x_sb_index == 0 && y_sb_index == 0) {
                        int num_filter_classes[MAX_MB_PLANE];
                        for (int lp = 0; lp < MAX_MB_PLANE; ++lp) {
                            num_filter_classes[lp] = av2cm->rst_info[lp].num_filter_classes > 0
                                ? av2cm->rst_info[lp].num_filter_classes
                                : 1;
                        }
                        av2_reset_loop_restoration(xd, 0, MAX_MB_PLANE, num_filter_classes);
                    }

                    svt_avm_write_modes_sb(av2cm,
                                           x,
                                           context_ptr,
                                           pcs,
                                           tile_idx,
                                           pcs->ec_info[tile_idx]->ec,
                                           //coeff_picture_ptr,
                                           av2_ptree,
                                           sb_origin_y >> MI_SIZE_LOG2,
                                           sb_origin_x >> MI_SIZE_LOG2,
                                           av2cm->sb_size);

                    av2_free_ptree_recursive(av2_ptree);
                    sb_ptr->ptree = NULL;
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
                SVT_FREE_ARRAY(pcs->tile_tok[0][0]);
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
