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

#include <stdlib.h>

#include "svt_psnr.h"

#include "enc_handle.h"
#include "rest_process.h"
#include "enc_dec_tasks.h"
#include "enc_dec_results.h"
#include "coding_loop.h"
#include "svt_av2_error_codes.h"
#include "utility.h"
//To fix warning C4013: 'svt_convert_16bit_to_8bit' undefined; assuming extern returning int
#include "common_dsp_rtcd.h"
#include "rd_cost.h"
#include "pd_process.h"
#include "firstpass.h"
#include "pic_analysis_process.h"
#include "resize.h"
#include "enc_mode_config.h"
#include "rc_process.h"
#include "md_process.h"
#include "adaptive_mv_pred.h"

#include "pack_unpack_c.h"
#include "deblocking_filter.h"
#include "avm_compat/av2/encoder/rd.h"
#include "avm_compat/av2/common/av2_common_int.h"
#include "avm_compat/av2/common/quant_common.h"
#include "avm_compat/av2/common/seg_common.h"
#include "avm_compat/av2/encoder/tip_memo.h"

void av2_tile_init(TileInfo* tile, const AV2_COMMON* cm, int row, int col);

static void update_qindex_for_skipped_sb(PictureControlSet* pcs) {
    AV2_COMMON* const cm = pcs->ppcs->av2_cm;
    if (!cm->delta_q_info.delta_q_present_flag) {
        return;
    }

    const TilesInfo* const      tiles_info = &pcs->ppcs->av1_cm->tiles_info;
    CommonModeInfoParams* const mi_params  = &cm->mi_params;
    const int                   mib_size   = cm->mib_size;
    const uint32_t              pic_width_in_sb = (uint32_t)DIVIDE_AND_CEIL(pcs->scs->max_input_luma_width,
                                                                            block_size_wide[cm->sb_size]);

    for (int tile_row = 0; tile_row < tiles_info->tile_rows; ++tile_row) {
        for (int tile_col = 0; tile_col < tiles_info->tile_cols; ++tile_col) {
            const int mi_row_end = AOMMIN(tiles_info->tile_row_start_mi[tile_row + 1], mi_params->mi_rows);
            const int mi_col_end = AOMMIN(tiles_info->tile_col_start_mi[tile_col + 1], mi_params->mi_cols);

            // The delta-q predictor is reset at the start of every tile.
            int current_base_qindex = cm->quant_params.base_qindex;

            for (int mi_row = tiles_info->tile_row_start_mi[tile_row]; mi_row < mi_row_end; mi_row += mib_size) {
                for (int mi_col = tiles_info->tile_col_start_mi[tile_col]; mi_col < mi_col_end; mi_col += mib_size) {
                    MB_MODE_INFO* const sb_mbmi = mi_params->mi_grid_base[get_mi_grid_idx(mi_params, mi_row, mi_col)];

                    const uint32_t sb_index = (mi_col / mib_size) + (mi_row / mib_size) * pic_width_in_sb;

                    const bool sb_skipped = sb_mbmi->sb_type[PLANE_TYPE_Y] == cm->sb_size &&
                        sb_mbmi->skip_txfm[PLANE_TYPE_Y];
                    if (!sb_skipped) {
                        current_base_qindex = pcs->sb_ptr_array[sb_index]->qindex;
                    }

                    const int sb_mi_row_end = AOMMIN(mi_row + mib_size, mi_row_end);
                    const int sb_mi_col_end = AOMMIN(mi_col + mib_size, mi_col_end);
                    for (int mi_y = mi_row; mi_y < sb_mi_row_end; ++mi_y) {
                        for (int mi_x = mi_col; mi_x < sb_mi_col_end; ++mi_x) {
                            MB_MODE_INFO* const mbmi = mi_params->mi_grid_base[get_mi_grid_idx(mi_params, mi_y, mi_x)];

                            mbmi->current_qindex = current_base_qindex;

                            const int seg_qindex = av2_get_qindex(
                                &cm->seg, mbmi->segment_id, current_base_qindex, cm->seq_params.bit_depth);
                            get_qindex_with_offsets(cm, seg_qindex, mbmi->final_qindex_dc, mbmi->final_qindex_ac);
                        }
                    }
                }
            }
        }
    }
}

static void enc_dec_context_dctor(Ptr p) {
    ThreadContext* thread_ctx = (ThreadContext*)p;
    EncDecContext* obj        = (EncDecContext*)thread_ctx->priv;
    SVT_DELETE(obj->md_ctx);
    SVT_DELETE(obj->input_sample16bit_buffer);
    SVT_FREE_ARRAY(obj);
}

/******************************************************
 * Enc Dec Context Constructor
 ******************************************************/
SvtErrorType svt_aom_enc_dec_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr, int index,
                                          int tasks_index) {
    SequenceControlSet*           scs                      = enc_handle_ptr->scs_instance->scs;
    const SvtAv2EncConfiguration* static_config            = &scs->static_config;
    SvtColorFormat                color_format             = static_config->encoder_color_format;
    int8_t                        enable_hbd_mode_decision = scs->enable_hbd_mode_decision;

    EncDecContext* ed_ctx;
    SVT_CALLOC_ARRAY(ed_ctx, 1);
    thread_ctx->priv  = ed_ctx;
    thread_ctx->dctor = enc_dec_context_dctor;

    ed_ctx->is_16bit = scs->is_16bit_pipeline;

    // Input/Output System Resource Manager FIFOs
    ed_ctx->mode_decision_input_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->enc_dec_tasks_resource_ptr, index);
    ed_ctx->enc_dec_output_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->enc_dec_results_resource_ptr, index);
    ed_ctx->enc_dec_feedback_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->enc_dec_tasks_resource_ptr, tasks_index);

    // Prediction Buffer
    // NOTE: pcs->input_frame16bit is now packed once per picture in prepare_input_picture16b()
    // (md_config_process.c), so the per-SB input_sample16bit_buffer scratch is no longer needed and is
    // left NULL. Its allocation is kept (under #if 0) for reference.
    ed_ctx->input_sample16bit_buffer = NULL;
#if 0
    if (ed_ctx->is_16bit) {
        SVT_NEW(ed_ctx->input_sample16bit_buffer,
                svt_picture_buffer_desc_ctor,
                &(PictureBufferDescInitData){
                    .buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK,
                    .max_width          = scs->super_block_size,
                    .max_height         = scs->super_block_size,
                    .bit_depth          = SVT_SIXTEEN_BIT,
                    .border             = 0,
                    .split_mode         = false,
                    .color_format       = color_format,
                });
    }
#endif
    // Mode Decision Context
    SVT_NEW(ed_ctx->md_ctx,
            svt_aom_mode_decision_context_ctor,
            scs,
            color_format,
            scs->super_block_size,
            static_config->enc_mode,
            static_config->encoder_bit_depth,
            0,
            0,
            enable_hbd_mode_decision == DEFAULT ? 2 : enable_hbd_mode_decision);

    if (enable_hbd_mode_decision) {
        ed_ctx->md_ctx->input_sample16bit_buffer = ed_ctx->input_sample16bit_buffer;
    }

    ed_ctx->md_ctx->ed_ctx = ed_ctx;

    return SVT_ErrorNone;
}

/**************************************************
 * Reset Segmentation Map
 *************************************************/
static void reset_segmentation_map(SegmentationNeighborMap* segmentation_map) {
    if (segmentation_map->data != NULL) {
        SVT_MEMSET(segmentation_map->data, ~0, segmentation_map->map_size);
    }
}

/**************************************************
 * Reset Mode Decision Neighbor Arrays
 *************************************************/
static void reset_encode_pass_neighbor_arrays(PictureControlSet* pcs, uint16_t tile_idx) {
    svt_aom_neighbor_array_unit_reset(pcs->ep_luma_recon_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset(pcs->ep_cb_recon_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset(pcs->ep_cr_recon_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->ep_luma_dc_sign_level_coeff_na_update[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->ep_cb_dc_sign_level_coeff_na_update[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->ep_cr_dc_sign_level_coeff_na_update[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->ep_partition_context_na[tile_idx]);
    svt_aom_neighbor_array_unit_reset_zero(pcs->ep_partition_context_na_chroma[tile_idx]);
    // TODO(Joel): 8-bit ep_luma_recon_na (Cb,Cr) when is_16bit==0?
    if (pcs->ppcs->scs->is_16bit_pipeline) {
        svt_aom_neighbor_array_unit_reset(pcs->ep_luma_recon_na_16bit[tile_idx]);
        svt_aom_neighbor_array_unit_reset(pcs->ep_cb_recon_na_16bit[tile_idx]);
        svt_aom_neighbor_array_unit_reset(pcs->ep_cr_recon_na_16bit[tile_idx]);
    }
    return;
}

/**************************************************
 * Reset Coding Loop
 **************************************************/
static void reset_enc_dec(EncDecContext* ed_ctx, PictureControlSet* pcs, SequenceControlSet* scs,
                          uint32_t segment_index) {
    ed_ctx->is_16bit                 = scs->is_16bit_pipeline;
    ed_ctx->bit_depth                = scs->static_config.encoder_bit_depth;
    uint16_t tile_group_idx          = ed_ctx->tile_group_index;
    ed_ctx->pic_rdmult[SVT_8_BIT_MD] = (uint32_t)av2_compute_rd_mult_bit_depth(
        pcs->ppcs->av2_cm,
        pcs->ppcs->frm_hdr.quantization_params.base_q_idx,
        pcs->scs->allintra ? 0 : 1,
        pcs->scs->static_config.pred_structure == LOW_DELAY ? 0 : 1,
        SVT_EIGHT_BIT);
    ed_ctx->pic_rdmult[SVT_10_BIT_MD] = (uint32_t)av2_compute_rd_mult_bit_depth(
        pcs->ppcs->av2_cm,
        pcs->ppcs->frm_hdr.quantization_params.base_q_idx,
        pcs->scs->allintra ? 0 : 1,
        pcs->scs->static_config.pred_structure == LOW_DELAY ? 0 : 1,
        SVT_TEN_BIT);
    if (segment_index == 0) {
        if (ed_ctx->tile_group_index == 0) {
            reset_segmentation_map(pcs->segmentation_neighbor_map);
        }

        for (uint16_t r = pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_start_y;
             r < pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_end_y;
             r++) {
            for (uint16_t c = pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_start_x;
                 c < pcs->ppcs->tile_group_info[tile_group_idx].tile_group_tile_end_x;
                 c++) {
                uint16_t tile_idx = c + r * pcs->ppcs->av1_cm->tiles_info.tile_cols;
                reset_encode_pass_neighbor_arrays(pcs, tile_idx);
            }
        }
    }

    return;
}

/******************************************************
 * Update MD Segments
 *
 * This function is responsible for synchronizing the
 *   processing of MD Segment-rows.
 *   In short, the function starts processing
 *   of MD segment-rows as soon as their inputs are available
 *   and the previous segment-row has completed.  At
 *   any given time, only one segment row per picture
 *   is being processed.
 *
 * The function has two functions:
 *
 * (1) Update the Segment Completion Mask which tracks
 *   which MD Segment inputs are available.
 *
 * (2) Increment the segment-row counter (current_row_idx)
 *   as the segment-rows are completed.
 *
 * Since there is the potentential for thread collusion,
 *   a MUTEX a used to protect the sensitive data and
 *   the execution flow is separated into two paths
 *
 * (A) Initial update.
 *  -Update the Completion Mask [see (1) above]
 *  -If the picture is not currently being processed,
 *     check to see if the next segment-row is available
 *     and start processing.
 * (b) Continued processing
 *  -Upon the completion of a segment-row, check
 *     to see if the next segment-row's inputs have
 *     become available and begin processing if so.
 *
 * On last important point is that the thread-safe
 *   code section is kept minimally short. The MUTEX
 *   should NOT be locked for the entire processing
 *   of the segment-row (b) as this would block other
 *   threads from performing an update (A).
 ******************************************************/
static SvtErrorType assign_enc_dec_segments(EncDecSegments* segmentPtr, uint16_t* segmentInOutIndex,
                                            EncDecTasks* taskPtr, Fifo* srmFifoPtr, bool* continue_processing) {
    bool continue_processing_flag     = false;
    *continue_processing              = false;
    uint32_t row_segment_index        = 0;
    uint32_t segment_index;
    uint32_t right_segment_index;
    uint32_t bottom_left_segment_index;

    int16_t feedback_row_index = -1;

    uint32_t self_assigned = false;

    switch (taskPtr->input_type) {
    case ENCDEC_TASKS_MDC_INPUT:

        // The entire picture is provided by the MDC process, so
        // no logic is necessary to clear input dependencies.
        // Reset enc_dec segments
        for (uint32_t row_index = 0; row_index < segmentPtr->segment_row_count; ++row_index) {
            segmentPtr->row_array[row_index].current_seg_index = segmentPtr->row_array[row_index].starting_seg_index;
        }

        // Start on Segment 0 immediately
        *segmentInOutIndex  = segmentPtr->row_array[0].current_seg_index;
        taskPtr->input_type = ENCDEC_TASKS_CONTINUE;
        ++segmentPtr->row_array[0].current_seg_index;
        continue_processing_flag = true;
        break;

    case ENCDEC_TASKS_ENCDEC_INPUT:
        // Start on the assigned row immediately
        *segmentInOutIndex  = segmentPtr->row_array[taskPtr->enc_dec_segment_row].current_seg_index;
        taskPtr->input_type = ENCDEC_TASKS_CONTINUE;
        ++segmentPtr->row_array[taskPtr->enc_dec_segment_row].current_seg_index;
        continue_processing_flag = true;
        break;

    case ENCDEC_TASKS_CONTINUE:
        // Update the Dependency List for Right and Bottom Neighbors
        segment_index     = *segmentInOutIndex;
        row_segment_index = segment_index / segmentPtr->segment_band_count;

        right_segment_index       = segment_index + 1;
        bottom_left_segment_index = segment_index + segmentPtr->segment_band_count;

        // Right Neighbor
        if (segment_index < segmentPtr->row_array[row_segment_index].ending_seg_index) {
            svt_block_on_mutex(segmentPtr->row_array[row_segment_index].assignment_mutex);

            --segmentPtr->dep_map.dependency_map[right_segment_index];

            if (segmentPtr->dep_map.dependency_map[right_segment_index] == 0) {
                *segmentInOutIndex = segmentPtr->row_array[row_segment_index].current_seg_index;
                ++segmentPtr->row_array[row_segment_index].current_seg_index;
                self_assigned            = true;
                continue_processing_flag = true;
            }

            svt_release_mutex(segmentPtr->row_array[row_segment_index].assignment_mutex);
        }

        // Bottom-left Neighbor
        if (row_segment_index < segmentPtr->segment_row_count - 1 &&
            bottom_left_segment_index >= segmentPtr->row_array[row_segment_index + 1].starting_seg_index) {
            svt_block_on_mutex(segmentPtr->row_array[row_segment_index + 1].assignment_mutex);

            --segmentPtr->dep_map.dependency_map[bottom_left_segment_index];

            if (segmentPtr->dep_map.dependency_map[bottom_left_segment_index] == 0) {
                if (self_assigned == true) {
                    feedback_row_index = (int16_t)row_segment_index + 1;
                } else {
                    *segmentInOutIndex = segmentPtr->row_array[row_segment_index + 1].current_seg_index;
                    ++segmentPtr->row_array[row_segment_index + 1].current_seg_index;
                    continue_processing_flag = true;
                }
            }
            svt_release_mutex(segmentPtr->row_array[row_segment_index + 1].assignment_mutex);
        }

        if (feedback_row_index > 0) {
            ObjectWrapper* wrapper_ptr = NULL;
            SvtErrorType   status      = svt_get_empty_object(srmFifoPtr, &wrapper_ptr);
            if (status != SVT_ErrorNone) {
                return status;
            }
            EncDecTasks* feedback_task         = (EncDecTasks*)wrapper_ptr->object_ptr;
            feedback_task->input_type          = ENCDEC_TASKS_ENCDEC_INPUT;
            feedback_task->enc_dec_segment_row = feedback_row_index;
            feedback_task->pcs_wrapper         = taskPtr->pcs_wrapper;
            feedback_task->tile_group_index    = taskPtr->tile_group_index;
            status                             = svt_post_full_object(wrapper_ptr);
            if (status != SVT_ErrorNone) {
                svt_release_object(wrapper_ptr);
                return status;
            }
        }

        break;

    default:
        break;
    }

    *continue_processing = continue_processing_flag;
    return SVT_ErrorNone;
}

#if CONFIG_ENABLE_FILM_GRAIN
static void svt_av2_add_film_grain(PictureBufferDesc* src, PictureBufferDesc* dst, AomFilmGrain* film_grain_ptr) {
    uint8_t *luma, *cb, *cr;
    int32_t  height, width, luma_stride, chroma_stride;
    int32_t  use_high_bit_depth = 0;
    int32_t  chroma_subsamp_x   = 0;
    int32_t  chroma_subsamp_y   = 0;

    AomFilmGrain params = *film_grain_ptr;

    switch (src->bit_depth) {
    case SVT_EIGHT_BIT:
        params.bit_depth   = 8;
        use_high_bit_depth = 0;
        chroma_subsamp_x   = 1;
        chroma_subsamp_y   = 1;
        break;
    case SVT_TEN_BIT:
        params.bit_depth   = 10;
        use_high_bit_depth = 1;
        chroma_subsamp_x   = 1;
        chroma_subsamp_y   = 1;
        break;
    default: //todo: Throw an error if unknown format?
        params.bit_depth   = 10;
        use_high_bit_depth = 1;
        chroma_subsamp_x   = 1;
        chroma_subsamp_y   = 1;
    }

    dst->max_width  = src->max_width;
    dst->max_height = src->max_height;

    svt_aom_fgn_copy_rect(
        src->y_buffer, src->y_stride, dst->y_buffer, dst->y_stride, dst->width, dst->height, use_high_bit_depth);

    const int32_t chroma_width  = (dst->width + chroma_subsamp_x) >> chroma_subsamp_x;
    const int32_t chroma_height = (dst->height + chroma_subsamp_y) >> chroma_subsamp_y;

    svt_aom_fgn_copy_rect(
        src->u_buffer, src->u_stride, dst->u_buffer, dst->u_stride, chroma_width, chroma_height, use_high_bit_depth);

    svt_aom_fgn_copy_rect(
        src->v_buffer, src->v_stride, dst->v_buffer, dst->v_stride, chroma_width, chroma_height, use_high_bit_depth);

    luma = dst->y_buffer;
    cb   = dst->u_buffer;
    cr   = dst->v_buffer;

    luma_stride   = dst->y_stride;
    chroma_stride = dst->u_stride;

    width  = dst->width;
    height = dst->height;

    svt_av2_add_film_grain_run(&params,
                               luma,
                               cb,
                               cr,
                               height,
                               width,
                               luma_stride,
                               chroma_stride,
                               use_high_bit_depth,
                               chroma_subsamp_y,
                               chroma_subsamp_x);
    return;
}
#endif

SvtErrorType svt_aom_recon_output(PictureControlSet* pcs, SequenceControlSet* scs,
                                  ObjectWrapper* output_recon_wrapper_ptr) {
    EncodeContext* enc_ctx = scs->enc_ctx;
    // The totalNumberOfReconFrames counter has to be write/read protected as
    //   it is used to determine the end of the stream.  If it is not protected
    //   the encoder might not properly terminate.
    svt_block_on_mutex(enc_ctx->total_number_of_recon_frame_mutex);

    if (!pcs->ppcs->is_alt_ref) {
        bool is_16bit = (scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT);
        if (output_recon_wrapper_ptr == NULL) {
            // Get Recon Buffer
            const SvtErrorType status = svt_get_empty_object(scs->enc_ctx->recon_output_fifo_ptr,
                                                             &output_recon_wrapper_ptr);
            if (status != SVT_ErrorNone) {
                svt_release_mutex(enc_ctx->total_number_of_recon_frame_mutex);
                return status;
            }
        }
        SvtErrorType         status;
        SvtBufferHeaderType* output_recon_ptr = (SvtBufferHeaderType*)output_recon_wrapper_ptr->object_ptr;
        output_recon_ptr->flags               = 0;

        // START READ/WRITE PROTECTED SECTION
        if (enc_ctx->total_number_of_recon_frames == enc_ctx->terminating_picture_number) {
            output_recon_ptr->flags = SVT_BUFFERFLAG_EOS;
        }

        enc_ctx->total_number_of_recon_frames++;

        // STOP READ/WRITE PROTECTED SECTION
        output_recon_ptr->n_filled_len = 0;

        // Copy the Reconstructed Picture to the Output Recon Buffer
        {
            uint32_t sample_total_count;
            uint8_t* recon_write_ptr;

            PictureBufferDesc* recon_ptr;
            PictureBufferDesc* intermediate_buffer_ptr = NULL;
            svt_aom_get_recon_pic(pcs, &recon_ptr, is_16bit);

            const uint32_t color_format = recon_ptr->color_format;
            const uint16_t ss_x         = (color_format == SVT_YUV444 ? 0 : 1);
            const uint16_t ss_y         = (color_format >= SVT_YUV422 ? 0 : 1);
#if CONFIG_ENABLE_FILM_GRAIN
            // FGN: Create a buffer if needed, copy the reconstructed picture and run the film grain synthesis algorithm
            if (scs->seq_header.film_grain_params_present && pcs->ppcs->frm_hdr.film_grain_params.apply_grain) {
                AomFilmGrain* film_grain_ptr;

                uint16_t                  padding = scs->super_block_size + 32;
                PictureBufferDescInitData temp_recon_desc_init_data;
                temp_recon_desc_init_data.max_width          = (uint16_t)scs->max_input_luma_width;
                temp_recon_desc_init_data.max_height         = (uint16_t)scs->max_input_luma_height;
                temp_recon_desc_init_data.buffer_enable_mask = PICTURE_BUFFER_DESC_FULL_MASK;

                temp_recon_desc_init_data.border       = padding;
                temp_recon_desc_init_data.split_mode   = false;
                temp_recon_desc_init_data.color_format = scs->static_config.encoder_color_format;

                if (is_16bit) {
                    temp_recon_desc_init_data.bit_depth = SVT_SIXTEEN_BIT;
                } else {
                    temp_recon_desc_init_data.bit_depth = SVT_EIGHT_BIT;
                }

                SVT_NO_THROW_NEW(
                    intermediate_buffer_ptr, svt_recon_picture_buffer_desc_ctor, (Ptr)&temp_recon_desc_init_data);

                if (pcs->ppcs->is_ref == true) {
                    film_grain_ptr = &((ReferenceObject*)pcs->ppcs->ref_pic_wrapper->object_ptr)->film_grain_params;
                } else {
                    film_grain_ptr = &pcs->ppcs->frm_hdr.film_grain_params;
                }

                if (intermediate_buffer_ptr) {
                    svt_av2_add_film_grain(recon_ptr, intermediate_buffer_ptr, film_grain_ptr);
                    recon_ptr = intermediate_buffer_ptr;
                }
            }
            // End running the film grain
#endif

            // set output recon frame size to original size when enable resize feature
            // easy to display in tool and analysis
            uint16_t recon_w = recon_ptr->width;
            uint16_t recon_h = recon_ptr->height;
            if (scs->static_config.resize_mode != RESIZE_NONE) {
                recon_w = recon_ptr->max_width; //ALIGN_POWER_OF_TWO(recon_ptr->width, 3);
                recon_h = recon_ptr->max_height; //ALIGN_POWER_OF_TWO(recon_ptr->height, 3);
            }
            // Keep the recon at full resolution and show the lower resolution video on the top right part
            // Y Recon Samples
            sample_total_count = ((pcs->scs->max_initial_input_luma_width - scs->max_initial_input_pad_right) *
                                  (pcs->scs->max_initial_input_luma_height - scs->max_initial_input_pad_bottom))
                << is_16bit;
            recon_write_ptr = &(output_recon_ptr->p_buffer[output_recon_ptr->n_filled_len]);
            // Reset the Luma buffer for the case on changing the resolution on the fly
            memset(recon_write_ptr, 0, sample_total_count);
            CHECK_REPORT_ERROR((output_recon_ptr->n_filled_len + sample_total_count <= output_recon_ptr->n_alloc_len),
                               enc_ctx->app_callback_ptr,
                               SVT_ENC_ROB_OF_ERROR);

            // Initialize Y recon buffer
            svt_aom_picture_copy_kernel(
                recon_ptr->y_buffer,
                recon_ptr->y_stride,
                recon_write_ptr,
                pcs->scs->max_initial_input_luma_width - scs->pad_right, // use the full res stride
                recon_w - scs->pad_right,
                recon_h - scs->pad_bottom,
                1 << is_16bit);

            output_recon_ptr->n_filled_len += sample_total_count;

            // U Recon Samples
            // Keep the recon at full resolution and show the lower resolution video on the top right part
            sample_total_count =
                (((pcs->scs->max_initial_input_luma_width + ss_x - scs->max_initial_input_pad_right) >> ss_x) *
                 ((pcs->scs->max_initial_input_luma_height + ss_y - scs->max_initial_input_pad_bottom) >> ss_y))
                << is_16bit;
            recon_write_ptr = &(output_recon_ptr->p_buffer[output_recon_ptr->n_filled_len]);

            // Reset the Chroma buffer for the case on changing the resolution on the fly
            memset(recon_write_ptr, 0, sample_total_count);

            CHECK_REPORT_ERROR((output_recon_ptr->n_filled_len + sample_total_count <= output_recon_ptr->n_alloc_len),
                               enc_ctx->app_callback_ptr,
                               SVT_ENC_ROB_OF_ERROR);

            // Initialize U recon buffer
            svt_aom_picture_copy_kernel(recon_ptr->u_buffer,
                                        recon_ptr->u_stride,
                                        recon_write_ptr,
                                        (pcs->scs->max_initial_input_luma_width + ss_x - scs->pad_right) >> ss_x,
                                        (recon_w + ss_x - scs->pad_right) >> ss_x,
                                        (recon_h + ss_y - scs->pad_bottom) >> ss_y,
                                        1 << is_16bit);
            output_recon_ptr->n_filled_len += sample_total_count;

            // V Recon Samples
            sample_total_count =
                (((pcs->scs->max_initial_input_luma_width + ss_x - scs->max_initial_input_pad_right) >> ss_x) *
                 ((pcs->scs->max_initial_input_luma_height + ss_y - scs->max_initial_input_pad_bottom) >> ss_y))
                << is_16bit;
            recon_write_ptr = &(output_recon_ptr->p_buffer[output_recon_ptr->n_filled_len]);
            // Reset the Chroma buffer for the case on changing the resolution on the fly
            memset(recon_write_ptr, 0, sample_total_count);
            CHECK_REPORT_ERROR((output_recon_ptr->n_filled_len + sample_total_count <= output_recon_ptr->n_alloc_len),
                               enc_ctx->app_callback_ptr,
                               SVT_ENC_ROB_OF_ERROR);

            // Initialize V recon buffer
            svt_aom_picture_copy_kernel(recon_ptr->v_buffer,
                                        recon_ptr->v_stride,
                                        recon_write_ptr,
                                        (pcs->scs->max_initial_input_luma_width + ss_x - scs->pad_right) >> ss_x,
                                        (recon_w + ss_x - scs->pad_right) >> ss_x,
                                        (recon_h + ss_y - scs->pad_bottom) >> ss_y,
                                        1 << is_16bit);
            output_recon_ptr->n_filled_len += sample_total_count;
            output_recon_ptr->pts = pcs->picture_number;

            // add metadata of resized frame size to app for rendering
            if (pcs->ppcs->frame_resize_enabled) {
                SvtMetadataFrameSizeT frame_size = {0};
                frame_size.width                 = recon_w;
                frame_size.height                = recon_h;
                frame_size.disp_width            = recon_ptr->width;
                frame_size.disp_height           = recon_ptr->height;
                frame_size.stride                = recon_w;
                frame_size.subsampling_x         = ss_x;
                frame_size.subsampling_y         = ss_y;
                svt_av2_add_metadata(
                    output_recon_ptr, SVT_AV2_METADATA_TYPE_FRAME_SIZE, (uint8_t*)&frame_size, sizeof(frame_size));
            }

            if (intermediate_buffer_ptr) {
                SVT_DELETE(intermediate_buffer_ptr);
            }
        }

        // Post the Recon object
        status = svt_post_full_object(output_recon_wrapper_ptr);
        if (status != SVT_ErrorNone) {
            svt_release_object(output_recon_wrapper_ptr);
            svt_release_mutex(enc_ctx->total_number_of_recon_frame_mutex);
            return status;
        }
    } else {
        // Overlay and altref have 1 recon only, which is from overlay pictures. So the recon of the
        // alt_ref is not sent to the application. However, to hanlde the end of sequence properly,
        // total_number_of_recon_frames is increamented
        enc_ctx->total_number_of_recon_frames++;
    }
    svt_release_mutex(enc_ctx->total_number_of_recon_frame_mutex);
    return SVT_ErrorNone;
}

//************************************/
// Calculate Frame SSIM
/************************************/

static void svt_aom_ssim_parms_8x8_c(const uint8_t* s, int sp, const uint8_t* r, int rp, uint32_t* sum_s,
                                     uint32_t* sum_r, uint32_t* sum_sq_s, uint32_t* sum_sq_r, uint32_t* sum_sxr) {
    int i, j;
    for (i = 0; i < 8; i++, s += sp, r += rp) {
        for (j = 0; j < 8; j++) {
            *sum_s += s[j];
            *sum_r += r[j];
            *sum_sq_s += s[j] * s[j];
            *sum_sq_r += r[j] * r[j];
            *sum_sxr += s[j] * r[j];
        }
    }
}

static void svt_aom_highbd_ssim_parms_8x8_c(const uint8_t* s, int sp, const uint8_t* sinc, int spinc, const uint16_t* r,
                                            int rp, uint32_t* sum_s, uint32_t* sum_r, uint32_t* sum_sq_s,
                                            uint32_t* sum_sq_r, uint32_t* sum_sxr) {
    int      i, j;
    uint32_t ss;
    for (i = 0; i < 8; i++, s += sp, sinc += spinc, r += rp) {
        for (j = 0; j < 8; j++) {
            ss = (int64_t)(s[j] << 2) + ((sinc[j] >> 6) & 0x3);
            *sum_s += ss;
            *sum_r += r[j];
            *sum_sq_s += ss * ss;
            *sum_sq_r += r[j] * r[j];
            *sum_sxr += ss * r[j];
        }
    }
}

static const int64_t cc1    = 26634; // (64^2*(.01*255)^2
static const int64_t cc2    = 239708; // (64^2*(.03*255)^2
static const int64_t cc1_10 = 428658; // (64^2*(.01*1023)^2
static const int64_t cc2_10 = 3857925; // (64^2*(.03*1023)^2
static const int64_t cc1_12 = 6868593; // (64^2*(.01*4095)^2
static const int64_t cc2_12 = 61817334; // (64^2*(.03*4095)^2

double svt_aom_similarity(uint32_t sum_s, uint32_t sum_r, uint32_t sum_sq_s, uint32_t sum_sq_r, uint32_t sum_sxr,
                          int count, uint32_t bd) {
    double  ssim_n, ssim_d;
    int64_t c1, c2;

    if (bd == 8) {
        // scale the constants by number of pixels
        c1 = (cc1 * count * count) >> 12;
        c2 = (cc2 * count * count) >> 12;
    } else if (bd == 10) {
        c1 = (cc1_10 * count * count) >> 12;
        c2 = (cc2_10 * count * count) >> 12;
    } else if (bd == 12) {
        c1 = (cc1_12 * count * count) >> 12;
        c2 = (cc2_12 * count * count) >> 12;
    } else {
        c1 = c2 = 0;
        assert(0);
    }

    ssim_n = (2.0 * sum_s * sum_r + c1) * (2.0 * count * sum_sxr - 2.0 * sum_s * sum_r + c2);

    ssim_d = ((double)sum_s * sum_s + (double)sum_r * sum_r + c1) *
        ((double)count * sum_sq_s - (double)sum_s * sum_s + (double)count * sum_sq_r - (double)sum_r * sum_r + c2);

    return ssim_n / ssim_d;
}

static double ssim_8x8(const uint8_t* s, int sp, const uint8_t* r, int rp) {
    uint32_t sum_s = 0, sum_r = 0, sum_sq_s = 0, sum_sq_r = 0, sum_sxr = 0;
    svt_aom_ssim_parms_8x8_c(s, sp, r, rp, &sum_s, &sum_r, &sum_sq_s, &sum_sq_r, &sum_sxr);
    return svt_aom_similarity(sum_s, sum_r, sum_sq_s, sum_sq_r, sum_sxr, 64, 8);
}

static double highbd_ssim_8x8(const uint8_t* s, int sp, const uint8_t* sinc, int spinc, const uint16_t* r, int rp,
                              uint32_t bd, uint32_t shift) {
    uint32_t sum_s = 0, sum_r = 0, sum_sq_s = 0, sum_sq_r = 0, sum_sxr = 0;
    svt_aom_highbd_ssim_parms_8x8_c(s, sp, sinc, spinc, r, rp, &sum_s, &sum_r, &sum_sq_s, &sum_sq_r, &sum_sxr);
    return svt_aom_similarity(sum_s >> shift,
                              sum_r >> shift,
                              sum_sq_s >> (2 * shift),
                              sum_sq_r >> (2 * shift),
                              sum_sxr >> (2 * shift),
                              64,
                              bd);
}

// We are using a 8x8 moving window with starting location of each 8x8 window
// on the 4x4 pixel grid. Such arrangement allows the windows to overlap
// block boundaries to penalize blocking artifacts.
static double aom_ssim2(const uint8_t* img1, int stride_img1, const uint8_t* img2, int stride_img2, int width,
                        int height) {
    int    i, j;
    int    samples    = 0;
    double ssim_total = 0;

    // region too small to compute meaningful SSIM score
    if (width <= 8 || height <= 8) {
        return NAN;
    }

    // sample point start with each 4x4 location
    for (i = 0; i <= height - 8; i += 4, img1 += stride_img1 * 4, img2 += stride_img2 * 4) {
        for (j = 0; j <= width - 8; j += 4) {
            double v = ssim_8x8(img1 + j, stride_img1, img2 + j, stride_img2);
            ssim_total += v;
            samples++;
        }
    }
    assert(samples > 0);
    ssim_total /= samples;
    return ssim_total;
}

static double aom_highbd_ssim2(const uint8_t* img1, int stride_img1, const uint8_t* img1inc, int stride_img1inc,
                               const uint16_t* img2, int stride_img2, int width, int height, uint32_t bd,
                               uint32_t shift) {
    int    i, j;
    int    samples    = 0;
    double ssim_total = 0;

    // region too small to compute meaningful SSIM score
    if (width <= 8 || height <= 8) {
        return NAN;
    }

    // sample point start with each 4x4 location
    for (i = 0; i <= height - 8;
         i += 4, img1 += stride_img1 * 4, img1inc += stride_img1inc * 4, img2 += stride_img2 * 4) {
        for (j = 0; j <= width - 8; j += 4) {
            double v = highbd_ssim_8x8(
                (img1 + j), stride_img1, (img1inc + j), stride_img1inc, (img2 + j), stride_img2, bd, shift);
            ssim_total += v;
            samples++;
        }
    }
    assert(samples > 0);
    ssim_total /= samples;
    return ssim_total;
}

void free_temporal_filtering_buffer(PictureControlSet* pcs) {
    // save_source_picture_ptr will be allocated only if do_tf is true in svt_av2_init_temporal_filtering().
    if (!pcs->ppcs->do_tf) {
        return;
    }

    SVT_DELETE(pcs->ppcs->saved_src_pic);
}

SvtErrorType svt_aom_ssim_calculations(PictureControlSet* pcs, SequenceControlSet* scs, bool free_memory) {
    bool is_16bit = (scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT);

    const uint32_t ss_x = scs->subsampling_x;
    const uint32_t ss_y = scs->subsampling_y;

    PictureBufferDesc* recon_ptr;
    PictureBufferDesc* input_pic = (PictureBufferDesc*)pcs->ppcs->enhanced_unscaled_pic;
    svt_aom_get_recon_pic(pcs, &recon_ptr, is_16bit);

    // upscale recon if resized
    PictureBufferDesc* upscaled_recon = NULL;
    bool               is_resized     = recon_ptr->width != input_pic->width || recon_ptr->height != input_pic->height;
    if (is_resized) {
        resize_params_type spr_params = {input_pic->width, input_pic->height};
        svt_aom_downscaled_source_buffer_desc_ctor(&upscaled_recon, recon_ptr, spr_params);
        svt_aom_resize_frame(recon_ptr,
                             upscaled_recon,
                             scs->static_config.encoder_bit_depth,
                             av1_num_planes(&scs->seq_header.color_config),
                             ss_x,
                             ss_y,
                             recon_ptr->packed_flag,
                             PICTURE_BUFFER_DESC_FULL_MASK,
                             0); // is_2bcompress
        recon_ptr = upscaled_recon;
    }

    if (!is_16bit) {
        PictureBufferDesc* src_pic = pcs->ppcs->do_tf == true ? pcs->ppcs->saved_src_pic : input_pic;

        pcs->ppcs->luma_ssim = aom_ssim2(src_pic->y_buffer,
                                         src_pic->y_stride,
                                         recon_ptr->y_buffer,
                                         recon_ptr->y_stride,
                                         scs->max_input_luma_width,
                                         scs->max_input_luma_height);

        pcs->ppcs->cb_ssim = aom_ssim2(src_pic->u_buffer,
                                       src_pic->u_stride,
                                       recon_ptr->u_buffer,
                                       recon_ptr->u_stride,
                                       scs->chroma_width,
                                       scs->chroma_height);

        pcs->ppcs->cr_ssim = aom_ssim2(src_pic->v_buffer,
                                       src_pic->v_stride,
                                       recon_ptr->v_buffer,
                                       recon_ptr->v_stride,
                                       scs->chroma_width,
                                       scs->chroma_height);

        if (free_memory && pcs->ppcs->do_tf == true) {
            SVT_DELETE(pcs->ppcs->saved_src_pic);
        }
    } else {
        PictureBufferDesc* src_pic = pcs->ppcs->do_tf == true ? pcs->ppcs->saved_src_pic : input_pic;

        // If current source picture was temporally filtered, use an alternative buffer which stores
        // the original source picture. If the picture was not temporally filtered, the source picture
        // must be unpacked. We can use the MSB 8bits from the picture buffer directly, but will generate
        // temporary buffers for the LSB 2bits.
        Byte     y_buffer_bit_inc;
        Byte     u_buffer_bit_inc;
        Byte     v_buffer_bit_inc;
        uint16_t y_stride_bit_inc = src_pic->y_stride_bit_inc;
        uint16_t u_stride_bit_inc = src_pic->u_stride_bit_inc;
        uint16_t v_stride_bit_inc = src_pic->v_stride_bit_inc;

        if (pcs->ppcs->do_tf == true) {
            y_buffer_bit_inc = pcs->ppcs->saved_src_pic->y_buffer_bit_inc;
            u_buffer_bit_inc = pcs->ppcs->saved_src_pic->u_buffer_bit_inc;
            v_buffer_bit_inc = pcs->ppcs->saved_src_pic->v_buffer_bit_inc;
        } else {
            // no need to uncompress padding
            uint32_t height_y = input_pic->height;
            uint32_t width_y  = input_pic->width;

            SVT_MALLOC_ARRAY(y_buffer_bit_inc, pcs->ppcs->enhanced_unscaled_pic->luma_size);
            SVT_MALLOC_ARRAY(u_buffer_bit_inc, pcs->ppcs->enhanced_unscaled_pic->chroma_size);
            SVT_MALLOC_ARRAY(v_buffer_bit_inc, pcs->ppcs->enhanced_unscaled_pic->chroma_size);

            // Y
            svt_c_unpack_compressed_10bit(input_pic->y_buffer_bit_inc,
                                          input_pic->y_stride_bit_inc / 4,
                                          y_buffer_bit_inc,
                                          y_stride_bit_inc,
                                          width_y,
                                          height_y);
            // U
            svt_c_unpack_compressed_10bit(input_pic->u_buffer_bit_inc,
                                          input_pic->u_stride_bit_inc / 4,
                                          u_buffer_bit_inc,
                                          u_stride_bit_inc,
                                          width_y >> ss_x,
                                          height_y >> ss_y);
            // V
            svt_c_unpack_compressed_10bit(input_pic->v_buffer_bit_inc,
                                          input_pic->v_stride_bit_inc / 4,
                                          v_buffer_bit_inc,
                                          v_stride_bit_inc,
                                          width_y >> ss_x,
                                          height_y >> ss_y);
        }

        int bd    = 10;
        int shift = 0; // both input and output are 10 bit (bitdepth - input_bd)

        pcs->ppcs->luma_ssim = aom_highbd_ssim2(src_pic->y_buffer,
                                                src_pic->y_stride,
                                                y_buffer_bit_inc,
                                                y_stride_bit_inc,
                                                (uint16_t*)recon_ptr->y_buffer,
                                                recon_ptr->y_stride,
                                                scs->max_input_luma_width,
                                                scs->max_input_luma_height,
                                                bd,
                                                shift);

        pcs->ppcs->cb_ssim = aom_highbd_ssim2(src_pic->u_buffer,
                                              src_pic->u_stride,
                                              u_buffer_bit_inc,
                                              u_stride_bit_inc,
                                              (uint16_t*)recon_ptr->u_buffer,
                                              recon_ptr->u_stride,
                                              scs->chroma_width,
                                              scs->chroma_height,
                                              bd,
                                              shift);

        pcs->ppcs->cr_ssim = aom_highbd_ssim2(src_pic->v_buffer,
                                              src_pic->v_stride,
                                              v_buffer_bit_inc,
                                              v_stride_bit_inc,
                                              (uint16_t*)recon_ptr->v_buffer,
                                              recon_ptr->v_stride,
                                              scs->chroma_width,
                                              scs->chroma_height,
                                              bd,
                                              shift);

        if (free_memory && pcs->ppcs->do_tf == true) {
            SVT_DELETE(pcs->ppcs->saved_src_pic);
        }
        if (pcs->ppcs->do_tf == false) {
            SVT_FREE_ARRAY(y_buffer_bit_inc);
            SVT_FREE_ARRAY(u_buffer_bit_inc);
            SVT_FREE_ARRAY(v_buffer_bit_inc);
        }
    }
    SVT_DELETE(upscaled_recon);
    return SVT_ErrorNone;
}

static int64_t get_sse_10bit(const uint8_t* a_hi, int32_t a_hi_stride, const uint8_t* a_lo, int32_t a_lo_stride,
                             const uint16_t* b, int32_t b_stride, int32_t width, int32_t height) {
    int64_t sse = 0;

    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            sse += SQR(((a_hi[i] << 2) | (a_lo[i] >> 6)) - b[i]);
        }

        a_hi += a_hi_stride;
        a_lo += a_lo_stride;
        b += b_stride;
    }

    return sse;
}

SvtErrorType psnr_calculations(PictureControlSet* pcs, SequenceControlSet* scs, bool free_memory) {
    bool is_16bit = (scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT);

    const uint32_t ss_x = scs->subsampling_x;
    const uint32_t ss_y = scs->subsampling_y;

    PictureBufferDesc* recon_ptr;
    PictureBufferDesc* input_pic = (PictureBufferDesc*)pcs->ppcs->enhanced_unscaled_pic;
    svt_aom_get_recon_pic(pcs, &recon_ptr, is_16bit);

    // upscale recon if resized
    PictureBufferDesc* upscaled_recon = NULL;
    bool               is_resized     = recon_ptr->width != input_pic->width || recon_ptr->height != input_pic->height;
    if (is_resized) {
        resize_params_type spr_params = {input_pic->width, input_pic->height};
        svt_aom_downscaled_source_buffer_desc_ctor(&upscaled_recon, recon_ptr, spr_params);
        svt_aom_resize_frame(recon_ptr,
                             upscaled_recon,
                             scs->static_config.encoder_bit_depth,
                             av1_num_planes(&scs->seq_header.color_config),
                             ss_x,
                             ss_y,
                             recon_ptr->packed_flag,
                             PICTURE_BUFFER_DESC_FULL_MASK,
                             0); // is_2bcompress
        recon_ptr = upscaled_recon;
    }

    const int32_t pic_w = input_pic->width - scs->max_input_pad_right;
    const int32_t pic_h = input_pic->height - scs->max_input_pad_bottom;

    if (!is_16bit) {
        PictureBufferDesc* src_pic = pcs->ppcs->do_tf == true ? pcs->ppcs->saved_src_pic : input_pic;

        pcs->ppcs->luma_sse = svt_aom_get_sse(
            src_pic->y_buffer, src_pic->y_stride, recon_ptr->y_buffer, recon_ptr->y_stride, pic_w, pic_h);

        pcs->ppcs->cb_sse = svt_aom_get_sse(src_pic->u_buffer,
                                            src_pic->u_stride,
                                            recon_ptr->u_buffer,
                                            recon_ptr->u_stride,
                                            pic_w >> ss_x,
                                            pic_h >> ss_y);

        pcs->ppcs->cr_sse = svt_aom_get_sse(src_pic->v_buffer,
                                            src_pic->v_stride,
                                            recon_ptr->v_buffer,
                                            recon_ptr->v_stride,
                                            pic_w >> ss_x,
                                            pic_h >> ss_y);

        if (free_memory && pcs->ppcs->do_tf == true) {
            SVT_DELETE(pcs->ppcs->saved_src_pic);
        }
    } else {
        PictureBufferDesc* src_pic = pcs->ppcs->do_tf == true ? pcs->ppcs->saved_src_pic : input_pic;

        // If current source picture was temporally filtered, use an alternative buffer which stores
        // the original source picture. If the picture was not temporally filtered, the source picture
        // must be unpacked. We can use the MSB 8bits from the picture buffer directly, but will generate
        // temporary buffers for the LSB 2bits.
        Byte     y_buffer_bit_inc;
        Byte     u_buffer_bit_inc;
        Byte     v_buffer_bit_inc;
        uint16_t y_stride_bit_inc = src_pic->y_stride_bit_inc;
        uint16_t u_stride_bit_inc = src_pic->u_stride_bit_inc;
        uint16_t v_stride_bit_inc = src_pic->v_stride_bit_inc;

        if (pcs->ppcs->do_tf == true) {
            y_buffer_bit_inc = pcs->ppcs->saved_src_pic->y_buffer_bit_inc;
            u_buffer_bit_inc = pcs->ppcs->saved_src_pic->u_buffer_bit_inc;
            v_buffer_bit_inc = pcs->ppcs->saved_src_pic->v_buffer_bit_inc;
        } else {
            // no need to uncompress padding
            uint32_t height_y = input_pic->height;
            uint32_t width_y  = input_pic->width;

            SVT_MALLOC_ARRAY(y_buffer_bit_inc, pcs->ppcs->enhanced_unscaled_pic->luma_size);
            SVT_MALLOC_ARRAY(u_buffer_bit_inc, pcs->ppcs->enhanced_unscaled_pic->chroma_size);
            SVT_MALLOC_ARRAY(v_buffer_bit_inc, pcs->ppcs->enhanced_unscaled_pic->chroma_size);

            // Y
            svt_c_unpack_compressed_10bit(input_pic->y_buffer_bit_inc,
                                          input_pic->y_stride_bit_inc / 4,
                                          y_buffer_bit_inc,
                                          y_stride_bit_inc,
                                          width_y,
                                          height_y);

            // U
            svt_c_unpack_compressed_10bit(input_pic->u_buffer_bit_inc,
                                          input_pic->u_stride_bit_inc / 4,
                                          u_buffer_bit_inc,
                                          u_stride_bit_inc,
                                          width_y >> ss_x,
                                          height_y >> ss_y);

            // V
            svt_c_unpack_compressed_10bit(input_pic->v_buffer_bit_inc,
                                          input_pic->v_stride_bit_inc / 4,
                                          v_buffer_bit_inc,
                                          v_stride_bit_inc,
                                          width_y >> ss_x,
                                          height_y >> ss_y);
        }

        pcs->ppcs->luma_sse = get_sse_10bit(src_pic->y_buffer,
                                            src_pic->y_stride,
                                            y_buffer_bit_inc,
                                            y_stride_bit_inc,
                                            (uint16_t*)recon_ptr->y_buffer,
                                            recon_ptr->y_stride,
                                            pic_w,
                                            pic_h);

        pcs->ppcs->cb_sse = get_sse_10bit(src_pic->u_buffer,
                                          src_pic->u_stride,
                                          u_buffer_bit_inc,
                                          u_stride_bit_inc,
                                          (uint16_t*)recon_ptr->u_buffer,
                                          recon_ptr->u_stride,
                                          pic_w >> ss_x,
                                          pic_h >> ss_y);

        pcs->ppcs->cr_sse = get_sse_10bit(src_pic->v_buffer,
                                          src_pic->v_stride,
                                          v_buffer_bit_inc,
                                          v_stride_bit_inc,
                                          (uint16_t*)recon_ptr->v_buffer,
                                          recon_ptr->v_stride,
                                          pic_w >> ss_x,
                                          pic_h >> ss_y);

        if (free_memory && pcs->ppcs->do_tf == true) {
            SVT_DELETE(pcs->ppcs->saved_src_pic);
        }
        if (pcs->ppcs->do_tf == false) {
            SVT_FREE_ARRAY(y_buffer_bit_inc);
            SVT_FREE_ARRAY(u_buffer_bit_inc);
            SVT_FREE_ARRAY(v_buffer_bit_inc);
        }
    }
    SVT_DELETE(upscaled_recon);
    return SVT_ErrorNone;
}

void pad_ref_and_set_flags(PictureControlSet* pcs, SequenceControlSet* scs) {
    ReferenceObject* ref_object = (ReferenceObject*)pcs->ppcs->ref_pic_wrapper->object_ptr;

    PictureBufferDesc* ref_pic_ptr;
    PictureBufferDesc* ref_pic_16bit_ptr;

    {
        svt_aom_get_recon_pic(pcs, &ref_pic_ptr, 0);
        svt_aom_get_recon_pic(pcs, &ref_pic_16bit_ptr, 1);
    }
    const bool     is_16bit     = (scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT);
    const uint32_t color_format = ref_pic_ptr->color_format;
    const uint16_t ss_x         = (color_format == SVT_YUV444 ? 0 : 1);
    const uint16_t ss_y         = (color_format >= SVT_YUV422 ? 0 : 1);

    if (!is_16bit) {
#if !FIX_BOUNDARY_PAD
        svt_aom_pad_picture_to_multiple_of_min_blk_size_dimensions(scs, ref_pic_ptr);
#endif
        // Y samples
        svt_aom_generate_padding(ref_pic_ptr->y_buffer,
                                 ref_pic_ptr->y_stride,
                                 ref_pic_ptr->width,
                                 ref_pic_ptr->height,
                                 ref_pic_ptr->border,
                                 ref_pic_ptr->border);

        // Cb samples
        svt_aom_generate_padding(ref_pic_ptr->u_buffer,
                                 ref_pic_ptr->u_stride,
                                 (ref_pic_ptr->width + ss_x) >> ss_x,
                                 (ref_pic_ptr->height + ss_y) >> ss_y,
                                 (ref_pic_ptr->border + ss_x) >> ss_x,
                                 (ref_pic_ptr->border + ss_y) >> ss_y);

        // Cr samples
        svt_aom_generate_padding(ref_pic_ptr->v_buffer,
                                 ref_pic_ptr->v_stride,
                                 (ref_pic_ptr->width + ss_x) >> ss_x,
                                 (ref_pic_ptr->height + ss_y) >> ss_y,
                                 (ref_pic_ptr->border + ss_x) >> ss_x,
                                 (ref_pic_ptr->border + ss_y) >> ss_y);
    }

    //We need this for MCP
    if (is_16bit) {
#if !FIX_BOUNDARY_PAD
        // Non visible Reference samples should be overwritten by the last visible line of pixels
        svt_aom_pad_picture_to_multiple_of_min_blk_size_dimensions_16bit(scs, ref_pic_16bit_ptr);
#endif

        // Y samples
        svt_aom_generate_padding16_bit((uint16_t*)ref_pic_16bit_ptr->y_buffer,
                                       ref_pic_16bit_ptr->y_stride,
                                       ref_pic_16bit_ptr->width,
                                       ref_pic_16bit_ptr->height,
                                       ref_pic_16bit_ptr->border,
                                       ref_pic_16bit_ptr->border);

        // Cb samples
        svt_aom_generate_padding16_bit((uint16_t*)ref_pic_16bit_ptr->u_buffer,
                                       ref_pic_16bit_ptr->u_stride,
                                       (ref_pic_16bit_ptr->width + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->height + ss_y) >> ss_y,
                                       (ref_pic_16bit_ptr->border + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->border + ss_y) >> ss_y);

        // Cr samples
        svt_aom_generate_padding16_bit((uint16_t*)ref_pic_16bit_ptr->v_buffer,
                                       ref_pic_16bit_ptr->v_stride,
                                       (ref_pic_16bit_ptr->width + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->height + ss_y) >> ss_y,
                                       (ref_pic_16bit_ptr->border + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->border + ss_y) >> ss_y);

        // Unpack ref samples (to be used @ MD)
        svt_aom_un_pack2d(
            ((uint16_t*)ref_pic_16bit_ptr->y_buffer) -
                (ref_pic_16bit_ptr->border + ref_pic_16bit_ptr->border * ref_pic_16bit_ptr->y_stride),
            ref_pic_16bit_ptr->y_stride,
            ref_pic_ptr->y_buffer - (ref_pic_ptr->border + ref_pic_ptr->border * ref_pic_ptr->y_stride),
            ref_pic_ptr->y_stride,
            ref_pic_ptr->y_buffer_bit_inc - (ref_pic_ptr->border + ref_pic_ptr->border * ref_pic_ptr->y_stride_bit_inc),
            ref_pic_ptr->y_stride_bit_inc,
            ref_pic_16bit_ptr->width + (ref_pic_ptr->border << 1),
            ref_pic_16bit_ptr->height + (ref_pic_ptr->border << 1));
        svt_aom_un_pack2d(
            ((uint16_t*)ref_pic_16bit_ptr->u_buffer) -
                ((ref_pic_16bit_ptr->border >> ss_x) +
                 ((ref_pic_16bit_ptr->border >> ss_y) * ref_pic_16bit_ptr->u_stride)),
            ref_pic_16bit_ptr->u_stride,
            ref_pic_ptr->u_buffer -
                ((ref_pic_ptr->border >> ss_x) + ((ref_pic_ptr->border >> ss_y) * ref_pic_ptr->u_stride)),
            ref_pic_ptr->u_stride,
            ref_pic_ptr->u_buffer_bit_inc -
                ((ref_pic_ptr->border >> ss_x) + ((ref_pic_ptr->border >> ss_y) * ref_pic_ptr->u_stride_bit_inc)),
            ref_pic_ptr->u_stride_bit_inc,
            (ref_pic_16bit_ptr->width + ss_x + (ref_pic_ptr->border << 1)) >> ss_x,
            (ref_pic_16bit_ptr->height + ss_y + (ref_pic_ptr->border << 1)) >> ss_y);
        svt_aom_un_pack2d(
            ((uint16_t*)ref_pic_16bit_ptr->v_buffer) -
                ((ref_pic_16bit_ptr->border >> ss_x) +
                 ((ref_pic_16bit_ptr->border >> ss_y) * ref_pic_16bit_ptr->v_stride)),
            ref_pic_16bit_ptr->v_stride,
            ref_pic_ptr->v_buffer -
                ((ref_pic_ptr->border >> ss_x) + ((ref_pic_ptr->border >> ss_y) * ref_pic_ptr->v_stride)),
            ref_pic_ptr->v_stride,
            ref_pic_ptr->v_buffer_bit_inc -
                ((ref_pic_ptr->border >> ss_x) + ((ref_pic_ptr->border >> ss_y) * ref_pic_ptr->v_stride_bit_inc)),
            ref_pic_ptr->v_stride_bit_inc,
            (ref_pic_16bit_ptr->width + ss_x + (ref_pic_ptr->border << 1)) >> ss_x,
            (ref_pic_16bit_ptr->height + ss_y + (ref_pic_ptr->border << 1)) >> ss_y);
    }
    if ((scs->is_16bit_pipeline) && (!is_16bit)) {
        // Y samples
        svt_aom_generate_padding16_bit((uint16_t*)ref_pic_16bit_ptr->y_buffer,
                                       ref_pic_16bit_ptr->y_stride,
#if FIX_BOUNDARY_PAD
                                       ref_pic_16bit_ptr->width,
                                       ref_pic_16bit_ptr->height,
#else
                                       ref_pic_16bit_ptr->width - scs->max_input_pad_right,
                                       ref_pic_16bit_ptr->height - scs->max_input_pad_bottom,
#endif
                                       ref_pic_16bit_ptr->border,
                                       ref_pic_16bit_ptr->border);

        // Cb samples
        svt_aom_generate_padding16_bit((uint16_t*)ref_pic_16bit_ptr->u_buffer,
                                       ref_pic_16bit_ptr->u_stride,
#if FIX_BOUNDARY_PAD
                                       (ref_pic_16bit_ptr->width + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->height + ss_y) >> ss_y,
#else
                                       (ref_pic_16bit_ptr->width + ss_x - scs->max_input_pad_right) >> ss_x,
                                       (ref_pic_16bit_ptr->height + ss_y - scs->max_input_pad_bottom) >> ss_y,
#endif
                                       (ref_pic_16bit_ptr->border + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->border + ss_y) >> ss_y);

        // Cr samples
        svt_aom_generate_padding16_bit((uint16_t*)ref_pic_16bit_ptr->v_buffer,
                                       ref_pic_16bit_ptr->v_stride,
#if FIX_BOUNDARY_PAD
                                       (ref_pic_16bit_ptr->width + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->height + ss_y) >> ss_y,
#else
                                       (ref_pic_16bit_ptr->width + ss_x - scs->max_input_pad_right) >> ss_x,
                                       (ref_pic_16bit_ptr->height + ss_y - scs->max_input_pad_bottom) >> ss_y,
#endif
                                       (ref_pic_16bit_ptr->border + ss_x) >> ss_x,
                                       (ref_pic_16bit_ptr->border + ss_y) >> ss_y);

        // Hsan: unpack ref samples (to be used @ MD)

        //Y
        uint16_t* buf_16bit = (uint16_t*)(ref_pic_16bit_ptr->y_buffer) -
            (ref_pic_16bit_ptr->border + (ref_pic_16bit_ptr->border * ref_pic_16bit_ptr->y_stride));
        uint8_t* buf_8bit = ref_pic_ptr->y_buffer -
            (ref_pic_ptr->border + (ref_pic_ptr->border * ref_pic_ptr->y_stride));
        svt_convert_16bit_to_8bit(buf_16bit,
                                  ref_pic_16bit_ptr->y_stride,
                                  buf_8bit,
                                  ref_pic_ptr->y_stride,
                                  ref_pic_16bit_ptr->width + (ref_pic_ptr->border << 1),
                                  ref_pic_16bit_ptr->height + (ref_pic_ptr->border << 1));

        //CB
        buf_16bit = (uint16_t*)(ref_pic_16bit_ptr->u_buffer) -
            ((ref_pic_16bit_ptr->border >> ss_x) + ((ref_pic_16bit_ptr->border >> ss_y) * ref_pic_16bit_ptr->u_stride));
        buf_8bit = ref_pic_ptr->u_buffer -
            ((ref_pic_ptr->border >> ss_x) + ((ref_pic_ptr->border >> ss_y) * ref_pic_ptr->u_stride));
        svt_convert_16bit_to_8bit(buf_16bit,
                                  ref_pic_16bit_ptr->u_stride,
                                  buf_8bit,
                                  ref_pic_ptr->u_stride,
                                  (ref_pic_16bit_ptr->width + ss_x + (ref_pic_ptr->border << 1)) >> ss_x,
                                  (ref_pic_16bit_ptr->height + ss_y + (ref_pic_ptr->border << 1)) >> ss_y);

        //CR
        buf_16bit = (uint16_t*)(ref_pic_16bit_ptr->v_buffer) -
            ((ref_pic_16bit_ptr->border >> ss_x) + ((ref_pic_16bit_ptr->border >> ss_y) * ref_pic_16bit_ptr->v_stride));
        buf_8bit = ref_pic_ptr->v_buffer -
            ((ref_pic_ptr->border >> ss_x) + ((ref_pic_ptr->border >> ss_y) * ref_pic_ptr->v_stride));
        svt_convert_16bit_to_8bit(buf_16bit,
                                  ref_pic_16bit_ptr->v_stride,
                                  buf_8bit,
                                  ref_pic_ptr->v_stride,
                                  (ref_pic_16bit_ptr->width + ss_x + (ref_pic_ptr->border << 1)) >> ss_x,
                                  (ref_pic_16bit_ptr->height + ss_y + (ref_pic_ptr->border << 1)) >> ss_y);
    }
    // set up the ref POC
    ref_object->ref_poc = pcs->ppcs->picture_number;

    // set up the base_q_idx
    ref_object->base_q_idx = pcs->ppcs->frm_hdr.quantization_params.base_q_idx;

    // set up the Slice Type
    ref_object->slice_type = pcs->ppcs->slice_type;
    ref_object->r0         = pcs->ppcs->r0;
}

/*
 * Prepare the input picture for EncDec processing, including any necessary
 * padding, compressing, packing, or bit depth conversion.
 */
static void prepare_input_picture(SequenceControlSet* scs, PictureControlSet* pcs, EncDecContext* ctx,
                                  PictureBufferDesc* input_pic, uint32_t sb_org_x, uint32_t sb_org_y) {
    // NOTE: pcs->input_frame16bit is now constructed once per picture in prepare_input_picture16b()
    // (md_config_process.c). The per-SB packing below used ctx->input_sample16bit_buffer, which is now
    // NULL, so it is disabled; kept here (under #if 0) for reference.
    (void)scs;
    (void)pcs;
    (void)ctx;
    (void)input_pic;
    (void)sb_org_x;
    (void)sb_org_y;
#if 0
    bool     is_16bit  = ctx->is_16bit;
    uint32_t sb_size   = block_size_wide[pcs->ppcs->av2_cm->sb_size];
    uint32_t sb_width  = MIN(sb_size, pcs->ppcs->aligned_width - sb_org_x);
    uint32_t sb_height = MIN(sb_size, pcs->ppcs->aligned_height - sb_org_y);

    if (is_16bit && scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT) {
        //SB128_TODO change 10bit SB creation

        const uint32_t input_luma_offset = (sb_org_y * input_pic->y_stride) + sb_org_x;
        const uint32_t input_cb_offset   = ((sb_org_y >> 1) * input_pic->u_stride) + (sb_org_x >> 1);
        const uint32_t input_cr_offset   = ((sb_org_y >> 1) * input_pic->v_stride) + (sb_org_x >> 1);

        //sb_width is n*8 so the 2bit-decompression kernel works properly
        uint32_t comp_stride_y           = input_pic->y_stride / 4;
        uint32_t comp_luma_buffer_offset = sb_org_x / 4 + sb_org_y * comp_stride_y;

        svt_aom_compressed_pack_sb(input_pic->y_buffer + input_luma_offset,
                                   input_pic->y_stride,
                                   input_pic->y_buffer_bit_inc + comp_luma_buffer_offset,
                                   comp_stride_y,
                                   (uint16_t*)ctx->input_sample16bit_buffer->y_buffer,
                                   ctx->input_sample16bit_buffer->y_stride,
                                   sb_width,
                                   sb_height);

        uint32_t comp_stride_uv            = input_pic->u_stride / 4;
        uint32_t comp_chroma_buffer_offset = sb_org_x / 4 / 2 + sb_org_y / 2 * comp_stride_uv;

        svt_aom_compressed_pack_sb(input_pic->u_buffer + input_cb_offset,
                                   input_pic->u_stride,
                                   input_pic->u_buffer_bit_inc + comp_chroma_buffer_offset,
                                   comp_stride_uv,
                                   (uint16_t*)ctx->input_sample16bit_buffer->u_buffer,
                                   ctx->input_sample16bit_buffer->u_stride,
                                   sb_width / 2,
                                   sb_height / 2);
        svt_aom_compressed_pack_sb(input_pic->v_buffer + input_cr_offset,
                                   input_pic->v_stride,
                                   input_pic->v_buffer_bit_inc + comp_chroma_buffer_offset,
                                   comp_stride_uv,
                                   (uint16_t*)ctx->input_sample16bit_buffer->v_buffer,
                                   ctx->input_sample16bit_buffer->v_stride,
                                   sb_width / 2,
                                   sb_height / 2);

        // PAD the packed source in incomplete sb up to max SB size
        svt_aom_pad_input_picture_16bit((uint16_t*)ctx->input_sample16bit_buffer->y_buffer,
                                        ctx->input_sample16bit_buffer->y_stride,
                                        sb_width,
                                        sb_height,
                                        sb_size - sb_width,
                                        sb_size - sb_height);

        // Safe to divide by 2 (sb_size - sb_width) >> 1), with no risk of off-of-one issues
        // from chroma subsampling as picture is already 8px aligned
        svt_aom_pad_input_picture_16bit((uint16_t*)ctx->input_sample16bit_buffer->u_buffer,
                                        ctx->input_sample16bit_buffer->u_stride,
                                        sb_width >> 1,
                                        sb_height >> 1,
                                        (sb_size - sb_width) >> 1,
                                        (sb_size - sb_height) >> 1);

        svt_aom_pad_input_picture_16bit((uint16_t*)ctx->input_sample16bit_buffer->v_buffer,
                                        ctx->input_sample16bit_buffer->v_stride,
                                        sb_width >> 1,
                                        sb_height >> 1,
                                        (sb_size - sb_width) >> 1,
                                        (sb_size - sb_height) >> 1);

        if (ctx->md_ctx->hbd_md == 0) {
            svt_aom_store16bit_input_src(
                ctx->input_sample16bit_buffer, pcs, sb_org_x, sb_org_y, sb_size, sb_size);
        }
    }

    if (is_16bit && scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT) {
        const uint32_t input_luma_offset = ((sb_org_y)*input_pic->y_stride) + (sb_org_x);
        const uint32_t input_cb_offset   = (((sb_org_y) >> 1) * input_pic->u_stride) + ((sb_org_x) >> 1);
        const uint32_t input_cr_offset   = (((sb_org_y) >> 1) * input_pic->v_stride) + ((sb_org_x) >> 1);

        sb_width  = ((sb_width < MIN_SB_SIZE) || ((sb_width > MIN_SB_SIZE) && (sb_width < MAX_SB_SIZE)))
             ? MIN(sb_size, (pcs->ppcs->aligned_width + scs->border) - sb_org_x)
             : sb_width;
        sb_height = ((sb_height < MIN_SB_SIZE) || ((sb_height > MIN_SB_SIZE) && (sb_height < MAX_SB_SIZE)))
            ? MIN(sb_size, (pcs->ppcs->aligned_height + scs->border) - sb_org_y)
            : sb_height;

        // PACK Y
        uint16_t* buf_16bit = (uint16_t*)ctx->input_sample16bit_buffer->y_buffer;
        uint8_t*  buf_8bit  = input_pic->y_buffer + input_luma_offset;
        svt_convert_8bit_to_16bit(
            buf_8bit, input_pic->y_stride, buf_16bit, ctx->input_sample16bit_buffer->y_stride, sb_width, sb_height);

        // PACK CB
        buf_16bit = (uint16_t*)ctx->input_sample16bit_buffer->u_buffer;
        buf_8bit  = input_pic->u_buffer + input_cb_offset;
        svt_convert_8bit_to_16bit(buf_8bit,
                                  input_pic->u_stride,
                                  buf_16bit,
                                  ctx->input_sample16bit_buffer->u_stride,
                                  sb_width >> 1,
                                  sb_height >> 1);

        // PACK CR
        buf_16bit = (uint16_t*)ctx->input_sample16bit_buffer->v_buffer;
        buf_8bit  = input_pic->v_buffer + input_cr_offset;
        svt_convert_8bit_to_16bit(buf_8bit,
                                  input_pic->v_stride,
                                  buf_16bit,
                                  ctx->input_sample16bit_buffer->v_stride,
                                  sb_width >> 1,
                                  sb_height >> 1);
    }
#endif
}

/* Derive the MD tool levels for the current pass
*/
static void sig_deriv_enc_dec(SequenceControlSet* scs, PictureControlSet* pcs, ModeDecisionContext* ctx) {
    if (scs->allintra) {
        svt_aom_sig_deriv_enc_dec_allintra(pcs, ctx);
    } else if (scs->static_config.rtc) {
        svt_aom_sig_deriv_enc_dec_rtc(pcs, ctx);
    } else {
        svt_aom_sig_deriv_enc_dec_default(pcs, ctx);
    }
}

void mdc_init_qp_update(PictureControlSet* pcs);
void svt_aom_init_enc_dec_segement(PictureParentControlSet* ppcs);

static void recode_loop_decision_maker(PictureControlSet* pcs, SequenceControlSet* scs, bool* do_recode) {
    PictureParentControlSet* ppcs    = pcs->ppcs;
    EncodeContext* const     enc_ctx = ppcs->scs->enc_ctx;
    RATE_CONTROL* const      rc      = &(enc_ctx->rc);
    bool                     loop    = false;
    FrameHeader*             frm_hdr = &ppcs->frm_hdr;
    int32_t                  q       = frm_hdr->quantization_params.base_q_idx;
    if (ppcs->loop_count == 0) {
        ppcs->q_low  = ppcs->bottom_index;
        ppcs->q_high = ppcs->top_index;
    }

    // Update q and decide whether to do a recode loop
    recode_loop_update_q(ppcs,
                         &loop,
                         &q,
                         &ppcs->q_low,
                         &ppcs->q_high,
                         ppcs->top_index,
                         ppcs->bottom_index,
                         &ppcs->undershoot_seen,
                         &ppcs->overshoot_seen,
                         &ppcs->low_cr_seen,
                         ppcs->loop_count);

    // Special case for overlay frame.
    if (loop && ppcs->is_overlay && ppcs->projected_frame_size < rc->max_frame_bandwidth) {
        loop = false;
    }
    *do_recode = loop;

    if (*do_recode) {
        ppcs->loop_count++;

        frm_hdr->quantization_params.base_q_idx = (uint16_t)CLIP3(
            (int32_t)scs->static_config.min_qp_allowed, (int32_t)scs->static_config.max_qp_allowed, q);

        ppcs->av2_cm->quant_params.base_qindex = frm_hdr->quantization_params.base_q_idx;

        // set initial SB base_q_idx values
        ppcs->av2_cm->delta_q_info.delta_q_present_flag = 0;
        for (int sb_addr = 0; sb_addr < pcs->sb_total_count; ++sb_addr) {
            SuperBlock* sb_ptr = pcs->sb_ptr_array[sb_addr];
            sb_ptr->qindex     = frm_hdr->quantization_params.base_q_idx;
        }

        // adjust SB qindex based on variance
        if (scs->static_config.enable_variance_boost) {
            svt_av2_variance_adjust_qp(pcs);
        }

        // 2pass QPM with tpl_la
        if (scs->static_config.aq_mode == 2 && ppcs->tpl_ctrls.enable && ppcs->r0 != 0) {
            svt_aom_sb_qp_derivation_tpl_la(pcs);
        }

        if (ppcs->av2_cm->delta_q_info.delta_q_present_flag && ppcs->av2_cm->delta_q_info.delta_q_res != 1) {
            // adjust delta q res and normalize superblock delta q values to reduce signaling overhead
            svt_av2_normalize_sb_delta_q(pcs);
        }
    } else {
        ppcs->loop_count = 0;
    }
}

#define AVG_CDF_WEIGHT_LEFT 3
#define AVG_CDF_WEIGHT_TOP_RIGHT 1

/* EncDec (Encode Decode) Kernel */
/*********************************************************************************
 *
 * @brief
 *  The EncDec process contains both the mode decision and the encode pass engines
 *  of the encoder. The mode decision encapsulates multiple partitioning decision (PD) stages
 *  and multiple mode decision (MD) stages. At the end of the last mode decision stage,
 *  the winning partition and modes combinations per block get reconstructed in the encode pass
 *  operation which is part of the common section between the encoder and the decoder
 *  Common encoder and decoder tasks such as Intra Prediction, Motion Compensated Prediction,
 *  Transform, Quantization are performed in this process.
 *
 * @par Description:
 *  The EncDec process operates on an SB basis.
 *  The EncDec process takes as input the Motion Vector XY pairs candidates
 *  and corresponding distortion estimates from the Motion Estimation process,
 *  and the picture-level QP from the Rate Control process. All inputs are passed
 *  through the picture structures: PictureControlSet and SequenceControlSet.
 *  local structures of type EncDecContext and ModeDecisionContext contain all parameters
 *  and results corresponding to the SuperBlock being processed.
 *  each of the context structures is local to on thread and thus there's no risk of
 *  affecting (changing) other SBs data in the process.
 *
 * @param[in] Vector
 *  Motion Vector XY pairs from Motion Estimation process
 *
 * @param[in] Distortion Estimates
 *  Distortion estimates from Motion Estimation process
 *
 * @param[in] Picture QP
 *  Picture Quantization Parameter from Rate Control process
 *
 * @param[out] Blocks
 *  The encode pass takes the selected partitioning and coding modes as input from mode decision for
 *each superblock and produces quantized transfrom coefficients for the residuals and the
 *appropriate syntax elements to be sent to the entropy coding engine
 *
 ********************************************************************************/
static SvtErrorType rtime_alloc_palette_search_buffers(ModeDecisionContext* ctx) {
    if (!ctx->palette_cand_map) {
        SVT_MALLOC_ARRAY(ctx->palette_cand_map, (size_t)MAX_PAL_CAND * MAX_PALETTE_SQUARE);
    }

    if (!ctx->palette_kmeans_data) {
        SVT_MALLOC_ARRAY(ctx->palette_kmeans_data, 2 * MAX_PALETTE_SQUARE);
    }

    if (!ctx->palette_cand_pmi) {
        SVT_MALLOC_ARRAY(ctx->palette_cand_pmi, MAX_PAL_CAND);
    }

    return SVT_ErrorNone;
}

static void update_sb_cdf_and_rate_est(PictureControlSet* pcs, EncDecContext* ed_ctx, SuperBlock* sb_ptr,
                                       uint16_t sb_index, uint32_t sb_origin_x, uint32_t sb_origin_y,
                                       uint32_t pic_width_in_sb, uint8_t sb_size_log2) {
    PictureParentControlSet* ppcs = pcs->ppcs;
    SequenceControlSet*      scs  = pcs->scs;
#if CDF_MD_EC_DBG
    if (sb_index == 0) {
        cdf_dbg_reset_write_all();
    }
#endif
    if (scs->pic_based_rate_est && scs->enc_dec_segment_row_count_array == 1 &&
        scs->enc_dec_segment_col_count_array == 1) {
        if (sb_index == 0) {
            pcs->ec_ctx_array[sb_index] = pcs->md_frame_context;
        } else {
            pcs->ec_ctx_array[sb_index] = pcs->ec_ctx_array[sb_index - 1];
        }
    } else {
        const int32_t mib_size     = (1 << sb_size_log2) >> MI_SIZE_LOG2;
        const int8_t  first_sb_row = (int32_t)(sb_origin_y >> MI_SIZE_LOG2) == sb_ptr->tile_info.mi_row_start;
        const int8_t  first_sb_col = (int32_t)(sb_origin_x >> MI_SIZE_LOG2) == sb_ptr->tile_info.mi_col_start;
        const int8_t has_top_right = sb_ptr->tile_info.mi_col_end > ((int32_t)(sb_origin_x >> MI_SIZE_LOG2) + mib_size);
        // row context of this column: above-right SB, or above at the last column
        const uint32_t row_ctx_index = sb_index - pic_width_in_sb + (has_top_right ? 1 : 0);

        if (first_sb_row) {
            pcs->ec_ctx_array[sb_index] = first_sb_col ? pcs->md_frame_context : pcs->ec_ctx_array[sb_index - 1];
        } else if (first_sb_col) {
            // restore the row context at the 1st column sb
            pcs->ec_ctx_array[sb_index] = pcs->ec_ctx_array[row_ctx_index];
        } else {
            pcs->ec_ctx_array[sb_index] = pcs->ec_ctx_array[sb_index - 1];
            svt_av2_avg_cdf_symbols(&pcs->ec_ctx_array[sb_index],
                                    &pcs->ec_ctx_array[row_ctx_index],
                                    AVG_CDF_WEIGHT_LEFT,
                                    AVG_CDF_WEIGHT_TOP_RIGHT);
        }
    }
    // Per-SB rate-est refresh of the syntax elements (adaptive: uses this SB's propagated CDF context)
    if (pcs->cdf_ctrl.update_se) {
        svt_av2_fill_mode_rates(
            ppcs->av2_cm, &ed_ctx->md_ctx->rate_est_table->mode_costs, &pcs->ec_ctx_array[sb_index]);

        if (pcs->slice_type != I_SLICE) {
            svt_av2_fill_mv_costs(&pcs->ec_ctx_array[sb_index],
                                  ppcs->av2_cm->features.cur_frame_force_integer_mv,
                                  ppcs->av2_cm->features.fr_mv_precision,
                                  &ed_ctx->md_ctx->rate_est_table->mv_costs);
        }
        if (ppcs->av2_cm->features.allow_intrabc) {
            svt_av2_fill_dv_costs(&ed_ctx->md_ctx->rate_est_table->dv_costs,
                                  &pcs->ec_ctx_array[sb_index],
                                  &ed_ctx->md_ctx->rate_est_table->mv_costs);
        }
    }
    // Per-SB rate-est refresh of the coeff costs (adaptive: uses this SB's propagated CDF context)
    if (pcs->cdf_ctrl.update_coef) {
        svt_av2_fill_coeff_costs(
            &ed_ctx->md_ctx->rate_est_table->coeff_costs, &pcs->ec_ctx_array[sb_index], av2_num_planes(ppcs->av2_cm));
    }
}

static void assign_ep_neighbor_arrays(PictureControlSet* pcs, EncDecContext* ed_ctx, uint16_t sb_index,
                                      uint32_t x_sb_index) {
    ModeDecisionContext* md_ctx = ed_ctx->md_ctx;
    MACROBLOCKD*         xd     = &md_ctx->av2x->e_mbd;
    const int            mi_row = md_ctx->sb_origin_y >> MI_SIZE_LOG2;
    const uint16_t       tile_i = ed_ctx->tile_index;

    xd->tile_ctx = &pcs->ec_ctx_array[sb_index];

    xd->above_partition_context[/*plane*/ 0] = (PARTITION_CONTEXT*)pcs->ep_partition_context_na[tile_i]->top_array;
    xd->left_partition_context[/*plane*/ 0]  = (PARTITION_CONTEXT*)(pcs->ep_partition_context_na[tile_i]->left_array) +
        (mi_row & ~MAX_MIB_MASK);
    // SDP chroma tree
    xd->above_partition_context[1] = (PARTITION_CONTEXT*)pcs->ep_partition_context_na_chroma[tile_i]->top_array;
    xd->left_partition_context[1]  = (PARTITION_CONTEXT*)(pcs->ep_partition_context_na_chroma[tile_i]->left_array) +
        (mi_row & ~MAX_MIB_MASK);

    xd->above_entropy_context[0] = (ENTROPY_CONTEXT*)pcs->ep_luma_dc_sign_level_coeff_na_update[tile_i]->top_array;
    xd->left_entropy_context[0]  = (ENTROPY_CONTEXT*)(pcs->ep_luma_dc_sign_level_coeff_na_update[tile_i]->left_array) +
        (mi_row & ~MAX_MIB_MASK);
    xd->above_entropy_context[1] = (ENTROPY_CONTEXT*)pcs->ep_cb_dc_sign_level_coeff_na_update[tile_i]->top_array;
    xd->left_entropy_context[1]  = (ENTROPY_CONTEXT*)(pcs->ep_cb_dc_sign_level_coeff_na_update[tile_i]->left_array) +
        ((mi_row & ~MAX_MIB_MASK) >> 1);
    xd->above_entropy_context[2] = (ENTROPY_CONTEXT*)pcs->ep_cr_dc_sign_level_coeff_na_update[tile_i]->top_array;
    xd->left_entropy_context[2]  = (ENTROPY_CONTEXT*)(pcs->ep_cr_dc_sign_level_coeff_na_update[tile_i]->left_array) +
        ((mi_row & ~MAX_MIB_MASK) >> 1);

    if (x_sb_index == 0) {
        int bh = mi_size_high[pcs->ppcs->av2_cm->sb_size];
        memset(xd->left_partition_context[0] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(PARTITION_CONTEXT));
        memset(xd->left_partition_context[1] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(PARTITION_CONTEXT));
        memset(xd->left_entropy_context[0] + (mi_row & MAX_MIB_MASK), 0, bh * sizeof(ENTROPY_CONTEXT));
        memset(xd->left_entropy_context[1] + ((mi_row & MAX_MIB_MASK) >> 1), 0, (bh >> 1) * sizeof(ENTROPY_CONTEXT));
        memset(xd->left_entropy_context[2] + ((mi_row & MAX_MIB_MASK) >> 1), 0, (bh >> 1) * sizeof(ENTROPY_CONTEXT));
    }
}

SvtErrorType svt_aom_mode_decision_kernel_iter(void* context) {
    // Context & SCS & PCS
    EncDecContext* ed_ctx = (EncDecContext*)context;

    // Input
    ObjectWrapper* enc_dec_tasks_wrapper = NULL;

    // Output
    ObjectWrapper* enc_dec_results_wrapper = NULL;
    EncDecResults* enc_dec_results;
    // SB Loop variables
    SuperBlock* sb_ptr;
    uint16_t    sb_index;
    uint32_t    x_sb_index;
    uint32_t    y_sb_index;
    uint32_t    sb_origin_x;
    uint32_t    sb_origin_y;

    // Segments
    uint16_t        segment_index;
    uint32_t        x_sb_start_index;
    uint32_t        y_sb_start_index;
    uint32_t        sb_start_index;
    uint32_t        sb_segment_count;
    uint32_t        sb_segment_index;
    uint32_t        segment_row_index;
    uint32_t        segment_band_index;
    uint32_t        segment_band_size;
    EncDecSegments* segments_ptr;
    segment_index = 0;

    // Get Mode Decision Results
    const SvtErrorType status = svt_get_full_object(ed_ctx->mode_decision_input_fifo_ptr, &enc_dec_tasks_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }

        EncDecTasks*             enc_dec_tasks = (EncDecTasks*)enc_dec_tasks_wrapper->object_ptr;
        PictureControlSet*       pcs           = (PictureControlSet*)enc_dec_tasks->pcs_wrapper->object_ptr;
        SequenceControlSet*      scs           = pcs->scs;
        ModeDecisionContext*     md_ctx        = ed_ctx->md_ctx;
        PictureParentControlSet* ppcs          = pcs->ppcs;

        md_ctx->pcs                = pcs;
        md_ctx->encoder_bit_depth  = (uint8_t)scs->static_config.encoder_bit_depth;
        md_ctx->corrupted_mv_check = (pcs->ppcs->aligned_width >= (1 << (MV_IN_USE_BITS - 3))) ||
            (pcs->ppcs->aligned_height >= (1 << (MV_IN_USE_BITS - 3)));
        ed_ctx->tile_group_index = enc_dec_tasks->tile_group_index;
        ed_ctx->coded_sb_count   = 0;
        segments_ptr             = pcs->enc_dec_segment_ctrl[ed_ctx->tile_group_index];
        // SB Constants
        const BLOCK_SIZE frame_sb_bsize         = svt_aom_get_frame_sb_bsize(scs, pcs->slice_type);
        uint16_t         sb_size                = block_size_wide[frame_sb_bsize];
        uint8_t  sb_size_log2           = (uint8_t)svt_log2f(sb_size);
        uint32_t pic_width_in_sb        = (pcs->ppcs->aligned_width + sb_size - 1) >> sb_size_log2;
        uint16_t tile_group_width_in_sb = pcs->ppcs->tile_group_info[ed_ctx->tile_group_index].tile_group_width_in_sb;
        ed_ctx->tot_intra_coded_area    = 0;
        ed_ctx->tot_skip_coded_area     = 0;
        ed_ctx->tot_hp_coded_area       = 0;
        ed_ctx->tot_cnt_zero_mv         = 0;
        ed_ctx->tot_total_rate          = 0;
        ed_ctx->tot_bawp_eligible_area  = 0;
        ed_ctx->tot_bawp_used_area      = 0;
        // TIP-first: the picture is coded as TIP direct output, without a normal encode. Only the last tile group
        // to arrive posts the EncDec results.
        bool post_skipped_results = true;
        if (pcs->tip_first_skip) {
            const uint16_t tg_count = pcs->ppcs->tile_group_cols * pcs->ppcs->tile_group_rows;
            svt_block_on_mutex(pcs->intra_mutex);
            post_skipped_results = ++pcs->tip_first_tg_done == tg_count;
            svt_release_mutex(pcs->intra_mutex);
            if (post_skipped_results) {
                SVT_FREE_ARRAY(pcs->ec_ctx_array);
                if (scs->seq_header.film_grain_params_present && pcs->ppcs->is_ref == true &&
                    pcs->ppcs->ref_pic_wrapper) {
                    ((ReferenceObject*)pcs->ppcs->ref_pic_wrapper->object_ptr)->film_grain_params =
                        pcs->ppcs->frm_hdr.film_grain_params;
                }
            }
        }
        // Bypass encdec for the first pass
        if (pcs->tip_first_skip && !post_skipped_results) {
            // the last tile group posts the results
        } else if (svt_aom_is_pic_skipped(pcs->ppcs) || pcs->tip_first_skip) {
            svt_release_object(pcs->ppcs->me_data_wrapper);
            pcs->ppcs->me_data_wrapper = (ObjectWrapper*)NULL;
            pcs->ppcs->pa_me_data      = NULL;
            // Get Empty EncDec Results
            SvtErrorType return_error = svt_get_empty_object(ed_ctx->enc_dec_output_fifo_ptr, &enc_dec_results_wrapper);
            if (return_error != SVT_ErrorNone) {
                svt_release_object(enc_dec_tasks_wrapper);
                return return_error;
            }
            enc_dec_results              = (EncDecResults*)enc_dec_results_wrapper->object_ptr;
            enc_dec_results->pcs_wrapper = enc_dec_tasks->pcs_wrapper;

            // Post EncDec Results
            return_error = svt_post_full_object(enc_dec_results_wrapper);
            if (return_error != SVT_ErrorNone) {
                svt_release_object(enc_dec_results_wrapper);
                svt_release_object(enc_dec_tasks_wrapper);
                return return_error;
            }
        } else {
            // Initialize non-adaptive rate costs independently of CDF updates.
            // Enabled sub-flags are refreshed per SB in update_sb_cdf_and_rate_est().
            if (!pcs->cdf_ctrl.update_se) {
                svt_av2_fill_mode_rates(
                    ppcs->av2_cm, &ed_ctx->md_ctx->rate_est_table->mode_costs, &pcs->md_frame_context);

                if (pcs->slice_type != I_SLICE) {
                    svt_av2_fill_mv_costs(&pcs->md_frame_context,
                                          ppcs->av2_cm->features.cur_frame_force_integer_mv,
                                          ppcs->av2_cm->features.fr_mv_precision,
                                          &ed_ctx->md_ctx->rate_est_table->mv_costs);
                }
                if (ppcs->av2_cm->features.allow_intrabc) {
                    svt_av2_fill_dv_costs(&ed_ctx->md_ctx->rate_est_table->dv_costs,
                                          &pcs->md_frame_context,
                                          &ed_ctx->md_ctx->rate_est_table->mv_costs);
                }
            }
            if (!pcs->cdf_ctrl.update_coef) {
                svt_av2_fill_coeff_costs(
                    &ed_ctx->md_ctx->rate_est_table->coeff_costs, &pcs->md_frame_context, av2_num_planes(ppcs->av2_cm));
            }
            // Segment-loop
            for (;;) {
                bool         continue_processing;
                SvtErrorType return_error = assign_enc_dec_segments(segments_ptr,
                                                                    &segment_index,
                                                                    enc_dec_tasks,
                                                                    ed_ctx->enc_dec_feedback_fifo_ptr,
                                                                    &continue_processing);
                if (return_error != SVT_ErrorNone) {
                    svt_release_object(enc_dec_tasks_wrapper);
                    return return_error;
                }
                if (!continue_processing) {
                    break;
                }
                x_sb_start_index = segments_ptr->x_start_array[segment_index];
                y_sb_start_index = segments_ptr->y_start_array[segment_index];
                sb_start_index   = y_sb_start_index * tile_group_width_in_sb + x_sb_start_index;
                sb_segment_count = segments_ptr->valid_sb_count_array[segment_index];

                segment_row_index  = segment_index / segments_ptr->segment_band_count;
                segment_band_index = segment_index - segment_row_index * segments_ptr->segment_band_count;
                segment_band_size  = (segments_ptr->sb_band_count * (segment_band_index + 1) +
                                      segments_ptr->segment_band_count - 1) /
                    segments_ptr->segment_band_count;

                // Reset Coding Loop State
                svt_aom_reset_mode_decision(scs, ed_ctx->md_ctx, pcs, ed_ctx->tile_group_index, segment_index);

                // Reset EncDec Coding State
                reset_enc_dec( // HT done
                    ed_ctx,
                    pcs,
                    scs,
                    segment_index);

                for (y_sb_index = y_sb_start_index, sb_segment_index = sb_start_index;
                     sb_segment_index < sb_start_index + sb_segment_count;
                     ++y_sb_index) {
                    for (x_sb_index = x_sb_start_index;
                         x_sb_index < tile_group_width_in_sb && (x_sb_index + y_sb_index < segment_band_size) &&
                         sb_segment_index < sb_start_index + sb_segment_count;
                         ++x_sb_index, ++sb_segment_index) {
                        uint16_t tile_group_y_sb_start =
                            pcs->ppcs->tile_group_info[ed_ctx->tile_group_index].tile_group_sb_start_y;
                        uint16_t tile_group_x_sb_start =
                            pcs->ppcs->tile_group_info[ed_ctx->tile_group_index].tile_group_sb_start_x;
                        sb_index = ed_ctx->md_ctx->sb_index = (uint16_t)((y_sb_index + tile_group_y_sb_start) *
                                                                             pic_width_in_sb +
                                                                         x_sb_index + tile_group_x_sb_start);
                        sb_ptr = ed_ctx->md_ctx->sb_ptr = pcs->sb_ptr_array[sb_index];
                        sb_origin_x                     = (x_sb_index + tile_group_x_sb_start) << sb_size_log2;
                        sb_origin_y                     = (y_sb_index + tile_group_y_sb_start) << sb_size_log2;
                        ed_ctx->tile_index              = sb_ptr->tile_info.tile_rs_index;
                        ed_ctx->md_ctx->tile_index      = sb_ptr->tile_info.tile_rs_index;
                        ed_ctx->md_ctx->sb_origin_x     = sb_origin_x;
                        ed_ctx->md_ctx->sb_origin_y     = sb_origin_y;
                        ed_ctx->sb_index                = sb_index;
                        ed_ctx->md_ctx->av2x->e_mbd.svt_tip_unit_hooks = scs->tip_ctrls.unit_memo
                            ? av2_tip_memo_sb_begin(pcs->ppcs->av2_cm, &ed_ctx->md_ctx->tip_unit_memo)
                            : NULL;
                        // The transform search result cache is per thread, so it must not carry results across
                        // superblocks: which superblocks a thread encodes depends on the scheduling, which would
                        // make the output depend on it too. A superblock is always encoded by one thread, in order.
                        av2_tx_cache_new_scope(&ed_ctx->md_ctx->av2x->tx_result_cache);

                        if (sb_origin_x == 0) { //TODO tile start check
                            av2_zero(ed_ctx->md_ctx->av2x->e_mbd.ref_mv_bank);
                            av2_zero(ed_ctx->md_ctx->av2x->e_mbd.warp_param_bank);
                        } else {
                            //this update is needed only when mult=threading is ON
                            ed_ctx->md_ctx->av2x->e_mbd.ref_mv_bank     = pcs->ref_mv_bank_array[sb_index - 1];
                            ed_ctx->md_ctx->av2x->e_mbd.warp_param_bank = pcs->warp_param_bank_array[sb_index - 1];
                        }

                        av2_tile_init(&ed_ctx->md_ctx->av2x->e_mbd.tile, pcs->ppcs->av2_cm, 0, 0);
                        av2_reset_refmv_bank(pcs->ppcs->av2_cm,
                                             &ed_ctx->md_ctx->av2x->e_mbd,
                                             &ed_ctx->md_ctx->av2x->e_mbd.tile,
                                             sb_origin_y / 4,
                                             sb_origin_x / 4);

                        pcs->ec_ctx_array[sb_index] = pcs->md_frame_context;
                        if (pcs->cdf_ctrl.enabled) {
                            update_sb_cdf_and_rate_est(
                                pcs, ed_ctx, sb_ptr, sb_index, sb_origin_x, sb_origin_y, pic_width_in_sb, sb_size_log2);
                        }
                        ed_ctx->md_ctx->md_rate_est_ctx = ed_ctx->md_ctx->rate_est_table;

                        // Configure the SB
                        svt_aom_mode_decision_configure_sb(ed_ctx->md_ctx, pcs, sb_ptr->qindex);
                        // signals set once per SB (i.e. not per PD)
                        svt_aom_sig_deriv_enc_dec_common(scs, pcs, ed_ctx->md_ctx);

                        if (pcs->ppcs->palette_level) {
                            rtime_alloc_palette_search_buffers(ed_ctx->md_ctx);
                        }

                        // Signal initialized here; if needed, will be set in md_encode_block before MDS3
                        md_ctx->need_hbd_comp_mds3 = 0;

                        // If there is only one depth and no NSQ search at PD1, then the partition structure
                        // is fixed.
                        md_ctx->fixed_partition = 0;

                        // Mode Decision - Obtain the final partitioning decision using more accurate info
                        // than previous stages.  Reduce the total number of partitions to 1.

                        // SDP key frames with separate trees: the luma tree of the SB
                        // is searched and encoded first (luma only), then the chroma tree (chroma only)
                        const bool sdp_split_md = is_sdp_enabled_in_keyframe(ppcs->av2_cm);
                        assert(!sdp_split_md || scs->static_config.encoder_bit_depth == SVT_EIGHT_BIT ||
                               pcs->hbd_md == 1);

                        // Allocate the root pc_tree node on the fly; child nodes are allocated as
                        // needed when their split partition is tested (see svt_av2_pick_partition).
                        md_ctx->pc_tree = svt_aom_alloc_pc_tree_node(ppcs->av2_cm,
                                                                     NULL,
                                                                     0,
                                                                     svt_aom_get_frame_sb_bsize(scs, pcs->slice_type),
                                                                     md_ctx->sb_origin_y >> 2,
                                                                     md_ctx->sb_origin_x >> 2,
                                                                     sdp_split_md ? LUMA_PART : SHARED_PART);
                        // The root's region_type defaults to INTRA_REGION (see
                        // svt_aom_alloc_pc_tree_node); override it with the real frame-type-derived
                        // value here, since it's inherited unchanged by every node in the tree.
                        md_ctx->pc_tree->region_type = frame_is_intra_only(pcs->ppcs->av2_cm)
                            ? INTRA_REGION
                            : MIXED_INTER_INTRA_REGION;

                        // Extended SDP: the SB root may signal region_type below it in inter frames
                        md_ctx->pc_tree->extended_sdp_allowed_flag = frame_is_intra_only(pcs->ppcs->av2_cm)
                            ? 0
                            : pcs->ppcs->av2_cm->seq_params.enable_extended_sdp;

                        if (ppcs->multi_pass_pd_level == MULTI_PASS_PD_ON) {
                            // PD_PASS_0 produces only decision info, so PD_PASS_1 must restart
                            // from the SB entry state.
                            md_ctx->pd_pass = PD_PASS_0;
                            sig_deriv_enc_dec(scs, pcs, md_ctx);

                            // Save the SB entry neighbour state before PD_PASS_0 modifies it.
                            svt_aom_copy_neighbour_arrays(
                                pcs, md_ctx, MD_NEIGHBOR_ARRAY_INDEX, MD_NEIGHBOR_ARRAY_PD_SAVE, md_ctx->pc_tree);

                            svt_aom_init_sb_data(scs, pcs, md_ctx);
                            svt_av2_pick_partition(pcs,
                                                   md_ctx,
                                                   md_ctx->pc_tree,
                                                   NULL,
                                                   md_ctx->sb_origin_y >> 2,
                                                   md_ctx->sb_origin_x >> 2,
                                                   0,
                                                   INT_MAX,
                                                   INT64_MAX);

                            // Record PD_PASS_0 decision info for PD_PASS_1.
                            svt_aom_record_pd0_info(ppcs->av2_cm, md_ctx, md_ctx->pc_tree);

                            // Reset the tree and restore the SB entry neighbour state.
                            svt_aom_reset_pc_tree(md_ctx);
                            svt_aom_copy_neighbour_arrays(
                                pcs, md_ctx, MD_NEIGHBOR_ARRAY_PD_SAVE, MD_NEIGHBOR_ARRAY_INDEX, md_ctx->pc_tree);

                            // Restore other SB entry state updated during MD.
                            if (md_ctx->sb_origin_x == 0) { //TODO tile start check
                                av2_zero(md_ctx->av2x->e_mbd.ref_mv_bank);
                                av2_zero(md_ctx->av2x->e_mbd.warp_param_bank);
                            } else {
                                md_ctx->av2x->e_mbd.ref_mv_bank     = pcs->ref_mv_bank_array[sb_index - 1];
                                md_ctx->av2x->e_mbd.warp_param_bank = pcs->warp_param_bank_array[sb_index - 1];
                            }
                            av2_reset_refmv_bank(pcs->ppcs->av2_cm,
                                                 &md_ctx->av2x->e_mbd,
                                                 &md_ctx->av2x->e_mbd.tile,
                                                 sb_origin_y / 4,
                                                 sb_origin_x / 4);
                        }

                        // PD1 MD Tool(s): default MD Tool(s)
                        md_ctx->pd_pass = PD_PASS_1;
                        sig_deriv_enc_dec(scs, pcs, md_ctx);
                        svt_aom_init_sb_data(scs, pcs, md_ctx);
                        svt_av2_pick_partition(pcs,
                                               md_ctx,
                                               md_ctx->pc_tree,
                                               NULL,
                                               md_ctx->sb_origin_y >> 2,
                                               md_ctx->sb_origin_x >> 2,
                                               0,
                                               INT_MAX,
                                               INT64_MAX);
                        // Check that the first partition isn't invalid. A valid first partition doesn't guarantee
                        // the whole tree is valid, but will catch an obviously wrong tree.
                        assert(md_ctx->pc_tree->partition != PARTITION_INVALID);
                        //  Encode Pass
                        if (!ed_ctx->md_ctx->bypass_encdec) {
                            ed_ctx->input_samples = pcs->ppcs->enhanced_pic;
                            prepare_input_picture(scs, pcs, ed_ctx, pcs->ppcs->enhanced_pic, sb_origin_x, sb_origin_y);
                        }
                        if (sb_index == 0) {
                            pcs->ppcs->pcs_total_rate = 0;
                        }
                        ed_ctx->coded_area_sb              = 0;
                        ed_ctx->coded_area_sb_cb_offset_uv = 0;
                        if (!scs->allintra) {
                            pcs->sb_intra[sb_index]       = 0;
                            pcs->sb_min_sq_size[sb_index] = MAX_SB_SIZE;
                            pcs->sb_max_sq_size[sb_index] = 0;
                        }
                        sb_ptr->final_blk_cnt = 0;

                        // Assign the encode-pass partition/entropy neighbour arrays for this SB, mirroring the EC pass
                        assign_ep_neighbor_arrays(pcs, ed_ctx, sb_index, x_sb_index);

                        // Allocate the root ptree node on the fly; child nodes are allocated as
                        // needed for each split partition (see svt_aom_encode_sb).
                        sb_ptr->ptree_root[0]         = av2_alloc_ptree_node(NULL, 0);
                        md_ctx->av2x->e_mbd.tree_type = md_ctx->pc_tree->tree_type;
                        svt_aom_encode_sb(scs,
                                          pcs,
                                          ed_ctx,
                                          sb_ptr,
                                          md_ctx->pc_tree,
                                          sb_ptr->ptree_root[0],
                                          NULL,
                                          md_ctx->sb_origin_y >> 2,
                                          md_ctx->sb_origin_x >> 2);
                        if (sdp_split_md) {
                            // Each 4x4 mi gets its own copy of the luma-tree mi (the chroma tree also writes
                            // its chroma fields per 4x4), then the chroma tree is searched in one MD pass, with the luma
                            // tree as ptree_luma and encoded.
                            svt_av2_sdp_copy_luma_mi_per_4x4(ppcs->av2_cm,
                                                             md_ctx->sb_origin_y >> 2,
                                                             md_ctx->sb_origin_x >> 2,
                                                             ppcs->av2_cm->mib_size,
                                                             ppcs->av2_cm->mib_size);
                            // The encoded luma tree is not read by the chroma-tree search and encode (they follow
                            // ptree_root[0] and the mi): free it before the chroma tree is built
                            const REGION_TYPE luma_region_type = md_ctx->pc_tree->region_type;
                            assert(md_ctx->pc_tree_chroma == NULL);
                            svt_aom_free_pc_tree(md_ctx);
                            md_ctx->blk_ptr        = NULL;
                            md_ctx->pc_tree_chroma = svt_aom_alloc_pc_tree_node(
                                ppcs->av2_cm,
                                NULL,
                                0,
                                svt_aom_get_frame_sb_bsize(scs, pcs->slice_type),
                                md_ctx->sb_origin_y >> 2,
                                md_ctx->sb_origin_x >> 2,
                                CHROMA_PART);
                            md_ctx->pc_tree_chroma->region_type = luma_region_type;
                            md_ctx->pc_tree_chroma->is_cfl_allowed_for_this_chroma_partition =
                                CFL_DISALLOWED_FOR_CHROMA;
                            svt_aom_init_sb_data(scs, pcs, md_ctx);
                            svt_av2_pick_partition(pcs,
                                                   md_ctx,
                                                   md_ctx->pc_tree_chroma,
                                                   sb_ptr->ptree_root[0],
                                                   md_ctx->sb_origin_y >> 2,
                                                   md_ctx->sb_origin_x >> 2,
                                                   0,
                                                   INT_MAX,
                                                   INT64_MAX);
                            assert(md_ctx->pc_tree_chroma->partition != PARTITION_INVALID);
                            sb_ptr->ptree_root[1]         = av2_alloc_ptree_node(NULL, 0);
                            md_ctx->av2x->e_mbd.tree_type = CHROMA_PART;
                            svt_aom_encode_sb(scs,
                                              pcs,
                                              ed_ctx,
                                              sb_ptr,
                                              md_ctx->pc_tree_chroma,
                                              sb_ptr->ptree_root[1],
                                              sb_ptr->ptree_root[0],
                                              md_ctx->sb_origin_y >> 2,
                                              md_ctx->sb_origin_x >> 2);
                            md_ctx->av2x->e_mbd.tree_type = SHARED_PART;
                        }
                        svt_aom_ibc_update_recon16_sb(pcs, (int)md_ctx->sb_origin_x, (int)md_ctx->sb_origin_y);

                        pcs->ref_mv_bank_array[sb_index]     = ed_ctx->md_ctx->av2x->e_mbd.ref_mv_bank;
                        pcs->warp_param_bank_array[sb_index] = ed_ctx->md_ctx->av2x->e_mbd.warp_param_bank;
                        // Free the BlkStruct(s) allocated on the fly during MD for this SB (and their
                        // sub-fields, e.g. MD palette info buffer) along with the pc_tree itself; the
                        // data is no longer needed once the SB has been encoded.
                        svt_aom_free_pc_tree(md_ctx);

                        ed_ctx->coded_sb_count++;
                    }
                    x_sb_start_index = (x_sb_start_index > 0) ? x_sb_start_index - 1 : 0;
                }
            }

            svt_block_on_mutex(pcs->intra_mutex);
            pcs->intra_coded_area += (uint32_t)ed_ctx->tot_intra_coded_area;
            pcs->skip_coded_area += (uint32_t)ed_ctx->tot_skip_coded_area;
            pcs->hp_coded_area += (uint32_t)ed_ctx->tot_hp_coded_area;
            pcs->avg_cnt_zeromv += (uint32_t)ed_ctx->tot_cnt_zero_mv;
            pcs->ppcs->pcs_total_rate += ed_ctx->tot_total_rate;
            pcs->bawp_eligible_area += ed_ctx->tot_bawp_eligible_area;
            pcs->bawp_used_area += ed_ctx->tot_bawp_used_area;
            // Accumulate block selection
            pcs->enc_dec_coded_sb_count += (uint32_t)ed_ctx->coded_sb_count;
            bool last_sb_flag = (pcs->sb_total_count == pcs->enc_dec_coded_sb_count);
            svt_release_mutex(pcs->intra_mutex);

            if (last_sb_flag) {
                bool do_recode = false;
                if ((scs->static_config.rate_control_mode == SVT_AV2_RC_MODE_VBR ||
                     scs->static_config.max_bit_rate != 0) &&
                    scs->enc_ctx->recode_loop != DISALLOW_RECODE) {
                    recode_loop_decision_maker(pcs, scs, &do_recode);
                }

                if (do_recode) {
                    // Deallocate the palette data
                    for (sb_index = 0; sb_index < pcs->enc_dec_coded_sb_count; ++sb_index) {
                        sb_ptr = pcs->sb_ptr_array[sb_index];
                        for (uint16_t blk_cnt = 0; blk_cnt < sb_ptr->final_blk_cnt; blk_cnt++) {
                            EcBlkStruct* final_blk_arr = &(sb_ptr->final_blk_arr[blk_cnt]);
                            SVT_FREE(final_blk_arr->color_index_map);
                            final_blk_arr->color_index_map = NULL;
                            SVT_FREE(final_blk_arr->palette_tok);
                            final_blk_arr->palette_tok = NULL;
                        }
                    }
                    pcs->enc_dec_coded_sb_count = 0;
                    // re-init mode decision configuration for qp update for re-encode frame
                    mdc_init_qp_update(pcs);
                    // init segment for re-encode frame
                    svt_aom_init_enc_dec_segement(pcs->ppcs);
                    uint16_t tg_count = pcs->ppcs->tile_group_cols * pcs->ppcs->tile_group_rows;
                    for (uint16_t tile_group_idx = 0; tile_group_idx < tg_count; tile_group_idx++) {
                        ObjectWrapper* enc_dec_re_encode_tasks_wrapper = NULL;
                        SvtErrorType   return_error = svt_get_empty_object(ed_ctx->enc_dec_feedback_fifo_ptr,
                                                                           &enc_dec_re_encode_tasks_wrapper);
                        if (return_error != SVT_ErrorNone) {
                            svt_release_object(enc_dec_tasks_wrapper);
                            return return_error;
                        }

                        EncDecTasks* enc_dec_re_encode_tasks_ptr      = (EncDecTasks*)
                                                                            enc_dec_re_encode_tasks_wrapper->object_ptr;
                        enc_dec_re_encode_tasks_ptr->pcs_wrapper      = enc_dec_tasks->pcs_wrapper;
                        enc_dec_re_encode_tasks_ptr->input_type       = ENCDEC_TASKS_MDC_INPUT;
                        enc_dec_re_encode_tasks_ptr->tile_group_index = tile_group_idx;

                        // Post the Full Results Object
                        return_error = svt_post_full_object(enc_dec_re_encode_tasks_wrapper);
                        if (return_error != SVT_ErrorNone) {
                            svt_release_object(enc_dec_re_encode_tasks_wrapper);
                            svt_release_object(enc_dec_tasks_wrapper);
                            return return_error;
                        }
                    }

                } else {
                    // A superblock coded as a single skipped block signals no delta-q, so the decoder keeps
                    // the qindex of the previous superblock. Matching that behavior requires a raster scan of
                    // the superblocks of each tile, which is only possible here, once the whole picture is
                    // coded: during mode decision the previous superblock in raster scan order may belong to
                    // another segment and is not necessarily coded yet.
                    update_qindex_for_skipped_sb(pcs);

                    SVT_FREE_ARRAY(pcs->ec_ctx_array);
                    // Copy film grain data from parent picture set to the reference object for
                    // further reference
                    if (scs->seq_header.film_grain_params_present) {
                        if (pcs->ppcs->is_ref == true && pcs->ppcs->ref_pic_wrapper) {
                            ((ReferenceObject*)pcs->ppcs->ref_pic_wrapper->object_ptr)->film_grain_params =
                                pcs->ppcs->frm_hdr.film_grain_params;
                        }
                    }

                    pcs->ppcs->av1x->rdmult =
                        ed_ctx->pic_rdmult[(ed_ctx->bit_depth == SVT_TEN_BIT) ? SVT_10_BIT_MD : SVT_8_BIT_MD];
                    svt_release_object(pcs->ppcs->me_data_wrapper);
                    pcs->ppcs->me_data_wrapper = (ObjectWrapper*)NULL;
                    pcs->ppcs->pa_me_data      = NULL;
                    // Get Empty EncDec Results
                    enc_dec_results_wrapper   = NULL;
                    SvtErrorType return_error = svt_get_empty_object(ed_ctx->enc_dec_output_fifo_ptr,
                                                                     &enc_dec_results_wrapper);
                    if (return_error != SVT_ErrorNone) {
                        svt_release_object(enc_dec_tasks_wrapper);
                        return return_error;
                    }
                    enc_dec_results              = (EncDecResults*)enc_dec_results_wrapper->object_ptr;
                    enc_dec_results->pcs_wrapper = enc_dec_tasks->pcs_wrapper;

                    // Post EncDec Results
                    return_error = svt_post_full_object(enc_dec_results_wrapper);
                    if (return_error != SVT_ErrorNone) {
                        svt_release_object(enc_dec_results_wrapper);
                        svt_release_object(enc_dec_tasks_wrapper);
                        return return_error;
                    }
                }
            }
        }
        // Release Mode Decision Results
        svt_release_object(enc_dec_tasks_wrapper);
        return SVT_ErrorNone;
}

void* svt_aom_mode_decision_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_mode_decision_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
