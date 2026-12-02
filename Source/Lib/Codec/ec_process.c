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
#include "coding_loop.h"
#include "rest_process.h"
#include "avm_compat/av2/common/entropymode.h"
#include "avm_compat/av2/common/pred_common.h"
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
SvtErrorType svt_aom_entropy_coding_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index,
                                                 int demux_index) {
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
    context_ptr->picture_demux_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->picture_demux_results_resource_ptr, demux_index);

    return SVT_ErrorNone;
}

/***********************************************
 * Entropy Coding Reset Neighbor Arrays
 ***********************************************/
static void entropy_coding_reset_neighbor_arrays(PictureControlSet* pcs, uint16_t tile_idx) {
    // Zero-init so libavm's get_txb_ctx reads 0 (no-neighbour) at boundaries.
    svt_aom_neighbor_array_unit_reset_zero(pcs->partition_context_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->partition_context_na_chroma[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->luma_dc_sign_level_coeff_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->cb_dc_sign_level_coeff_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->cr_dc_sign_level_coeff_na[tile_idx]);
}

// Load the frame context the tile is coded from: the primary ref frame context averaged with the secondary one
// (libavm get_primary_ref_frame_buf / avg_primary_secondary_references), or the default contexts when there is no
// primary ref frame or cross-frame contexts are disabled
static void load_tile_frame_context(PictureControlSet* pcs, EntropyCoder* ec) {
    AV2_COMMON* cm = pcs->ppcs->av2_cm;
    if (cm->features.primary_ref_frame == PRIMARY_REF_NONE ||
        cm->features.cross_frame_context == CROSS_FRAME_CONTEXT_DISABLED) {
        cm->fc = ec->fc;
        svt_av2_set_default_frame_contexts(cm);
    } else {
        ReferenceObject* ref = (ReferenceObject*)pcs->ref_pic_ptr_array[cm->features.primary_ref_frame]->object_ptr;
        svt_memcpy(ec->fc, &ref->frame_context, sizeof(FRAME_CONTEXT));
        cm->fc = ec->fc;

        // see get_primary_ref_frame_buf
        int ref_frame_used = PRIMARY_REF_NONE;
        int map_idx        = INVALID_IDX; // map_idx is the dpb_idx
        get_secondary_reference_frame_idx(cm, &ref_frame_used, &map_idx);
        if (ref_frame_used != PRIMARY_REF_NONE) {
            ref = (ReferenceObject*)pcs->ref_pic_ptr_array[ref_frame_used]->object_ptr;
            avg_primary_secondary_references(cm, ref_frame_used, &ref->frame_context);
        }
    }
}

/**************************************************
 * Reset Entropy Coding Picture
 **************************************************/
static void reset_entropy_coding_picture(EntropyCodingContext* ctx, PictureControlSet* pcs, SequenceControlSet* scs) {
    PictureParentControlSet* ppcs     = pcs->ppcs;
    const uint16_t           tile_cnt = ppcs->av1_cm->tiles_info.tile_rows * ppcs->av1_cm->tiles_info.tile_cols;
    ctx->is_16bit                     = scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT;
    // Drop allow_intrabc when no block of the frame used IntraBC, so the intra blocks of the
    // frame do not signal use_intrabc (Single-tile only).
    AV2_COMMON* av2cm = ppcs->av2_cm;
    if (tile_cnt == 1 && av2cm->features.allow_intrabc) {
        const CommonModeInfoParams* const mip  = &av2cm->mi_params;
        int                               used = 0;
        for (int r = 0; r < mip->mi_rows && !used; ++r) {
            for (int c = 0; c < mip->mi_cols; ++c) {
                const MB_MODE_INFO* const m = mip->mi_grid_base[r * mip->mi_stride + c];
                if (m && (m->use_intrabc[0] || m->use_intrabc[1])) {
                    used = 1;
                    break;
                }
            }
        }
        if (!used) {
            av2cm->features.allow_intrabc        = 0;
            av2cm->features.allow_global_intrabc = 0;
            av2cm->features.allow_local_intrabc  = 0;
        }
    }

    // pass the ent
    for (uint16_t tile_idx = 0; tile_idx < tile_cnt; tile_idx++) {
#if CDF_MD_EC_DBG
        if (tile_idx == 0) {
            cdf_dbg_reset_read_all();
        }
#endif
        EntropyCoder*        ec                   = pcs->ec_info[tile_idx]->ec;
        OutputBitstreamUnit* output_bitstream_ptr = ec->ec_output_bitstream_ptr;
        //****************************************************************//
        ec->ec_writer.allow_update_cdf = !pcs->ppcs->av2_cm->features.disable_cdf_update;
        avm_start_encode(&ec->ec_writer, output_bitstream_ptr->buffer_av1);
        // ADD Reset here

        load_tile_frame_context(pcs, ec);

        entropy_coding_reset_neighbor_arrays(pcs, tile_idx);
    }

    // Primary ref frame search: code every tile once per candidate primary ref frame (pri_ref_search_code_tile), then
    // once more with the selected one when all the tiles are done (pri_ref_search_finalize). Not for bridge frames,
    // which may not signal a primary ref frame
    const AV2_COMMON* cm   = ppcs->av2_cm;
    pcs->pri_ref_cand_pass = pcs->pri_ref_search && !svt_aom_is_pic_skipped(ppcs) && !pcs->tip_first_skip &&
        cm->features.primary_ref_frame != PRIMARY_REF_NONE &&
        cm->features.cross_frame_context != CROSS_FRAME_CONTEXT_DISABLED && !cm->bridge_frame_info.is_bridge_frame;
}

// Code the SBs of one tile into the tile's range coder (the writer must be started, and the tile coding state reset)
static void encode_tile(EntropyCodingContext* context_ptr, PictureControlSet* pcs, uint16_t tile_idx) {
    SequenceControlSet* scs = pcs->scs;
    Av1Common* const    cm  = pcs->ppcs->av1_cm;

    const uint32_t sb_size         = block_size_wide[svt_aom_get_frame_sb_bsize(scs, pcs->slice_type)];
    const uint8_t  sb_size_log2    = (uint8_t)svt_log2f(sb_size);
    const uint8_t  mi_sb_size_log2 = (uint8_t)pcs->ppcs->av2_cm->mib_size_log2;
    const uint32_t pic_width_in_sb = (pcs->ppcs->aligned_width + sb_size - 1) >> sb_size_log2;
    const uint16_t tile_col        = tile_idx % cm->tiles_info.tile_cols;
    const uint16_t tile_row        = tile_idx / cm->tiles_info.tile_cols;
    const uint16_t tile_sb_start_x = cm->tiles_info.tile_col_start_mi[tile_col] >> mi_sb_size_log2;
    const uint16_t tile_sb_start_y = cm->tiles_info.tile_row_start_mi[tile_row] >> mi_sb_size_log2;

    const uint16_t tile_width_in_sb = (cm->tiles_info.tile_col_start_mi[tile_col + 1] -
                                       cm->tiles_info.tile_col_start_mi[tile_col]) >>
        mi_sb_size_log2;
    const uint16_t tile_height_in_sb = (cm->tiles_info.tile_row_start_mi[tile_row + 1] -
                                        cm->tiles_info.tile_row_start_mi[tile_row]) >>
        mi_sb_size_log2;

    AV2_COMMON* av2cm = pcs->ppcs->av2_cm;
    MACROBLOCK* x     = context_ptr->av2x;
    memset(x, 0, sizeof(*x));
    MACROBLOCKD*           xd = &x->e_mbd;
    MB_MODE_INFO_EXT_FRAME mbmi_ext_frame;

    x->mbmi_ext_frame       = &mbmi_ext_frame;
    xd->current_base_qindex = av2cm->quant_params.base_qindex;
    for (uint32_t y_sb_index = 0; y_sb_index < tile_height_in_sb; ++y_sb_index) {
        for (uint32_t x_sb_index = 0; x_sb_index < tile_width_in_sb; ++x_sb_index) {
            uint16_t sb_index     = (uint16_t)((x_sb_index + tile_sb_start_x) +
                                               (y_sb_index + tile_sb_start_y) * pic_width_in_sb);
            context_ptr->sb_index = sb_index;
            SuperBlock* sb_ptr    = pcs->sb_ptr_array[sb_index];

            const uint32_t sb_origin_x = (x_sb_index + tile_sb_start_x) << sb_size_log2;
            const uint32_t sb_origin_y = (y_sb_index + tile_sb_start_y) << sb_size_log2;

            av2_zero(context_ptr->is_mi_coded);
            context_ptr->is_mi_coded_stride = pcs->ppcs->av2_cm->mib_size;

#if 1
            // Start temporary initializations
            int mi_row = sb_origin_y >> MI_SIZE_LOG2;
            //int                    mi_col       = sb_origin_x >> MI_SIZE_LOG2;
            CB_COEFF_BUFFER* cb_coef_buff   = &pcs->coeff_buffer_base[context_ptr->sb_index];
            x->cb_coef_buff                 = cb_coef_buff;
            x->mbmi_ext_frame->cb_offset[0] = 0;
            x->mbmi_ext_frame->cb_offset[1] = 0;
            x->mbmi_ext_frame->cb_offset[2] = 0;
            xd->is_mi_coded[0]              = context_ptr->is_mi_coded[0];
            xd->is_mi_coded[1]              = context_ptr->is_mi_coded[1];
            xd->is_mi_coded_stride          = context_ptr->is_mi_coded_stride;
            xd->tree_type                   = SHARED_PART;
            xd->global_motion               = av2cm->global_motion;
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
            xd->plane[1].subsampling_x      = av2cm->seq_params.subsampling_x;
            xd->plane[1].subsampling_y      = av2cm->seq_params.subsampling_y;
            xd->plane[2].subsampling_x      = av2cm->seq_params.subsampling_x;
            xd->plane[2].subsampling_y      = av2cm->seq_params.subsampling_y;
            xd->lossless[0]                 = 0;
            xd->eob_u_flag                  = 0;

            // Assign neighbour arrays for partition. The above partition context is with respect to the frame.
            // The left partition context is with respect to the superblock (hence we apply an offset).
            xd->above_partition_context[/*plane*/ 0] =
                (PARTITION_CONTEXT*)pcs->partition_context_na[tile_idx]->top_array;
            xd->left_partition_context[/*plane*/ 0] =
                (PARTITION_CONTEXT*)(pcs->partition_context_na[tile_idx]->left_array);
            // SDP chroma tree
            xd->above_partition_context[1] = (PARTITION_CONTEXT*)pcs->partition_context_na_chroma[tile_idx]->top_array;
            xd->left_partition_context[1] =
                (PARTITION_CONTEXT*)(pcs->partition_context_na_chroma[tile_idx]->left_array);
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
                memset(xd->left_partition_context[0] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(PARTITION_CONTEXT));
                memset(xd->left_partition_context[1] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(PARTITION_CONTEXT));
            }

            // Assign neighbour arrays for TX. The above entropy context is with respect to the frame.
            // The left entropy context array is wrt (mi_row & MAX_MIB_MASK), and therefore, requires an
            // offset when zeroing out below. Referencing xd->left_entropy_context wrt (mi_row & MAX_MIB_MASK)
            // is to maintain consistency with libavm.
            xd->above_entropy_context[0] = (ENTROPY_CONTEXT*)pcs->luma_dc_sign_level_coeff_na[tile_idx]->top_array;
            xd->left_entropy_context[0]  = (ENTROPY_CONTEXT*)pcs->luma_dc_sign_level_coeff_na[tile_idx]->left_array;

            xd->above_entropy_context[1] = (ENTROPY_CONTEXT*)pcs->cb_dc_sign_level_coeff_na[tile_idx]->top_array;
            xd->left_entropy_context[1]  = (ENTROPY_CONTEXT*)pcs->cb_dc_sign_level_coeff_na[tile_idx]->left_array;

            xd->above_entropy_context[2] = (ENTROPY_CONTEXT*)pcs->cr_dc_sign_level_coeff_na[tile_idx]->top_array;
            xd->left_entropy_context[2]  = (ENTROPY_CONTEXT*)pcs->cr_dc_sign_level_coeff_na[tile_idx]->left_array;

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
            // [0] shared (or SDP luma) tree; [1] SDP chroma tree
            PARTITION_TREE* av2_ptree = sb_ptr->ptree_root[0];

            // QP is constant inside an SB: carry the SB qindex to the entropy coder.
            x->qindex = sb_ptr->qindex;

#if !USE_REAL_COEFFS
            // Coefficients/EOBs are copied directly into pcs->coeff_buffer_base during EncDec
            // (see copy_coeff_eob_to_cb_buffer in coding_loop.c) when USE_REAL_COEFFS is set;
            // otherwise send 0 coeffs to the decoder (done to avoid CI issues).
            for (int plane = 0; plane < MAX_MB_PLANE; ++plane) {
                memset(cb_coef_buff->eobs[plane], 0, pcs->coeff_buffer_txb_cnt * sizeof(cb_coef_buff->eobs[plane][0]));
            }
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
                                   sb_ptr->ptree_root[1], // SDP chroma tree, NULL otherwise
                                   sb_origin_y >> MI_SIZE_LOG2,
                                   sb_origin_x >> MI_SIZE_LOG2,
                                   av2cm->sb_size);

            // The trees are needed again by the next primary ref search pass
            if (!pcs->pri_ref_cand_pass) {
                for (int t = 0; t < 2; t++) {
                    av2_free_ptree_recursive(sb_ptr->ptree_root[t]);
                    sb_ptr->ptree_root[t] = NULL;
                }
            }
        }
    }
}

// Reset the per-tile delta-q / delta-lf predictors and the above/left context arrays before (re)coding a tile
static void reset_tile_coding_state(PictureControlSet* pcs, uint16_t tile_idx) {
    entropy_coding_reset_neighbor_arrays(pcs, tile_idx);
}

// A primary ref frame candidate is a non-restricted inter frame that is not the BRU update ref (libavm primary ref
// frame search in encode_frame_to_data_rate)
static bool is_pri_ref_cand(const AV2_COMMON* cm, int ref) {
    if (ref >= cm->ref_frames_info.num_total_refs) {
        return false;
    }
    const int map_idx = get_ref_frame_map_idx(cm, ref);
    if (map_idx == INVALID_IDX) {
        return false;
    }
    const RefCntBuffer* buf = cm->ref_frame_map[map_idx];
    if (buf == NULL || buf->is_restricted) {
        return false;
    }
    if (cm->ref_frame_map_pairs[map_idx].frame_type != INTER_FRAME) {
        return false;
    }
    if (cm->bru.enabled && ref == cm->bru.update_ref_idx) {
        return false;
    }
    return true;
}

static SvtErrorType ec_stop_encode(EntropyCoder* ec) {
    avm_writer*          w      = &ec->ec_writer;
    OutputBitstreamUnit* unit   = (OutputBitstreamUnit*)ec->ec_output_bitstream_ptr;
    const uint32_t       offset = (uint32_t)(unit->buffer_av1 - unit->buffer_begin_av1);
    uint32_t             bytes  = 0;
    unsigned char*       data   = avm_od_ec_enc_done(&w->ec, &bytes);
    SvtErrorType         err    = data ? SVT_ErrorNone : SVT_ErrorInsufficientResources;
    if (data && bytes > unit->size - offset) {
        err = svt_realloc_output_bitstream_unit(unit, offset + bytes);
    }
    w->pos = 0;
    if (err == SVT_ErrorNone) {
        w->buffer = unit->buffer_av1;
        memcpy(w->buffer, data, bytes);
        w->pos = bytes;
    }
    avm_od_ec_enc_clear(&w->ec);
    return err;
}

// Primary ref frame search, tile part: code the tile once per candidate primary ref frame, from the frame context of
// that ref (without the secondary ref averaging, as libavm), and record the tile size of each candidate. The frame
// level selection and the final coding pass are done by pri_ref_search_finalize once all the tiles are done.
// The writer was started (and the tile coding state reset) for the first pass by reset_entropy_coding_picture.
static SvtErrorType pri_ref_search_code_tile(EntropyCodingContext* context_ptr, PictureControlSet* pcs,
                                             uint16_t tile_idx) {
    const AV2_COMMON* cm         = pcs->ppcs->av2_cm;
    EntropyTileInfo*  eti        = pcs->ec_info[tile_idx];
    EntropyCoder*     ec         = eti->ec;
    bool              first_pass = true;
    for (int ref = 0; ref < INTER_REFS_PER_FRAME; ref++) {
        eti->pri_ref_cand_size[ref] = UINT32_MAX;
        if (!is_pri_ref_cand(cm, ref)) {
            continue;
        }
        if (!first_pass) {
            reset_tile_coding_state(pcs, tile_idx);
            avm_start_encode(&ec->ec_writer, ((OutputBitstreamUnit*)ec->ec_output_bitstream_ptr)->buffer_av1);
        }
        first_pass = false;

        const ReferenceObject* ref_obj = (const ReferenceObject*)pcs->ref_pic_ptr_array[ref]->object_ptr;
        svt_memcpy(ec->fc, &ref_obj->frame_context, sizeof(FRAME_CONTEXT));
        assert(ec->fc->initialized);

        encode_tile(context_ptr, pcs, tile_idx);
        const SvtErrorType err = ec_stop_encode(ec);
        if (err != SVT_ErrorNone) {
            return err;
        }
        eti->pri_ref_cand_size[ref] = ec->ec_writer.pos;
    }
    if (first_pass) {
        // No candidate (not expected, the derived primary ref frame is an inter frame): release the started writer
        return ec_stop_encode(ec);
    }
    return SVT_ErrorNone;
}

// Primary ref frame search, frame part: select the candidate giving the smallest
// tile data over all the tiles plus its signalling cost in the frame header (ties keep the current primary ref frame),
// signal it when it differs from the derived one, then code all the tiles a last time from the selected primary ref
// frame context (averaged with the secondary one, as the decoder does).
// The signal_primary_ref_frame flag is written for every candidate, so only the PRIMARY_REF_BITS index written for a
// candidate other than the derived primary ref frame is counted (libavm compares the tile data only)
static SvtErrorType pri_ref_search_finalize(EntropyCodingContext* context_ptr, PictureControlSet* pcs,
                                            uint16_t tile_cnt) {
    AV2_COMMON* cm        = pcs->ppcs->av2_cm;
    int         best_ref  = -1;
    uint64_t    best_bits = UINT64_MAX;
    uint64_t    cur_bits  = UINT64_MAX;
    for (int ref = 0; ref < INTER_REFS_PER_FRAME; ref++) {
        if (!is_pri_ref_cand(cm, ref)) {
            continue;
        }
        uint64_t bits = ref == cm->features.derived_primary_ref_frame ? 0 : PRIMARY_REF_BITS;
        for (uint16_t tile_idx = 0; tile_idx < tile_cnt; tile_idx++) {
            bits += (uint64_t)pcs->ec_info[tile_idx]->pri_ref_cand_size[ref] << 3;
        }
        if (ref == cm->features.primary_ref_frame) {
            cur_bits = bits;
        }
        if (bits < best_bits) {
            best_bits = bits;
            best_ref  = ref;
        }
    }
    if (best_ref != -1 && best_ref != cm->features.primary_ref_frame && best_bits < cur_bits) {
        cm->features.primary_ref_frame = best_ref;
    }
    cm->features.signal_primary_ref_frame = cm->features.derived_primary_ref_frame != cm->features.primary_ref_frame;
    if (cm->features.signal_primary_ref_frame) {
        int tmp_ref_frame[2];
        choose_primary_secondary_ref_frame(cm, tmp_ref_frame, 1);
        cm->features.derived_primary_ref_frame   = tmp_ref_frame[0];
        cm->features.derived_secondary_ref_frame = tmp_ref_frame[1];
    }

    // Final pass: the per-block state (palette buffers, avg-QP, partition trees) is consumed now
    pcs->pri_ref_cand_pass = false;
    for (uint16_t tile_idx = 0; tile_idx < tile_cnt; tile_idx++) {
        EntropyCoder* ec = pcs->ec_info[tile_idx]->ec;
        reset_tile_coding_state(pcs, tile_idx);
        avm_start_encode(&ec->ec_writer, ((OutputBitstreamUnit*)ec->ec_output_bitstream_ptr)->buffer_av1);
        load_tile_frame_context(pcs, ec);
        encode_tile(context_ptr, pcs, tile_idx);
        const SvtErrorType err = ec_stop_encode(ec);
        if (err != SVT_ErrorNone) {
            return err;
        }
    }
    return SVT_ErrorNone;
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
SvtErrorType svt_aom_entropy_coding_kernel_iter(void* context) {
    // Context & SCS & PCS
    EntropyCodingContext* context_ptr = (EntropyCodingContext*)context;

    // Input
    ObjectWrapper* rest_results_wrapper = NULL;

    // Output
    ObjectWrapper*        entropy_coding_results_wrapper_ptr = NULL;
    ObjectWrapper*        output_recon_wrapper_ptr           = NULL;
    ObjectWrapper*        picture_demux_wrapper_ptr          = NULL;
    EntropyCodingResults* entropy_coding_results_ptr;

    // Get Mode Decision Results
    const SvtErrorType status = svt_get_full_object(context_ptr->enc_dec_input_fifo_ptr, &rest_results_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }

        RestResults*        rest_results = (RestResults*)rest_results_wrapper->object_ptr;
        PictureControlSet*  pcs          = (PictureControlSet*)rest_results->pcs_wrapper->object_ptr;
        SequenceControlSet* scs          = pcs->scs;
        uint16_t            tile_idx     = rest_results->tile_index;
        Av1Common* const    cm           = pcs->ppcs->av1_cm;
        const uint16_t      tile_cnt     = cm->tiles_info.tile_rows * cm->tiles_info.tile_cols;

#if CONFIG_SINGLE_THREAD_KERNEL
        if (scs->lp == 1 && tile_idx + 1 == tile_cnt) {
            SvtErrorType reserve_status = svt_get_empty_object(context_ptr->entropy_coding_output_fifo_ptr,
                                                               &entropy_coding_results_wrapper_ptr);
            if (reserve_status == SVT_ErrorNone && pcs->ppcs->av2_cm->seq_params.enable_tip &&
                scs->static_config.recon_enabled && !pcs->ppcs->is_alt_ref) {
                reserve_status = svt_get_empty_object(scs->enc_ctx->recon_output_fifo_ptr, &output_recon_wrapper_ptr);
            }
            if (reserve_status == SVT_ErrorNone && pcs->ppcs->av2_cm->seq_params.enable_tip &&
                svt_aom_pic_is_ref(pcs->ppcs)) {
                reserve_status = svt_get_empty_object(context_ptr->picture_demux_fifo_ptr, &picture_demux_wrapper_ptr);
            }
            if (reserve_status != SVT_ErrorNone) {
                if (picture_demux_wrapper_ptr != NULL) {
                    svt_release_object(picture_demux_wrapper_ptr);
                }
                if (output_recon_wrapper_ptr != NULL) {
                    svt_release_object(output_recon_wrapper_ptr);
                }
                if (entropy_coding_results_wrapper_ptr != NULL) {
                    svt_release_object(entropy_coding_results_wrapper_ptr);
                }
                return svt_handle_input_backpressure(
                    context_ptr->enc_dec_input_fifo_ptr, rest_results_wrapper, reserve_status);
            }
        }
#endif

        svt_block_on_mutex(pcs->entropy_coding_pic_mutex);
        if (pcs->entropy_coding_pic_reset_flag) {
            pcs->entropy_coding_pic_reset_flag = false;

            reset_entropy_coding_picture(context_ptr, pcs, scs);
        }
        svt_release_mutex(pcs->entropy_coding_pic_mutex);

        SvtErrorType ec_err;
        if (pcs->pri_ref_cand_pass) {
            ec_err = pri_ref_search_code_tile(context_ptr, pcs, tile_idx);
        } else {
            if (!svt_aom_is_pic_skipped(pcs->ppcs) && !pcs->tip_first_skip) {
                encode_tile(context_ptr, pcs, tile_idx);
            }
            // Current tile ready
            ec_err = ec_stop_encode(pcs->ec_info[tile_idx]->ec);
        }
        if (ec_err != SVT_ErrorNone) {
            svt_release_object(rest_results_wrapper);
            return ec_err;
        }
        bool pic_ready = true;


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
            if (pcs->pri_ref_cand_pass) {
                const SvtErrorType err = pri_ref_search_finalize(context_ptr, pcs, tile_cnt);
                if (err != SVT_ErrorNone) {
                    svt_release_object(rest_results_wrapper);
                    return err;
                }
            }
            if (pcs->ppcs->valid_qindex_area) {
                pcs->ppcs->avg_qp = ((pcs->ppcs->tot_qindex / pcs->ppcs->valid_qindex_area) + 2) >> 2;
            }

            //------------- TIP start
            PictureParentControlSet* ppcs         = pcs->ppcs;
            AV2_COMMON*              av2cm        = ppcs->av2_cm;
            const int                tip_selected = svt_av2_finalize_tip_mode(pcs);
            if (tip_selected < 0) {
                SVT_LOG("TIP output finalization failed; retaining normal coding.\n");
            }
            // Only the view-0 pictures publish their TIP-first state (the chain of a temporal layer)
            if (ppcs->view_id == 0) {
                svt_av2_tip_first_publish(pcs);
            }

            if (tip_selected <= 0) {
                for (uint16_t tile = 0; tile < tile_cnt; ++tile) {
                    svt_av2_reset_cdf_symbol_counters(pcs->ec_info[tile]->ec->fc);
                }
                av2cm->fc = pcs->ec_info[tile_cnt - 1]->ec->fc;
            }
            if (svt_aom_pic_is_ref(ppcs) && ppcs->ref_pic_wrapper) {
                ReferenceObject* ref = ppcs->ref_pic_wrapper->object_ptr;
                ref->frame_context   = *av2cm->fc;
            }

            av2cm->cur_frame->base_qindex  = av2cm->quant_params.base_qindex;
            av2cm->cur_frame->u_ac_delta_q = av2cm->quant_params.u_ac_delta_q;
            av2cm->cur_frame->v_ac_delta_q = av2cm->quant_params.v_ac_delta_q;

            if (av2cm->seq_params.enable_tip) {
                const SvtErrorType return_error = svt_av2_publish_reconstruction(
                    pcs, context_ptr->picture_demux_fifo_ptr, output_recon_wrapper_ptr, picture_demux_wrapper_ptr);
                if (return_error != SVT_ErrorNone) {
                    if (entropy_coding_results_wrapper_ptr != NULL) {
                        svt_release_object(entropy_coding_results_wrapper_ptr);
                    }
                    svt_release_object(rest_results_wrapper);
                    return return_error;
                }
            }
            //------------- TIP done

            // Get Empty Entropy Coding Results
            SvtErrorType return_error = SVT_ErrorNone;
            if (entropy_coding_results_wrapper_ptr == NULL) {
                return_error = svt_get_empty_object(context_ptr->entropy_coding_output_fifo_ptr,
                                                    &entropy_coding_results_wrapper_ptr);
                if (return_error != SVT_ErrorNone) {
                    svt_release_object(rest_results_wrapper);
                    return return_error;
                }
            }
            entropy_coding_results_ptr = (EntropyCodingResults*)entropy_coding_results_wrapper_ptr->object_ptr;
            entropy_coding_results_ptr->pcs_wrapper = rest_results->pcs_wrapper;

            // Post EntropyCoding Results
            return_error = svt_post_full_object(entropy_coding_results_wrapper_ptr);
            if (return_error != SVT_ErrorNone) {
                svt_release_object(entropy_coding_results_wrapper_ptr);
                svt_release_object(rest_results_wrapper);
                return return_error;
            }
        }

        // Release Mode Decision Results
        svt_release_object(rest_results_wrapper);
        return SVT_ErrorNone;
}

void* svt_aom_entropy_coding_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_entropy_coding_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
