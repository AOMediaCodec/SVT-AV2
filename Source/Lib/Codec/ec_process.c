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

// ---------------------------------------------------------------------------
// AV1->AV2 partition-tree conversion
//
// AV2 only allows PARTITION_SPLIT for BLOCK_128X128 and BLOCK_256X256.
// For smaller block sizes the SVT encoder may still choose PARTITION_SPLIT,
// so we convert each such node into PARTITION_HORZ with two PARTITION_VERT
// children.  All PARTITION_NONE leaf nodes simply share the blk_data pointer
// from the original tree; no deep copies of block data are performed.
// ---------------------------------------------------------------------------
// Convert an AV1 ptree to an AV2-conformant ptree.
// 'bsize' is the AV2 BLOCK_SIZE for the current node (passed by the caller).
static PARTITION_TREE* copy_ptree_av1_to_av2(const PARTITION_TREE* src, PARTITION_TREE* parent, int index,
                                             BLOCK_SIZE bsize, const AV2_COMMON* av2cm) {
    if (!src || src->mi_row >= av2cm->mi_params.mi_rows || src->mi_col >= av2cm->mi_params.mi_cols) {
        return NULL;
    }

    PARTITION_TREE* dst = av2_alloc_ptree_node(parent, index);

    // Copy metadata from the source node.
    dst->region_type     = src->region_type;
    dst->chroma_ref_info = src->chroma_ref_info;
    dst->bsize           = src->bsize;
    dst->mi_row          = src->mi_row;
    dst->mi_col          = src->mi_col;
    dst->is_settled      = src->is_settled;
    dst->partition1      = src->partition1;

    const PARTITION_TYPE av1_partition = src->partition1;

    PARTITION_TYPE derived_partition = PARTITION_INVALID;
    {
        const int ssx     = av2cm->seq_params.subsampling_x;
        const int ssy     = av2cm->seq_params.subsampling_y;
        derived_partition = av2_get_normative_forced_partition_type(
            &av2cm->mi_params, SHARED_PART, ssx, ssy, src->mi_row, src->mi_col, bsize, NULL);

        bool partition_allowed[ALL_PARTITION_TYPES];
        init_allowed_partitions_for_signaling(partition_allowed,
                                              av2cm,
                                              SHARED_PART,
                                              (parent ? parent->region_type : INTRA_REGION),
                                              src->mi_row,
                                              src->mi_col,
                                              ssx,
                                              ssy,
                                              bsize,
                                              &src->chroma_ref_info);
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
        //   sub_tree[0]=TL  sub_tree[1]=TR
        //   sub_tree[2]=BL  sub_tree[3]=BR
        const bool use_vert_first = (derived_partition == PARTITION_VERT);

        if (use_vert_first) {
            //   dst (PARTITION_VERT, bsize)
            //   ├── left_horz  (PARTITION_HORZ, vert_subsize) → TL, BL
            //   └── right_horz (PARTITION_HORZ, vert_subsize) → TR, BR
            dst->partition = PARTITION_VERT;

            const BLOCK_SIZE vert_subsize = get_partition_subsize(bsize, PARTITION_VERT);
            const BLOCK_SIZE horz_subsize = get_partition_subsize(vert_subsize, PARTITION_HORZ);
            const int        hbs_w        = mi_size_wide[bsize] / 2;

            PARTITION_TREE* left_horz  = av2_alloc_ptree_node(dst, 0);
            left_horz->partition       = PARTITION_HORZ;
            left_horz->region_type     = src->region_type;
            left_horz->chroma_ref_info = src->chroma_ref_info;
            left_horz->mi_row          = src->mi_row;
            left_horz->mi_col          = src->mi_col;
            left_horz->bsize           = SV1_get_partition_subsize(src->bsize, SV1_PARTITION_HORZ);

            PARTITION_TREE* right_horz  = av2_alloc_ptree_node(dst, 1);
            right_horz->partition       = PARTITION_HORZ;
            right_horz->region_type     = src->region_type;
            right_horz->chroma_ref_info = src->chroma_ref_info;
            right_horz->mi_row          = src->mi_row;
            right_horz->mi_col          = src->mi_col + hbs_w;
            right_horz->bsize           = SV1_get_partition_subsize(src->bsize, SV1_PARTITION_HORZ);

            dst->sub_tree[0] = left_horz;
            dst->sub_tree[1] = right_horz;

            left_horz->sub_tree[0]  = copy_ptree_av1_to_av2(src->sub_tree[0], left_horz, 0, horz_subsize, av2cm);
            left_horz->sub_tree[1]  = copy_ptree_av1_to_av2(src->sub_tree[2], left_horz, 1, horz_subsize, av2cm);
            right_horz->sub_tree[0] = copy_ptree_av1_to_av2(src->sub_tree[1], right_horz, 0, horz_subsize, av2cm);
            right_horz->sub_tree[1] = copy_ptree_av1_to_av2(src->sub_tree[3], right_horz, 1, horz_subsize, av2cm);
        } else {
            //   dst (PARTITION_HORZ, bsize)
            //   ├── top_vert (PARTITION_VERT, horz_subsize)  → TL, TR
            //   └── bot_vert (PARTITION_VERT, horz_subsize)  → BL, BR
            dst->partition = PARTITION_HORZ;

            const BLOCK_SIZE horz_subsize = get_partition_subsize(bsize, PARTITION_HORZ);
            const BLOCK_SIZE vert_subsize = get_partition_subsize(horz_subsize, PARTITION_VERT);
            const int        hbs_h        = mi_size_high[bsize] / 2;

            PARTITION_TREE* top_vert  = av2_alloc_ptree_node(dst, 0);
            top_vert->partition       = PARTITION_VERT;
            top_vert->region_type     = src->region_type;
            top_vert->chroma_ref_info = src->chroma_ref_info;
            top_vert->mi_row          = src->mi_row;
            top_vert->mi_col          = src->mi_col;
            top_vert->bsize           = SV1_get_partition_subsize(src->bsize, SV1_PARTITION_VERT);

            PARTITION_TREE* bot_vert  = av2_alloc_ptree_node(dst, 1);
            bot_vert->partition       = PARTITION_VERT;
            bot_vert->region_type     = src->region_type;
            bot_vert->chroma_ref_info = src->chroma_ref_info;
            bot_vert->mi_row          = src->mi_row + hbs_h;
            bot_vert->mi_col          = src->mi_col;
            bot_vert->bsize           = SV1_get_partition_subsize(src->bsize, SV1_PARTITION_VERT);

            dst->sub_tree[0] = top_vert;
            dst->sub_tree[1] = bot_vert;

            top_vert->sub_tree[0] = copy_ptree_av1_to_av2(src->sub_tree[0], top_vert, 0, vert_subsize, av2cm);
            top_vert->sub_tree[1] = copy_ptree_av1_to_av2(src->sub_tree[1], top_vert, 1, vert_subsize, av2cm);
            bot_vert->sub_tree[0] = copy_ptree_av1_to_av2(src->sub_tree[2], bot_vert, 0, vert_subsize, av2cm);
            bot_vert->sub_tree[1] = copy_ptree_av1_to_av2(src->sub_tree[3], bot_vert, 1, vert_subsize, av2cm);
        }
    } else if (av1_partition == SV1_PARTITION_SPLIT) {
        // PARTITION_SPLIT is valid in AV2 for this bsize; recurse into all 4 children.
        dst->partition                     = PARTITION_SPLIT;
        const BLOCK_SIZE child_bsize_split = get_partition_subsize(bsize, PARTITION_SPLIT);
        for (int i = 0; i < 4; ++i) {
            if (src->sub_tree[i]) {
                dst->sub_tree[i] = copy_ptree_av1_to_av2(src->sub_tree[i], dst, i, child_bsize_split, av2cm);
            }
        }
    } else if (av1_partition == SV1_PARTITION_HORZ) {
        // SVT HORZ partition: two vertically-stacked sub-blocks (top / bottom).
        // Each is a leaf in the SVT tree (blk_data[0/1]); create PARTITION_NONE
        // children in the AV2 tree.
        const BLOCK_SIZE horz_subsize = get_partition_subsize(bsize, PARTITION_HORZ);
        const int        hbs_h        = mi_size_high[bsize] / 2;

        dst->partition = PARTITION_HORZ;

        PARTITION_TREE* top  = av2_alloc_ptree_node(dst, 0);
        top->partition       = PARTITION_NONE;
        top->region_type     = src->region_type;
        top->chroma_ref_info = src->chroma_ref_info;
        top->bsize           = (BlockSize)horz_subsize;
        top->mi_row          = src->mi_row;
        top->mi_col          = src->mi_col;
        top->blk_data[0]     = src->blk_data[0];
        dst->sub_tree[0]     = top;

        PARTITION_TREE* bot  = av2_alloc_ptree_node(dst, 1);
        bot->partition       = PARTITION_NONE;
        bot->region_type     = src->region_type;
        bot->chroma_ref_info = src->chroma_ref_info;
        bot->bsize           = (BlockSize)horz_subsize;
        bot->mi_row          = src->mi_row + hbs_h;
        bot->mi_col          = src->mi_col;
        bot->blk_data[0]     = src->blk_data[1];
        dst->sub_tree[1]     = bot;
    } else if (av1_partition == SV1_PARTITION_VERT) {
        // SVT VERT partition: two horizontally-adjacent sub-blocks (left / right).
        // Each is a leaf in the SVT tree (blk_data[0/1]); create PARTITION_NONE
        // children in the AV2 tree.
        const BLOCK_SIZE vert_subsize = get_partition_subsize(bsize, PARTITION_VERT);
        const int        hbs_w        = mi_size_wide[bsize] / 2;

        dst->partition = PARTITION_VERT;

        PARTITION_TREE* left  = av2_alloc_ptree_node(dst, 0);
        left->partition       = PARTITION_NONE;
        left->region_type     = src->region_type;
        left->chroma_ref_info = src->chroma_ref_info;
        left->bsize           = (BlockSize)vert_subsize;
        left->mi_row          = src->mi_row;
        left->mi_col          = src->mi_col;
        left->blk_data[0]     = src->blk_data[0];
        dst->sub_tree[0]      = left;

        PARTITION_TREE* right  = av2_alloc_ptree_node(dst, 1);
        right->partition       = PARTITION_NONE;
        right->region_type     = src->region_type;
        right->chroma_ref_info = src->chroma_ref_info;
        right->bsize           = (BlockSize)vert_subsize;
        right->mi_row          = src->mi_row;
        right->mi_col          = src->mi_col + hbs_w;
        right->blk_data[0]     = src->blk_data[1];
        dst->sub_tree[1]       = right;
    } else {
        // no NSQ shapes supported right now
        assert(av1_partition == SV1_PARTITION_NONE);

        // Partition is valid in AV2 at this bsize. Part none has no children.
        dst->partition   = PARTITION_NONE;
        dst->blk_data[0] = src->blk_data[0];
    }

    return dst;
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
        const EcBlkStruct* blk_data = ptree->blk_data[0];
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
                        svt_av2_reset_loop_restoration(context_ptr);
                        context_ptr->tok = pcs->tile_tok[tile_row][tile_col];
                    }

                    //PictureBufferDesc* coeff_picture_ptr = pcs->ppcs->enc_dec_ptr->quantized_coeff[sb_index];
                    //context_ptr->coded_area_sb    = 0;
                    //context_ptr->coded_area_sb_uv = 0;

#if 1
                    // Start temporary initializations
                    int mi_row = sb_origin_y >> MI_SIZE_LOG2;
                    //int                    mi_col       = sb_origin_x >> MI_SIZE_LOG2;
                    AV2_COMMON*            av2cm        = pcs->ppcs->av2_cm;
                    MACROBLOCK             xc           = {0};
                    MACROBLOCK*            x            = &xc;
                    MACROBLOCKD*           xd           = &x->e_mbd;
                    CB_COEFF_BUFFER*       cb_coef_buff = &pcs->coeff_buffer_base[context_ptr->sb_index];
                    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;
                    x->cb_coef_buff                 = cb_coef_buff;
                    x->mbmi_ext_frame               = &mbmi_ext_frame;
                    x->mbmi_ext_frame->cb_offset[0] = 0;
                    x->mbmi_ext_frame->cb_offset[1] = 0;
                    x->mbmi_ext_frame->cb_offset[2] = 0;
                    xd->tree_type                   = SHARED_PART;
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

                    if (!frame_is_intra_only(av2cm)) {
                        sb_ptr->ptree->region_type = MIXED_INTER_INTRA_REGION;
                    } else {
                        sb_ptr->ptree->region_type = INTRA_REGION;
                    }
                    sb_ptr->ptree->chroma_ref_info.is_chroma_ref = true;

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

                    // Build an AV2-conformant partition tree from the AV1 tree.
                    // PARTITION_SPLIT is not valid in AV2 for blocks smaller
                    // than 128x128; copy_ptree_av1_to_av2 rewrites such nodes
                    // as PARTITION_HORZ + two PARTITION_VERT subtrees.
                    PARTITION_TREE* av2_ptree = copy_ptree_av1_to_av2(sb_ptr->ptree, NULL, 0, av2cm->sb_size, av2cm);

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
