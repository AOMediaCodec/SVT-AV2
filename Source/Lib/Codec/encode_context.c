/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <stdlib.h>

#include "encode_context.h"
#include "svt_av2_error_codes.h"
#include "svt_threads.h"
#include "avm_compat/av2/encoder/av2_quantize.h"

static SvtErrorType create_stats_buffer(FIRSTPASS_STATS** frame_stats_buffer, STATS_BUFFER_CTX* stats_buf_context,
                                        int num_lap_buffers) {
    SvtErrorType res = SVT_ErrorNone;

    int size = get_stats_buf_size(num_lap_buffers, MAX_LAG_BUFFERS);
    // *frame_stats_buffer =
    //     (FIRSTPASS_STATS *)aom_calloc(size, sizeof(FIRSTPASS_STATS));
    SVT_MALLOC_ARRAY((*frame_stats_buffer), size);
    if (*frame_stats_buffer == NULL) {
        return SVT_ErrorInsufficientResources;
    }

    stats_buf_context->stats_in_start     = *frame_stats_buffer;
    stats_buf_context->stats_in_end_write = stats_buf_context->stats_in_start;
    stats_buf_context->stats_in_end       = stats_buf_context->stats_in_start;
    stats_buf_context->stats_in_buf_end   = stats_buf_context->stats_in_start + size;

    SVT_MALLOC_ARRAY(stats_buf_context->total_left_stats, 1);
    if (stats_buf_context->total_left_stats == NULL) {
        return SVT_ErrorInsufficientResources;
    }
    svt_av2_twopass_zero_stats(stats_buf_context->total_left_stats);
    SVT_MALLOC_ARRAY(stats_buf_context->total_stats, 1);
    if (stats_buf_context->total_stats == NULL) {
        return SVT_ErrorInsufficientResources;
    }
    svt_av2_twopass_zero_stats(stats_buf_context->total_stats);
    stats_buf_context->last_frame_accumulated = -1;

    SVT_CREATE_MUTEX(stats_buf_context->stats_in_write_mutex);
    return res;
}

static void destroy_stats_buffer(STATS_BUFFER_CTX* stats_buf_context, FIRSTPASS_STATS* frame_stats_buffer) {
    SVT_FREE_ARRAY(stats_buf_context->total_left_stats);
    SVT_FREE_ARRAY(stats_buf_context->total_stats);
    SVT_FREE_ARRAY(frame_stats_buffer);
    SVT_DESTROY_MUTEX(stats_buf_context->stats_in_write_mutex);
}

static void encode_context_dctor(Ptr p) {
    EncodeContext* obj = (EncodeContext*)p;
    SVT_DESTROY_MUTEX(obj->total_number_of_recon_frame_mutex);
    SVT_DESTROY_MUTEX(obj->total_number_of_shown_frames_mutex);
    SVT_DESTROY_MUTEX(obj->sc_buffer_mutex);
    SVT_DESTROY_MUTEX(obj->stat_file_mutex);
    SVT_DESTROY_MUTEX(obj->frame_updated_mutex);
    SVT_DESTROY_MUTEX(obj->tip_first_mutex);
    SVT_DELETE(obj->prediction_structure_group_ptr);
    SVT_DELETE_PTR_ARRAY(obj->picture_decision_reorder_queue, obj->picture_decision_reorder_queue_size);
    obj->picture_decision_reorder_queue_size = 0;
    // The parked wrappers belong to the PPCS pool: only the table is freed
    SVT_FREE(obj->multiview_park);
    obj->multiview_park_size = 0;
    SVT_FREE(obj->pre_assignment_buffer);
    SVT_DELETE_PTR_ARRAY(obj->pic_mgr_input_pic_list, obj->pic_mgr_input_pic_list_size);
    obj->pic_mgr_input_pic_list_size = 0;
    SVT_DELETE_PTR_ARRAY(obj->ref_pic_list, obj->ref_pic_list_length);
    SVT_DESTROY_MUTEX(obj->ref_pic_list_mutex);
    SVT_DELETE_PTR_ARRAY(obj->pd_dpb, REF_FRAMES);
    SVT_DESTROY_MUTEX(obj->pd_dpb_mutex);
    SVT_DELETE_PTR_ARRAY(obj->packetization_reorder_queue, obj->packetization_reorder_queue_size);
    obj->packetization_reorder_queue_size = 0;
    SVT_FREE(obj->stats_out.stat);
    destroy_stats_buffer(&obj->stats_buf_context, obj->frame_stats_buffer);
    SVT_FREE_ARRAY(obj->rc.coded_frames_stat_pool);
    SVT_FREE_ARRAY(obj->rc.coded_frames_stat_queue);
    SVT_FREE_ARRAY(obj->enc_quant_dequant_params);

    if (obj->rc_param_queue) {
        SVT_FREE_2D(obj->rc_param_queue);
    }
    SVT_DESTROY_MUTEX(obj->rc_param_queue_mutex);
    SVT_DESTROY_MUTEX(obj->rc.rc_mutex);
}

SvtErrorType svt_aom_encode_context_ctor(EncodeContext* enc_ctx, Ptr object_init_data_ptr) {
    uint32_t picture_index;

    enc_ctx->dctor = encode_context_dctor;

    (void)object_init_data_ptr;
    CHECK_REPORT_ERROR(1, enc_ctx->app_callback_ptr, SVT_ENC_EC_ERROR29);

    SVT_CREATE_MUTEX(enc_ctx->total_number_of_recon_frame_mutex);
    SVT_CREATE_MUTEX(enc_ctx->frame_updated_mutex);
    SVT_CREATE_MUTEX(enc_ctx->tip_first_mutex);
    memset(&enc_ctx->tip_first, 0, sizeof(enc_ctx->tip_first));
    for (int layer = 0; layer < MAX_TEMPORAL_LAYERS; layer++) {
        enc_ctx->tip_first.published_decode_order[layer]    = -1;
        enc_ctx->tip_first.parent_taken_decode_order[layer] = -1;
    }
    SVT_CALLOC_ARRAY(enc_ctx->enc_quant_dequant_params, 1);
    enc_ctx->picture_decision_reorder_queue_size = 0;
    // multi-view park table allocated in svt_av2_enc_init based on the reorder queue size and the number of views
    enc_ctx->multiview_park      = NULL;
    enc_ctx->multiview_park_size = 0;
    SVT_ALLOC_PTR_ARRAY(enc_ctx->pre_assignment_buffer, PRE_ASSIGNMENT_MAX_DEPTH);

    // input pic list allocated in svt_av2_enc_init based on number of ppcs
    enc_ctx->pic_mgr_input_pic_list_size = 0;

    SVT_ALLOC_PTR_ARRAY(enc_ctx->pd_dpb, REF_FRAMES);
    for (picture_index = 0; picture_index < REF_FRAMES; ++picture_index) {
        SVT_NEW(enc_ctx->pd_dpb[picture_index], svt_aom_pa_reference_queue_entry_ctor);
    }
    SVT_CREATE_MUTEX(enc_ctx->pd_dpb_mutex);
    SVT_CREATE_MUTEX(enc_ctx->total_number_of_shown_frames_mutex);
    SVT_CREATE_MUTEX(enc_ctx->ref_pic_list_mutex);

    enc_ctx->initial_picture = true;

    // Sequence Termination Flags
    enc_ctx->terminating_picture_number = ~0u;
    SVT_CREATE_MUTEX(enc_ctx->sc_buffer_mutex);
    enc_ctx->enc_mode         = SPEED_CONTROL_INIT_MOD;
    enc_ctx->recode_tolerance = 25;
    enc_ctx->rc_cfg.min_cr    = 0;
    SVT_CREATE_MUTEX(enc_ctx->stat_file_mutex);
    enc_ctx->num_lap_buffers = 0; // lap not supported for now
    int* num_lap_buffers     = &enc_ctx->num_lap_buffers;
    create_stats_buffer(&enc_ctx->frame_stats_buffer, &enc_ctx->stats_buf_context, *num_lap_buffers);
    SVT_ALLOC_PTR_ARRAY(enc_ctx->rc.coded_frames_stat_queue, CODED_FRAMES_STAT_QUEUE_MAX_DEPTH);
    SVT_CALLOC_ARRAY(enc_ctx->rc.coded_frames_stat_pool, CODED_FRAMES_STAT_QUEUE_MAX_DEPTH);

    SVT_CREATE_MUTEX(enc_ctx->rc.rc_mutex);
    for (picture_index = 0; picture_index < CODED_FRAMES_STAT_QUEUE_MAX_DEPTH; ++picture_index) {
        coded_frames_stats_entry* entry                    = &enc_ctx->rc.coded_frames_stat_pool[picture_index];
        entry->picture_number                              = picture_index;
        entry->frame_total_bit_actual                      = -1;
        enc_ctx->rc.coded_frames_stat_queue[picture_index] = entry;
    }
#if DEBUG_RC_CAP_LOG
    enc_ctx->rc.min_bit_actual_per_gop = 0xfffffffffffff;
#endif
    SVT_MALLOC_2D(enc_ctx->rc_param_queue, (int32_t)PARALLEL_GOP_MAX_NUMBER, 1);

    for (int interval_index = 0; interval_index < PARALLEL_GOP_MAX_NUMBER; interval_index++) {
        enc_ctx->rc_param_queue[interval_index]->first_poc                = 0;
        enc_ctx->rc_param_queue[interval_index]->processed_frame_number   = 0;
        enc_ctx->rc_param_queue[interval_index]->size                     = -1;
        enc_ctx->rc_param_queue[interval_index]->kf_group_bits            = 0;
        enc_ctx->rc_param_queue[interval_index]->kf_group_error_left      = 0;
        enc_ctx->rc_param_queue[interval_index]->end_of_seq_seen          = 0;
        enc_ctx->rc_param_queue[interval_index]->vbr_bits_off_target      = 0;
        enc_ctx->rc_param_queue[interval_index]->vbr_bits_off_target_fast = 0;
        enc_ctx->rc_param_queue[interval_index]->rolling_target_bits      = enc_ctx->rc.avg_frame_bandwidth;
        enc_ctx->rc_param_queue[interval_index]->rolling_actual_bits      = enc_ctx->rc.avg_frame_bandwidth;
        enc_ctx->rc_param_queue[interval_index]->rate_error_estimate      = 0;
        enc_ctx->rc_param_queue[interval_index]->total_actual_bits        = 0;
        enc_ctx->rc_param_queue[interval_index]->total_target_bits        = 0;
        enc_ctx->rc_param_queue[interval_index]->extend_minq              = 0;
        enc_ctx->rc_param_queue[interval_index]->extend_maxq              = 0;
        enc_ctx->rc_param_queue[interval_index]->extend_minq_fast         = 0;
    }
    enc_ctx->rc_param_queue_head_index = 0;
    enc_ctx->cr_sb_end                 = 0;

    SVT_CREATE_MUTEX(enc_ctx->rc_param_queue_mutex);

    enc_ctx->roi_map_evt = NULL;
    return SVT_ErrorNone;
}
