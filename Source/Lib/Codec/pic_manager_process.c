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
#include <string.h>

#include "enc_handle.h"
#include "utility.h"
#include "pcs.h"
#include "sequence_control_set.h"
#include "pic_manager_process.h"
#include "reference_object.h"
#include "pic_demux_results.h"
#include "pic_manager_queue.h"
#include "pred_structure.h"
#include "rc_tasks.h"
#include "svt_av2_error_codes.h"
#include "entropy_coding.h"
#include "svt_log.h"
#include "pic_operators.h"

// Min-Heap Utilities

// Swap two elements in the heap
static inline void heap_swap(uint64_t* heap, int i, int j) {
    uint64_t t = heap[i];
    heap[i]    = heap[j];
    heap[j]    = t;
}

// Restore heap property upward (after insertion)
static void heap_sift_up(uint64_t* heap, int index) {
    while (index > 0) {
        int parent = (index - 1) >> 1;
        if (heap[parent] <= heap[index]) {
            break;
        }
        heap_swap(heap, parent, index);
        index = parent;
    }
}

// Restore heap property downward (after removal)
static void heap_sift_down(uint64_t* heap, int count, int index) {
    for (;;) {
        int left  = (index << 1) + 1;
        int right = left + 1;
        int min   = index;

        if (left < count && heap[left] < heap[min]) {
            min = left;
        }
        if (right < count && heap[right] < heap[min]) {
            min = right;
        }

        if (min == index) {
            break;
        }

        heap_swap(heap, index, min);
        index = min;
    }
}

// Get smallest element (top of heap) without removing it
static inline uint64_t heap_min(const uint64_t* heap, int count) {
    return (count > 0) ? heap[0] : UINT64_MAX;
}

// Remove and return smallest element (top of heap)
static inline uint64_t heap_pop_min(uint64_t* heap, int* count_io) {
    int      count = *count_io;
    uint64_t val   = heap[0];
    heap[0]        = heap[--count];
    heap_sift_down(heap, count, 0);
    *count_io = count;
    return val;
}

// Insert new value into heap
// Returns 1 on success, 0 if heap is full (no growth)
static inline bool heap_push(uint64_t* heap, int* count_io, int capacity, uint64_t value) {
    int count = *count_io;
    if (count == capacity) {
        return false; // heap full, drop or handle overflow
    }
    heap[count] = value;
    heap_sift_up(heap, count);
    *count_io = count + 1;
    return true;
}

void svt_aom_largest_coding_unit_dctor(Ptr p);
void write_stat_to_file(SequenceControlSet* scs, StatStruct stat_struct, uint64_t ref_poc);

static void picture_manager_context_dctor(Ptr p) {
    ThreadContext*         thread_ctx = (ThreadContext*)p;
    PictureManagerContext* obj        = (PictureManagerContext*)thread_ctx->priv;
    SVT_FREE_ARRAY(obj->started_pics_dec_order);
    obj->started_pics_dec_order_size = 0;
    SVT_FREE_ARRAY(obj);
}

/************************************************
 * Picture Manager Context Constructor
 ************************************************/
SvtErrorType svt_aom_picture_manager_context_ctor(ThreadContext* thread_ctx, const EncHandle* enc_handle_ptr,
                                                  int rate_control_index, uint32_t ppcs_count) {
    PictureManagerContext* context_ptr;
    SVT_CALLOC_ARRAY(context_ptr, 1);
    thread_ctx->priv  = context_ptr;
    thread_ctx->dctor = picture_manager_context_dctor;

    context_ptr->picture_input_fifo_ptr = svt_system_resource_get_consumer_fifo(
        enc_handle_ptr->picture_demux_results_resource_ptr, 0);
    context_ptr->picture_manager_output_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->rate_control_tasks_resource_ptr, rate_control_index);
    context_ptr->picture_control_set_fifo_ptr = svt_system_resource_get_producer_fifo(
        enc_handle_ptr->picture_control_set_pool_ptr, 0); //The Child PCS Pool here
    context_ptr->recon_coef_fifo_ptr = svt_system_resource_get_producer_fifo(enc_handle_ptr->enc_dec_pool_ptr,
                                                                             0); //The Child PCS Pool here

    context_ptr->decode_order          = 0;
    context_ptr->consecutive_dec_order = 0;
    SVT_MALLOC_ARRAY(context_ptr->started_pics_dec_order, ppcs_count);
    context_ptr->started_pics_dec_order_size  = ppcs_count;
    context_ptr->started_pics_dec_order_count = 0;
    return SVT_ErrorNone;
}

void svt_aom_set_tile_info(PictureParentControlSet* pcs);

// Find the picture (ref_poc, ref_view) in the reference list
static ReferenceQueueEntry* search_ref_in_ref_queue(EncodeContext* enc_ctx, uint64_t ref_poc, uint8_t ref_view) {
    ReferenceQueueEntry* ref_pic_entry = NULL;
    for (uint32_t i = 0; i < enc_ctx->ref_pic_list_length; i++) {
        ref_pic_entry = enc_ctx->ref_pic_list[i];
        if (ref_pic_entry->is_valid && ref_pic_entry->picture_number == ref_poc && ref_pic_entry->view_id == ref_view) {
            return ref_pic_entry;
        }
    }

    return NULL;
}

// The implicit ref map is only used when every slot has the size of the frame: the ranking
// (svt_av2_get_implicit_ref_frames()) gives each slot the size of the frame, and the resolution independent ranking that
// the frame size from a reference takes with an implicit map is not ported. With resize, the frames that have a slot of
// another size in the DPB have an explicit map.
static bool ref_same_size(const ReferenceObject* ref_obj, const AV2_COMMON* cm) {
    return ref_obj->mi_cols == cm->mi_params.mi_cols && ref_obj->mi_rows == cm->mi_params.mi_rows &&
        ref_obj->avm_ref_buf.buf.y_crop_width == cm->width && ref_obj->avm_ref_buf.buf.y_crop_height == cm->height;
}

// Reorder the refs to the implicit ref ranking (done after ME, once the refs' base_q_idx is known)
static void apply_implicit_ref_order(EncodeContext* enc_ctx, PictureParentControlSet* ppcs) {
    AV2_COMMON* const           cm     = ppcs->av2_cm;
    Av1RpsNode* const           rps    = &ppcs->av1_ref_signal;
    MotionEstimationData* const me     = ppcs->pa_me_data;
    const int                   n_refs = cm->ref_frames_info.num_total_refs;
    if (me->max_cand < n_refs) {
        return;
    }

    ImplicitRefSlot slots[REF_FRAMES] = {0};
    for (int slot = 0; slot < cm->seq_params.ref_frames; slot++) {
        // The decoder does not rank the slots emptied by a key frame or S-frame
        if (!ppcs->dpb_ref_valid[slot]) {
            continue;
        }
        // Multi-view: the slots the picture's view cannot reference stay invalid, so pictures of other views do not
        // delay the ranking
        if (ppcs->scs->static_config.num_views > 1 && !svt_multiview_slot_visible(ppcs->scs, ppcs->view_id, slot)) {
            continue;
        }
        const uint64_t poc = ppcs->dpb_picture_number[slot];
        svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
        const ReferenceQueueEntry* ref_entry = search_ref_in_ref_queue(enc_ctx, poc, ppcs->dpb_view[slot]);
        const bool available = ref_entry && ref_entry->reference_available && ref_entry->reference_object_ptr;
        svt_release_mutex(enc_ctx->ref_pic_list_mutex);
        if (!available) {
            return;
        }
        const ReferenceObject* ref_obj = (const ReferenceObject*)ref_entry->reference_object_ptr->object_ptr;
        if (!ref_same_size(ref_obj, cm)) {
            return;
        }
        slots[slot].valid        = true;
        slots[slot].decode_order = ppcs->dpb_decode_order[slot];
        slots[slot].disp_order   = (int32_t)ref_obj->ref_poc;
        slots[slot].base_q_idx   = ref_obj->base_q_idx;
    }

    // Rank the refs with AVM's av2_get_ref_frames(), which sets remapped_ref_idx, the ref distances and the
    // past/future lists; restore the ref state if the ranking does not give the same refs
    const RefFramesInfo ref_frames_info = cm->ref_frames_info;
    int                 remapped_ref_idx[INTER_REFS_PER_FRAME];
    memcpy(remapped_ref_idx, cm->remapped_ref_idx, sizeof(remapped_ref_idx));
    svt_av2_get_implicit_ref_frames(cm, slots);

    // New ref index -> old ref index
    uint8_t perm[INTER_REFS_PER_FRAME];
    bool    ranked   = cm->ref_frames_info.num_total_refs == n_refs;
    bool    identity = true;
    int     swap_new                   = -1;
    bool    used[INTER_REFS_PER_FRAME] = {false};
    for (int i = 0; ranked && i < n_refs; i++) {
        const uint64_t poc = ppcs->dpb_picture_number[cm->remapped_ref_idx[i]];
        int            ref = 0;
        while (ref < n_refs && rps->ref_poc_array[ref] != poc) {
            ref++;
        }
        if (ref == n_refs) {
            ranked   = swap_new < 0;
            swap_new = i;
            continue;
        }
        used[ref] = true;
        perm[i]   = (uint8_t)ref;
        identity &= ref == i;
    }
    if (ranked && swap_new >= 0) {
        int swap_old = 0;
        while (used[swap_old]) {
            swap_old++;
        }
        perm[swap_new] = (uint8_t)swap_old;
        identity       = false;
    }
    if (!ranked) {
        cm->ref_frames_info = ref_frames_info;
        memcpy(cm->remapped_ref_idx, remapped_ref_idx, sizeof(remapped_ref_idx));
        return;
    }

    // The ranking may pick another slot holding the same frame
    for (int i = 0; i < n_refs; i++) {
        rps->ref_dpb_index[i] = cm->remapped_ref_idx[i];
    }
    // The refs follow the decoder's ranking, so the frame header can use the implicit ref mapping
    cm->implicit_ref_frame_map = svt_av2_implicit_ref_frame_map_allowed(cm, ppcs->frm_hdr.frame_type);
    if (identity) {
        return;
    }

    uint64_t           poc[INTER_REFS_PER_FRAME];
    int                disp[INTER_REFS_PER_FRAME], order_hint[INTER_REFS_PER_FRAME];
    WarpedMotionParams gm[INTER_REFS_PER_FRAME];
    for (int i = 0; i < n_refs; i++) {
        poc[i]        = rps->ref_poc_array[perm[i]];
        disp[i]       = ref_frames_info.ref_display_order_hint[perm[i]];
        order_hint[i] = ppcs->ref_order_hint[perm[i]];
        gm[i]         = cm->global_motion[perm[i]];
    }
    if (swap_new >= 0) {
        poc[swap_new]        = ppcs->dpb_picture_number[cm->remapped_ref_idx[swap_new]];
        disp[swap_new]       = (int)poc[swap_new];
        order_hint[swap_new] = (int)(poc[swap_new] %
                                     (uint64_t)(1 << ppcs->scs->seq_header.order_hint_info.order_hint_bits));
        gm[swap_new]         = default_warp_params;
    }
    for (int i = 0; i < n_refs; i++) {
        rps->ref_poc_array[i]                         = poc[i];
        cm->ref_frames_info.ref_display_order_hint[i] = disp[i];
        ppcs->ref_order_hint[i]                       = order_hint[i];
        cm->global_motion[i]                          = gm[i];
    }

    const uint32_t pu_count = svt_aom_get_me_block_count(ppcs->enable_me_16x16, ppcs->enable_me_8x8);
    for (uint32_t b64 = 0; b64 < ppcs->b64_total_count; b64++) {
        for (uint32_t pu = 0; pu < pu_count; pu++) {
            MeCandidate* cands = &me->me_results[b64][pu * me->max_cand];
            MeCandidate  tmp[INTER_REFS_PER_FRAME];
            for (int i = 0; i < n_refs; i++) {
                tmp[i] = cands[perm[i]];
            }
            if (swap_new >= 0) {
                tmp[swap_new].mv.as_int = ME_CAND_INVALID_MV;
            }
            memcpy(cands, tmp, n_refs * sizeof(*cands));
        }
    }

    uint8_t inv[INTER_REFS_PER_FRAME];
    for (int i = 0; i < n_refs; i++) {
        inv[perm[i]] = (uint8_t)i;
    }
    for (int i = 0; i < n_refs; i++) {
        ppcs->ref_order_remap[i] = inv[ppcs->ref_order_remap[i]];
    }
}

// Use implicit ref mapping when the decoder's ranking of the DPB matches the picture's ref list
static bool implicit_ref_frame_map_matches(EncodeContext* enc_ctx, PictureParentControlSet* ppcs) {
    AV2_COMMON* const cm = ppcs->av2_cm;
    // A multi-view stream has several embedded layers (max_mlayer_id > 0), where the implicit mapping is not allowed
    if (ppcs->scs->static_config.num_views > 1 ||
        !svt_av2_implicit_ref_frame_map_allowed(cm, ppcs->frm_hdr.frame_type)) {
        return false;
    }
    ImplicitRefSlot slots[REF_FRAMES] = {0};
    for (int slot = 0; slot < cm->seq_params.ref_frames; slot++) {
        // The decoder does not rank the slots emptied by a key frame or S-frame
        if (!ppcs->dpb_ref_valid[slot]) {
            continue;
        }
        svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
        const ReferenceQueueEntry* ref_entry = search_ref_in_ref_queue(
            enc_ctx, ppcs->dpb_picture_number[slot], ppcs->dpb_view[slot]);
        const bool available = ref_entry && ref_entry->reference_available && ref_entry->reference_object_ptr;
        svt_release_mutex(enc_ctx->ref_pic_list_mutex);
        if (!available) {
            return false;
        }
        const ReferenceObject* ref_obj = (const ReferenceObject*)ref_entry->reference_object_ptr->object_ptr;
        if (!ref_same_size(ref_obj, cm)) {
            return false;
        }
        slots[slot].valid        = true;
        slots[slot].decode_order = ppcs->dpb_decode_order[slot];
        slots[slot].disp_order   = (int32_t)ref_obj->ref_poc;
        slots[slot].base_q_idx   = ref_obj->base_q_idx;
    }

    // Rank the refs with AVM's av2_get_ref_frames(), compare with the picture's mapping, then restore the ref state
    const RefFramesInfo ref_frames_info = cm->ref_frames_info;
    int                 remapped_ref_idx[INTER_REFS_PER_FRAME];
    memcpy(remapped_ref_idx, cm->remapped_ref_idx, sizeof(remapped_ref_idx));
    svt_av2_get_implicit_ref_frames(cm, slots);
    const int  num_refs = ref_frames_info.num_total_refs;
    const bool match    = cm->ref_frames_info.num_total_refs == num_refs &&
        !memcmp(cm->remapped_ref_idx, remapped_ref_idx, num_refs * sizeof(*remapped_ref_idx));
    cm->ref_frames_info = ref_frames_info;
    memcpy(cm->remapped_ref_idx, remapped_ref_idx, sizeof(remapped_ref_idx));
    return match;
}

static SvtErrorType preserve_picture_manager_input_on_backpressure(PictureManagerContext* context_ptr,
                                                                   ObjectWrapper*         input_wrapper,
                                                                   SvtErrorType           output_status) {
#if CONFIG_SINGLE_THREAD_KERNEL
    if (output_status == SVT_ErrorInsufficientResources &&
        context_ptr->picture_input_fifo_ptr->queue_ptr->single_thread_mode) {
        const SvtErrorType retry_status = svt_fifo_push_front_st(context_ptr->picture_input_fifo_ptr, input_wrapper);
        if (retry_status == SVT_ErrorNone) {
            context_ptr->applied_input_wrapper = input_wrapper;
            return output_status;
        }
        output_status = retry_status;
    }
#endif
    context_ptr->applied_input_wrapper = NULL;
    const SvtErrorType release_status  = svt_release_object(input_wrapper);
    return release_status == SVT_ErrorNone ? output_status : release_status;
}

// The TIP frame buffer is allocated at the max (8-aligned) size; its size follows the 8-aligned size of the frame, which
// is smaller when the frame is resized (its borders are extended from there)
static void set_tip_frame_size(YV12_BUFFER_CONFIG* buf, int width, int height) {
    if (!buf->strides[0]) {
        return; // not allocated (TIP off)
    }
    for (int is_uv = 0; is_uv < 2; is_uv++) {
        buf->widths[is_uv]       = width >> (is_uv ? buf->subsampling_x : 0);
        buf->heights[is_uv]      = height >> (is_uv ? buf->subsampling_y : 0);
        buf->crop_widths[is_uv]  = buf->widths[is_uv];
        buf->crop_heights[is_uv] = buf->heights[is_uv];
    }
}

// The crop (and render) size of a reference buffer is the frame size, as signalled (the buffer has the size padded to a
// multiple of 8): the decoder takes the scale factors and the frame size from a reference from it
static void set_ref_crop_size(YV12_BUFFER_CONFIG* buf, int width, int height) {
    buf->y_crop_width   = width;
    buf->y_crop_height  = height;
    buf->uv_crop_width  = (width + buf->subsampling_x) >> buf->subsampling_x;
    buf->uv_crop_height = (height + buf->subsampling_y) >> buf->subsampling_y;
    buf->render_width   = width;
    buf->render_height  = height;
}

// The scale factors of the references, from their signalled size, as the decoder sets them up
// (read_uncompressed_header()). The TIP frame has the size of the frame. The slots that are not references are identity.
static void setup_ref_scale_factors(AV2_COMMON* cm, bool is_inter) {
    for (int i = 0; i < REF_FRAMES; i++) {
        av2_setup_scale_factors_for_frame(&cm->ref_scale_factors[i], cm->width, cm->height, cm->width, cm->height);
    }
    for (int i = 0; is_inter && i < cm->ref_frames_info.num_total_refs; ++i) {
        const RefCntBuffer* const ref_buf = get_ref_frame_buf(cm, i);
        if (!ref_buf) {
            continue;
        }
        struct scale_factors* const sf = get_ref_scale_factors(cm, i);
        av2_setup_scale_factors_for_frame(
            sf, ref_buf->buf.y_crop_width, ref_buf->buf.y_crop_height, cm->width, cm->height);
        // The references are selected within 1/16x..2x of the frame size (valid_ref_frame_size())
        assert(av2_is_valid_scale(sf));
    }
    av2_setup_scale_factors_for_frame(&cm->tip_ref.scale_factor, cm->width, cm->height, cm->width, cm->height);
    // The global motion of a reference of another size is predicted with the scaled warp: its shear parameters do not
    // select the affine filter, as the decoder computes them (read_global_motion_params()) with the scale factors
    for (int i = 0; is_inter && i < cm->ref_frames_info.num_total_refs; ++i) {
        const struct scale_factors* const sf = get_ref_scale_factors_const(cm, i);
        if (sf && av2_is_scaled(sf) && cm->global_motion[i].wmtype != IDENTITY) {
            av2_get_shear_params(&cm->global_motion[i], sf);
        }
    }
}

// The MFMV maps are allocated at the sequence max size. Their rows are those of the coded size of the frame (the
// stride is its number of 8x8 columns), as the offsets computed from cm->mi_params assume
static void set_tpl_mvs_rows(PictureControlSet* pcs, int mi_rows, int mi_cols) {
    const int tpl_rows = ROUND_POWER_OF_TWO(mi_rows, TMVP_SHIFT_BITS);
    const int tpl_cols = ROUND_POWER_OF_TWO(mi_cols, TMVP_SHIFT_BITS);
    for (int r = 0; r < tpl_rows; r++) {
        pcs->tpl_mvs_rows[r] = pcs->tpl_mvs + r * tpl_cols;
        for (int rf = 0; rf < INTER_REFS_PER_FRAME; rf++) {
            pcs->id_offset_map_rows[rf][r] = pcs->id_offset_map[rf] + r * tpl_cols;
            for (int k = 0; k < 3; k++) {
                pcs->blk_id_map_rows[k][rf][r] = pcs->blk_id_map[k][rf] + r * tpl_cols;
            }
        }
    }
}

/*
  walks the ref picture list, and looks for a particular pic
  return NULL if not found.
*/
void svt_aom_init_enc_dec_segement(PictureParentControlSet* ppcs) {
    SequenceControlSet* scs                  = ppcs->scs;
    const BLOCK_SIZE    frame_sb_bsize       = svt_aom_get_frame_sb_bsize(scs, ppcs->slice_type);
    const uint16_t      frame_sb_size        = block_size_wide[frame_sb_bsize];
    uint8_t             pic_width_in_sb      = (uint8_t)((ppcs->aligned_width + frame_sb_size - 1) / frame_sb_size);
    uint8_t             picture_height_in_sb = (uint8_t)((ppcs->aligned_height + frame_sb_size - 1) / frame_sb_size);
    svt_aom_set_tile_info(ppcs);
    int              sb_size_log2        = ppcs->av2_cm->mib_size_log2;
    uint32_t         enc_dec_seg_col_cnt = scs->enc_dec_segment_col_count_array;
    uint32_t         enc_dec_seg_row_cnt = scs->enc_dec_segment_row_count_array;
    Av1Common* const cm                  = ppcs->av1_cm;
    const int        tile_cols           = ppcs->av1_cm->tiles_info.tile_cols;
    const int        tile_rows           = ppcs->av1_cm->tiles_info.tile_rows;
    uint8_t          tile_group_cols     = MIN(tile_cols, scs->tile_group_col_count_array);
    uint8_t          tile_group_rows     = MIN(tile_rows, scs->tile_group_row_count_array);

    if (tile_group_cols * tile_group_rows > 1) {
        enc_dec_seg_col_cnt = MIN(enc_dec_seg_col_cnt, (uint8_t)(pic_width_in_sb / tile_group_cols));
        enc_dec_seg_row_cnt = MIN(enc_dec_seg_row_cnt, (uint8_t)(picture_height_in_sb / tile_group_rows));
    }
    ppcs->tile_group_cols = tile_group_cols;
    ppcs->tile_group_rows = tile_group_rows;

    uint8_t tile_group_col_start_tile_idx[1024];
    uint8_t tile_group_row_start_tile_idx[1024];

    // Get the tile start index for tile group
    for (uint8_t c = 0; c <= tile_group_cols; c++) {
        tile_group_col_start_tile_idx[c] = c * tile_cols / tile_group_cols;
    }
    for (uint8_t r = 0; r <= tile_group_rows; r++) {
        tile_group_row_start_tile_idx[r] = r * tile_rows / tile_group_rows;
    }
    for (uint8_t r = 0; r < tile_group_rows; r++) {
        for (uint8_t c = 0; c < tile_group_cols; c++) {
            uint16_t tile_group_idx            = r * tile_group_cols + c;
            uint16_t top_left_tile_col_idx     = tile_group_col_start_tile_idx[c];
            uint16_t top_left_tile_row_idx     = tile_group_row_start_tile_idx[r];
            uint16_t bottom_right_tile_col_idx = tile_group_col_start_tile_idx[c + 1];
            uint16_t bottom_right_tile_row_idx = tile_group_row_start_tile_idx[r + 1];

            TileGroupInfo* tg_info_ptr = &ppcs->tile_group_info[tile_group_idx];

            tg_info_ptr->tile_group_tile_start_x = top_left_tile_col_idx;
            tg_info_ptr->tile_group_tile_end_x   = bottom_right_tile_col_idx;

            tg_info_ptr->tile_group_tile_start_y = top_left_tile_row_idx;
            tg_info_ptr->tile_group_tile_end_y   = bottom_right_tile_row_idx;

            tg_info_ptr->tile_group_sb_start_x = cm->tiles_info.tile_col_start_mi[top_left_tile_col_idx] >>
                sb_size_log2;
            tg_info_ptr->tile_group_sb_start_y = cm->tiles_info.tile_row_start_mi[top_left_tile_row_idx] >>
                sb_size_log2;

            // Get the SB end of the bottom right tile
            tg_info_ptr->tile_group_sb_end_x = (cm->tiles_info.tile_col_start_mi[bottom_right_tile_col_idx] >>
                                                sb_size_log2);
            tg_info_ptr->tile_group_sb_end_y = (cm->tiles_info.tile_row_start_mi[bottom_right_tile_row_idx] >>
                                                sb_size_log2);

            // Get the width/height of tile group in SB
            tg_info_ptr->tile_group_height_in_sb = tg_info_ptr->tile_group_sb_end_y -
                tg_info_ptr->tile_group_sb_start_y;
            tg_info_ptr->tile_group_width_in_sb = tg_info_ptr->tile_group_sb_end_x - tg_info_ptr->tile_group_sb_start_x;

            // Init segments within the tile group
            svt_aom_enc_dec_segments_init(ppcs->child_pcs->enc_dec_segment_ctrl[tile_group_idx],
                                          enc_dec_seg_col_cnt,
                                          enc_dec_seg_row_cnt,
                                          tg_info_ptr->tile_group_width_in_sb,
                                          tg_info_ptr->tile_group_height_in_sb);
            // Enable tile parallelism in Entropy Coding stage
            for (uint16_t s = top_left_tile_row_idx; s < bottom_right_tile_row_idx; s++) {
                for (uint16_t d = top_left_tile_col_idx; d < bottom_right_tile_col_idx; d++) {
                    uint16_t tileIdx                                            = s * tile_cols + d;
                    ppcs->child_pcs->ec_info[tileIdx]->entropy_coding_tile_done = false;
                }
            }
            ppcs->child_pcs->entropy_coding_pic_reset_flag = true;
        }
    }
}

/* Picture Manager Kernel */

/***************************************************************************************************
 *
 * @brief
 *  The Picture Manager Process performs the function of managing both the Input Picture buffers and
 *  the Reference Picture buffers and subdividing the Input Picture into Tiles.
 *
 * @par Description:
 *  Both the Input Picture and Reference Picture buffers particular management depends on
 *  the GoP structure already implemented in the Picture decision. Also note that the
 *  Picture Manager sets up the RPS for Entropy Coding as well.
 *
 * @param[in] Input Picture
 *  Input Picture Data
 *
 * @param[in] Reference Picture
 *  Reference Picture Data
 *
 * @param[out] Picture Control Set
 *  Picture Control Set with fully available Reference List
 *
 ***************************************************************************************************/
SvtErrorType svt_aom_picture_manager_kernel_iter(void* context) {
    PictureManagerContext* context_ptr = (PictureManagerContext*)context;

    PictureParentControlSet* pcs;
    SequenceControlSet*      scs;
    EncodeContext*           enc_ctx;

    ObjectWrapper*       input_pic_demux_wrapper = NULL;
    PictureDemuxResults* input_pic_demux;

    InputQueueEntry*     input_entry;
    ReferenceQueueEntry* ref_entry = NULL;

    // Get Input Full Object
    const SvtErrorType status = svt_get_full_object(context_ptr->picture_input_fifo_ptr, &input_pic_demux_wrapper);
    if (status != SVT_ErrorNone) {
        return status;
    }

    input_pic_demux = (PictureDemuxResults*)input_pic_demux_wrapper->object_ptr;

    if (context_ptr->applied_input_wrapper && context_ptr->applied_input_wrapper != input_pic_demux_wrapper) {
        svt_release_object(input_pic_demux_wrapper);
        return SVT_ErrorBadParameter;
    }
    const bool resume_drain = context_ptr->applied_input_wrapper == input_pic_demux_wrapper;

    if (resume_drain) {
        switch (input_pic_demux->picture_type) {
        case SVT_PIC_INPUT:
            pcs     = (PictureParentControlSet*)input_pic_demux->pcs_wrapper->object_ptr;
            scs     = pcs->scs;
            enc_ctx = scs->enc_ctx;
            break;
        case SVT_PIC_REFERENCE:
        case SVT_PIC_FEEDBACK:
            scs     = input_pic_demux->scs;
            enc_ctx = scs->enc_ctx;
            break;
        default:
            context_ptr->applied_input_wrapper = NULL;
            svt_release_object(input_pic_demux_wrapper);
            return SVT_ErrorBadParameter;
        }
    } else {
        // *Note - This should be overhauled and/or replaced when we
        //   need hierarchical support.

        switch (input_pic_demux->picture_type) {
        case SVT_PIC_INPUT:

            pcs     = (PictureParentControlSet*)input_pic_demux->pcs_wrapper->object_ptr;
            scs     = pcs->scs;
            enc_ctx = scs->enc_ctx;

            for (uint32_t input_list_idx = 0; input_list_idx < enc_ctx->pic_mgr_input_pic_list_size; input_list_idx++) {
                input_entry = enc_ctx->pic_mgr_input_pic_list[input_list_idx];

                // If list entry available, add input pic to that slot
                if (input_entry->input_object_ptr == NULL) {
                    input_entry->input_object_ptr = input_pic_demux->pcs_wrapper;
                    break;
                }
            }

            // Overlay pics should be NREF
            if (svt_aom_pic_is_ref(pcs)) {
                svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
                for (uint32_t i = 0; i < enc_ctx->ref_pic_list_length; i++) {
                    ref_entry = enc_ctx->ref_pic_list[i];
                    if (!ref_entry->is_valid) {
                        ref_entry->is_valid = 1;
                        break;
                    }
                    // Check if the reference list is full
                    CHECK_REPORT_ERROR(
                        i != enc_ctx->ref_pic_list_length - 1, enc_ctx->app_callback_ptr, SVT_ENC_PM_ERROR5);
                }
                ref_entry->picture_number                = pcs->picture_number;
                ref_entry->view_id                       = pcs->view_id;
                ref_entry->reference_object_ptr          = NULL;
                ref_entry->release_enable                = true;
                ref_entry->reference_available           = false;
                ref_entry->slice_type                    = pcs->slice_type;
                ref_entry->temporal_layer_index          = pcs->temporal_layer_index;
                ref_entry->frame_context_updated         = false;
                ref_entry->is_alt_ref                    = pcs->is_alt_ref;
                ref_entry->feedback_arrived              = false;
                ref_entry->is_ref                        = svt_aom_pic_is_ref(pcs);
                ref_entry->decode_order                  = pcs->decode_order;
                ref_entry->refresh_frame_mask            = pcs->av1_ref_signal.refresh_frame_mask;
                ref_entry->dec_order_of_last_ref         = UINT64_MAX;

                CHECK_REPORT_ERROR(
                    (pcs->pred_struct_ptr->pred_struct_entry_count * REF_LIST_MAX_DEPTH < MAX_ELAPSED_IDR_COUNT),
                    enc_ctx->app_callback_ptr,
                    SVT_ENC_PM_ERROR6);
                svt_release_mutex(enc_ctx->ref_pic_list_mutex);
            }
            break;

        case SVT_PIC_REFERENCE:
            scs     = input_pic_demux->scs;
            enc_ctx = scs->enc_ctx;
            // Find the Reference in the Reference List
            svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
            for (uint32_t i = 0; i < enc_ctx->ref_pic_list_length; i++) {
                ref_entry = enc_ctx->ref_pic_list[i];
                if (ref_entry->is_valid && ref_entry->picture_number == input_pic_demux->picture_number &&
                    ref_entry->view_id == input_pic_demux->view_id) {
                    // Assign the reference object if there is a match
                    ref_entry->reference_object_ptr = input_pic_demux->ref_pic_wrapper;

                    // Set the reference availability
                    ref_entry->reference_available = true;
                    break;
                }
                // Check if the reference list is full
                CHECK_REPORT_ERROR(i != enc_ctx->ref_pic_list_length - 1, enc_ctx->app_callback_ptr, SVT_ENC_PM_ERROR5);
            }
            CHECK_REPORT_ERROR((ref_entry->picture_number == input_pic_demux->picture_number &&
                                ref_entry->view_id == input_pic_demux->view_id),
                               enc_ctx->app_callback_ptr,
                               SVT_ENC_PM_ERROR8);
            svt_release_mutex(enc_ctx->ref_pic_list_mutex);
            break;
        case SVT_PIC_FEEDBACK:
            scs     = input_pic_demux->scs;
            enc_ctx = scs->enc_ctx;

            // Find the Reference in the Reference Queue
            svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
            for (uint32_t i = 0; i < enc_ctx->ref_pic_list_length; i++) {
                ref_entry = enc_ctx->ref_pic_list[i];
                if (ref_entry->is_valid && ref_entry->picture_number == input_pic_demux->picture_number &&
                    ref_entry->view_id == input_pic_demux->view_id) {
                    // Set the feedback arrived
                    ref_entry->feedback_arrived      = true;
                    ref_entry->frame_context_updated = true;
                    break;
                }
                // Sometimes the reference may not be in the queue (e.g. if a delayed-I causes a ref
                // pic to not be needed, it may be dropped from the queue before feedback arrives).
            }
            svt_release_mutex(enc_ctx->ref_pic_list_mutex);
            // Update the last decode order
            if (input_pic_demux->decode_order == context_ptr->decode_order) {
                context_ptr->decode_order++;
            }
            break;
        default:
            scs     = input_pic_demux->scs;
            enc_ctx = scs->enc_ctx;

            CHECK_REPORT_ERROR_NC(enc_ctx->app_callback_ptr, SVT_ENC_PM_ERROR9);

            pcs     = NULL;
            enc_ctx = NULL;

            break;
        }
    }

        // ***********************************
        //  Common Code
        // *************************************
        if (enc_ctx == NULL) {
            // If no enc_ctx, release the Input Picture Demux Results and exit
            svt_release_object(input_pic_demux_wrapper);
            return SVT_ErrorNone;
        }

        // When consecutive decode order is updated, we should recheck all available pictures to see if they
        // can be started. Rechecking all pictures avoids a hang.
        bool restart_list = false;
        // Check all pics in the input queue and start all ready pictures.  Mark entry as null (invalid) after started.
        for (uint32_t input_list_idx = 0; input_list_idx < enc_ctx->pic_mgr_input_pic_list_size;
             input_list_idx          = restart_list ? 0 : input_list_idx + 1) {
            restart_list = false;
            input_entry  = enc_ctx->pic_mgr_input_pic_list[input_list_idx];

            // If list entry invalid/unavailable, check next entry
            if (input_entry->input_object_ptr == NULL) {
                continue;
            }

            PictureParentControlSet* entry_ppcs = (PictureParentControlSet*)input_entry->input_object_ptr->object_ptr;
            SequenceControlSet*      entry_scs_ptr = entry_ppcs->scs;

            if (scs->tip_ctrls.tip_first_max_run && scs->tip_ctrls.tip_first_follow_parent &&
                entry_ppcs->tip_first_parent_decode_order >= 0 && !entry_ppcs->tip_first_parent_taken) {
                const int parent_layer = svt_av2_tip_first_layer(entry_ppcs->temporal_layer_index - 1);
                svt_block_on_mutex(enc_ctx->tip_first_mutex);
                if (enc_ctx->tip_first.published_decode_order[parent_layer] >=
                    entry_ppcs->tip_first_parent_decode_order) {
                    assert(enc_ctx->tip_first.published_decode_order[parent_layer] ==
                           entry_ppcs->tip_first_parent_decode_order);
                    entry_ppcs->tip_first_parent_tip   = enc_ctx->tip_first.layer[parent_layer].cur_tip;
                    entry_ppcs->tip_first_parent_taken = true;
                    assert(enc_ctx->tip_first.parent_taken_decode_order[parent_layer] <
                           (int64_t)entry_ppcs->decode_order);
                    enc_ctx->tip_first.parent_taken_decode_order[parent_layer] = (int64_t)entry_ppcs->decode_order;
                    restart_list                                               = true;
                }
                svt_release_mutex(enc_ctx->tip_first_mutex);
                if (restart_list) {
                    continue;
                }
            }

            if (entry_ppcs->decode_order != context_ptr->decode_order && (scs->enable_dec_order)) {
                continue;
            }

            // pic mgr starts pictures in dec order (no need to wait for feedback)
            if (entry_scs_ptr->enable_pic_mgr_dec_order) {
                if (entry_ppcs->decode_order > 0 && entry_ppcs->decode_order != context_ptr->pmgr_dec_order + 1) {
                    continue;
                }
            }
            // Only start pictures that can be reached with the given number of reference
            // buffers. PA may have more ref buffers than PM, so can send pictures faster,
            // but PM can't start those pictures until it has sufficient buffers to reach
            // it.
            // When we force decode order processing, we have the appropriate number
            // of reference buffers. This check on scs->enable_dec_order is added to reduce
            // the ref buffers below the DPB size for LD when aggressive MRP is used.
            if (!scs->enable_dec_order &&
                entry_ppcs->decode_order >
                    (context_ptr->consecutive_dec_order + scs->reference_picture_buffer_init_count -
                     entry_ppcs->av2_cm->seq_params.ref_frames)) {
                continue;
            }
            // A dependent view (view > 0) starts after the view-0 picture of its time instant, so that it follows that
            // picture in the rate control FIFO, where it takes that picture's final q-index
            if (entry_ppcs->view_id > 0 && !entry_ppcs->multiview_base_started) {
                continue;
            }

            bool refs_available = true;
            // For INTER frames, check that all references are available before starting the pic
            if (entry_ppcs->slice_type == B_SLICE) {
                // If the frame context can be init'd from the ref frames, then we must wait
                // for the frame contexts of each ref to be available. The primary/secondary
                // refs are set at a later stage, so we must wait for feedback from all ref frames.
                const bool require_ref_fc_udpates = entry_ppcs->av2_cm->features.cross_frame_context ==
                    CROSS_FRAME_CONTEXT_FORWARD;

                for (REF_FRAME_MINUS1 ref = LAST; ref < ALT + 1; ref++) {
                    if (!refs_available) {
                        break;
                    }
                    // hardcode the reference for the overlay frame
                    uint64_t ref_poc = entry_ppcs->is_overlay ? entry_ppcs->picture_number
                                                              : entry_ppcs->av1_ref_signal.ref_poc_array[ref];
                    const uint8_t ref_view = entry_ppcs->is_overlay ? entry_ppcs->view_id
                                                                    : entry_ppcs->av1_ref_signal.ref_view[ref];
                    svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
                    ref_entry = search_ref_in_ref_queue(enc_ctx, ref_poc, ref_view);

                    refs_available = (ref_entry == NULL) ? false
                        : (scs->static_config.rate_control_mode && entry_ppcs->temporal_layer_index == 0 &&
                           !ref_entry->feedback_arrived && !enc_ctx->terminating_sequence_flag_received)
                        ? false
                        : (require_ref_fc_udpates && !ref_entry->frame_context_updated)
                        ? false
                        : ref_entry->reference_available;
                    svt_release_mutex(enc_ctx->ref_pic_list_mutex);
                }

                // The implicit ref ranking (apply_implicit_ref_order, implicit_ref_frame_map_matches) reads the
                // base_q_idx and the size of every DPB slot picture, not only of the refs of the picture, and is
                // skipped when one is not available yet. Wait for all the slot pictures too, otherwise whether the
                // ranking is applied depends on the thread timing and the ref list changes from run to run. The slot
                // pictures precede the picture in decode order and stay in the queue until evicted from the DPB
                if (refs_available && scs->implicit_ref_ctrls.enabled) {
                    for (int slot = 0; slot < entry_ppcs->av2_cm->seq_params.ref_frames && refs_available; slot++) {
                        // Multi-view: the ranking reads only the slots that the picture's view can reference
                        if (scs->static_config.num_views > 1 &&
                            !svt_multiview_slot_visible(scs, entry_ppcs->view_id, slot)) {
                            continue;
                        }
                        svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
                        ref_entry = search_ref_in_ref_queue(
                            enc_ctx, entry_ppcs->dpb_picture_number[slot], entry_ppcs->dpb_view[slot]);
                        if (!ref_entry || !ref_entry->reference_available || !ref_entry->reference_object_ptr) {
                            refs_available = false;
                        }
                        svt_release_mutex(enc_ctx->ref_pic_list_mutex);
                    }
                }
            }

            // TIP-first reads the state left by the previous picture of the same temporal layer
            // (svt_av2_tip_first_decide), which may not be a reference: wait until that picture has published it,
            // otherwise the state read depends on the thread timing. Packetization sends feedback for every picture
            // when TIP-first is on, so the picture manager runs again once it is published
            if (refs_available && scs->tip_ctrls.tip_first_max_run && entry_ppcs->tip_first_prev_decode_order >= 0) {
                const int layer = svt_av2_tip_first_layer(entry_ppcs->temporal_layer_index);
                svt_block_on_mutex(enc_ctx->tip_first_mutex);
                refs_available = enc_ctx->tip_first.published_decode_order[layer] >=
                    entry_ppcs->tip_first_prev_decode_order;
                svt_release_mutex(enc_ctx->tip_first_mutex);
            }

            if (refs_available && scs->tip_ctrls.tip_first_max_run && scs->tip_ctrls.tip_first_follow_parent) {
                if (entry_ppcs->tip_first_parent_decode_order >= 0 && !entry_ppcs->tip_first_parent_taken) {
                    refs_available = false;
                } else if (entry_ppcs->tip_first_wait_child_decode_order >= 0) {
                    const int layer = svt_av2_tip_first_layer(entry_ppcs->temporal_layer_index);
                    svt_block_on_mutex(enc_ctx->tip_first_mutex);
                    refs_available = enc_ctx->tip_first.parent_taken_decode_order[layer] >=
                        entry_ppcs->tip_first_wait_child_decode_order;
                    svt_release_mutex(enc_ctx->tip_first_mutex);
                }
            }

            // If pic is not available to be started (e.g. refs not available or not in order), exit this pic
            if (!refs_available) {
                continue;
            }

            ObjectWrapper* ref_pic_wrapper     = NULL;
            ObjectWrapper* enc_dec_wrapper     = NULL;
            ObjectWrapper* child_pcs_wrapper   = NULL;
            ObjectWrapper* out_results_wrapper = NULL;

            SvtErrorType output_status = SVT_ErrorNone;
            if (svt_aom_pic_is_ref(entry_ppcs)) {
                output_status = svt_get_empty_object(scs->enc_ctx->reference_picture_pool_fifo_ptr, &ref_pic_wrapper);
                if (output_status != SVT_ErrorNone) {
                    return preserve_picture_manager_input_on_backpressure(
                        context_ptr, input_pic_demux_wrapper, output_status);
                }
            }

            output_status = svt_get_empty_object(context_ptr->recon_coef_fifo_ptr, &enc_dec_wrapper);
            if (output_status != SVT_ErrorNone) {
                if (ref_pic_wrapper) {
                    svt_release_object(ref_pic_wrapper);
                }
                return preserve_picture_manager_input_on_backpressure(
                    context_ptr, input_pic_demux_wrapper, output_status);
            }

            output_status = svt_get_empty_object(context_ptr->picture_control_set_fifo_ptr, &child_pcs_wrapper);
            if (output_status != SVT_ErrorNone) {
                svt_release_object(enc_dec_wrapper);
                if (ref_pic_wrapper) {
                    svt_release_object(ref_pic_wrapper);
                }
                return preserve_picture_manager_input_on_backpressure(
                    context_ptr, input_pic_demux_wrapper, output_status);
            }

            output_status = svt_get_empty_object(context_ptr->picture_manager_output_fifo_ptr, &out_results_wrapper);
            if (output_status != SVT_ErrorNone) {
                svt_release_object(child_pcs_wrapper);
                svt_release_object(enc_dec_wrapper);
                if (ref_pic_wrapper) {
                    svt_release_object(ref_pic_wrapper);
                }
                return preserve_picture_manager_input_on_backpressure(
                    context_ptr, input_pic_demux_wrapper, output_status);
            }

            if (svt_aom_pic_is_ref(entry_ppcs)) {
                entry_ppcs->ref_pic_wrapper = ref_pic_wrapper;
                // reset reference object in case of its members are altered by reference scaling
                ReferenceObject* ref = (ReferenceObject*)ref_pic_wrapper->object_ptr;
                // if resolution has changed, and the ref_picsettings do not match scs settings, update ref_pic params
                if (ref->reference_picture->max_width != entry_scs_ptr->max_input_luma_width ||
                    ref->reference_picture->max_height != entry_scs_ptr->max_input_luma_height) {
                    svt_reference_param_update(ref, entry_scs_ptr);
                }
                svt_reference_object_reset(ref, entry_scs_ptr, entry_ppcs->aligned_width, entry_ppcs->aligned_height);
                // Give the new Reference a nominal live_count of 1
                svt_object_inc_live_count(entry_ppcs->ref_pic_wrapper, 1);
#if SRM_REPORT
                entry_ppcs->ref_pic_wrapper->pic_number = entry_ppcs->picture_number;
#endif
                entry_ppcs->av2_cm->cur_frame = &ref->avm_ref_buf;
                // MFMV fields are only used in the closed loop, so the large structures
                // are allocated in closed loop structures only. Requires linking the av2_cm
                // fields (lifetime of ppcs) to the allocated fields.
                entry_ppcs->av2_cm->cur_frame->mvs = ref->mvs;
            } else {
                entry_ppcs->ref_pic_wrapper = NULL;
                entry_ppcs->av2_cm->cur_frame = NULL;
            }
            // Child PCS is released by Packetization
            svt_object_inc_live_count(enc_dec_wrapper, 1);
            EncDecSet* enc_dec_ptr = (EncDecSet*)enc_dec_wrapper->object_ptr;
            // if resolution has changed, and the recon pic settings do not match scs settings, update recon coeff params
            // recon_pic is NULL for a >8bit sequence
            const PictureBufferDesc* const recon_dim_probe = enc_dec_ptr->recon_pic ? enc_dec_ptr->recon_pic
                                                                                    : enc_dec_ptr->recon_pic_16bit;
            if (recon_dim_probe->max_width != entry_scs_ptr->max_input_luma_width ||
                recon_dim_probe->max_height != entry_scs_ptr->max_input_luma_height) {
                recon_coef_update_param(enc_dec_ptr, entry_scs_ptr);
            }
            enc_dec_ptr->enc_dec_wrapper = enc_dec_wrapper;

            // 1.Link The Child PCS to its Parent
            enc_dec_ptr->ppcs_wrapper = input_entry->input_object_ptr;
            enc_dec_ptr->ppcs         = entry_ppcs;

            enc_dec_ptr->ppcs->enc_dec_ptr = enc_dec_ptr;

            // Child PCS is released by Packetization
            svt_object_inc_live_count(child_pcs_wrapper, 1);

            PictureControlSet* child_pcs = (PictureControlSet*)child_pcs_wrapper->object_ptr;

            child_pcs->c_pcs_wrapper_ptr = child_pcs_wrapper;

            // 1.Link The Child PCS to its Parent
            child_pcs->ppcs_wrapper = input_entry->input_object_ptr;
            child_pcs->ppcs         = entry_ppcs;

            child_pcs->ppcs->child_pcs = child_pcs;
            // 1b Link The Child PCS to av1_cm to be used by Restoration
            child_pcs->ppcs->av1_cm->child_pcs = child_pcs;

            // 2. Have some common information between  ChildPCS and ParentPCS.
            child_pcs->scs = entry_ppcs->scs;
            // if resolution has changed, and the child_pcs settings do not match scs settings, update pcs params
            if (child_pcs->frame_width != child_pcs->scs->max_input_luma_width ||
                child_pcs->frame_height != child_pcs->scs->max_input_luma_height) {
                pcs_update_param(child_pcs, entry_ppcs->enc_mode);
            }
            child_pcs->picture_number       = entry_ppcs->picture_number;
            child_pcs->slice_type           = entry_ppcs->slice_type;
            child_pcs->temporal_layer_index = entry_ppcs->temporal_layer_index;

            child_pcs->ppcs->total_num_bits = 0;
            child_pcs->enc_mode             = entry_ppcs->enc_mode;
            child_pcs->b64_total_count      = entry_ppcs->b64_total_count;

            child_pcs->enc_dec_coded_sb_count = 0;
            child_pcs->hbd_md                 = entry_ppcs->hbd_md;

            AV2_COMMON* av2_cm = entry_ppcs->av2_cm;
            av2_cm->sb_size          = svt_aom_get_frame_sb_bsize(child_pcs->scs, child_pcs->slice_type);
            av2_cm->mib_size         = mi_size_wide[av2_cm->sb_size];
            av2_cm->mib_size_log2    = mi_size_wide_log2[av2_cm->sb_size];
            entry_ppcs->log2_sb_size = (uint8_t)av2_cm->mib_size_log2;
            // mi_params is allocated in the child_pcs to save memory, since the fields
            // should only be used in the closed loop. It is memcopied to preserve the
            // pointers which point to the actually allocated locations, so av2_cm doesn't
            // need to reallocate all the grids.
            memcpy(&av2_cm->mi_params, child_pcs->mi_params, sizeof(av2_cm->mi_params));
            // The grids are allocated at the sequence max size; the frame is coded at av2_cm->width x height, which
            // is smaller when it is resized (the stride stays at the max size). The mi grid has the size padded to 8
            av2_cm->mi_params.mi_cols = ALIGN_POWER_OF_TWO(av2_cm->width, 3) >> MI_SIZE_LOG2;
            av2_cm->mi_params.mi_rows = ALIGN_POWER_OF_TWO(av2_cm->height, 3) >> MI_SIZE_LOG2;
            av2_get_tile_limits(
                &av2_cm->tiles, av2_cm->mi_params.mi_rows, av2_cm->mi_params.mi_cols, av2_cm->mib_size_log2);
            av2_cm->tiles.uniform_spacing = 1;
            av2_cm->tiles.log2_cols       = 0;
            av2_cm->tiles.log2_rows       = 0;
            av2_calculate_tile_cols(&av2_cm->tiles);
            av2_calculate_tile_rows(&av2_cm->tiles);
            if (av2_cm->cur_frame == NULL) {
                av2_cm->cur_frame      = &child_pcs->avm_ref_buf;
                av2_cm->cur_frame->mvs = NULL;
            }
            av2_cm->tip_ref.tip_frame = &child_pcs->tip_frame;
            set_tip_frame_size(&child_pcs->tip_frame.buf,
                               av2_cm->mi_params.mi_cols << MI_SIZE_LOG2,
                               av2_cm->mi_params.mi_rows << MI_SIZE_LOG2);
            // Dependent views keep the reference order picture decision gave them (no ranking)
            if (scs->implicit_ref_ctrls.enabled && scs->implicit_ref_ctrls.ranked_refs &&
                entry_ppcs->slice_type == B_SLICE && !entry_ppcs->is_overlay && entry_ppcs->view_id == 0) {
                apply_implicit_ref_order(enc_ctx, entry_ppcs);
            }
            // Frames not reordered above use the implicit ref mapping when it gives their ref list
            if (scs->implicit_ref_ctrls.enabled && !av2_cm->implicit_ref_frame_map) {
                av2_cm->implicit_ref_frame_map = implicit_ref_frame_map_matches(enc_ctx, entry_ppcs);
            }
            { // init cur_frame fields
                av2_cm->cur_frame->display_order_hint = (unsigned int)entry_ppcs->picture_number;
                av2_cm->cur_frame->frame_type         = entry_ppcs->frm_hdr.frame_type;
                av2_cm->cur_frame->order_hint         = entry_ppcs->cur_order_hint;
                svt_memcpy(&av2_cm->cur_frame->ref_order_hints,
                           entry_ppcs->ref_order_hint,
                           sizeof(av2_cm->cur_frame->ref_order_hints));
                svt_memcpy(&av2_cm->cur_frame->ref_display_order_hint,
                           av2_cm->ref_frames_info.ref_display_order_hint,
                           sizeof(av2_cm->ref_frames_info.ref_display_order_hint));
                av2_cm->cur_frame->is_restricted  = 0;
                av2_cm->cur_frame->mi_cols        = av2_cm->mi_params.mi_cols;
                av2_cm->cur_frame->mi_rows        = av2_cm->mi_params.mi_rows;
                av2_cm->cur_frame->width          = av2_cm->width;
                av2_cm->cur_frame->height         = av2_cm->height;
                set_ref_crop_size(&av2_cm->cur_frame->buf, av2_cm->width, av2_cm->height);
                av2_cm->cur_frame->num_ref_frames = av2_cm->ref_frames_info.num_total_refs;
                for (int ref = 0; ref < INTER_REFS_PER_FRAME; ++ref) {
                    av2_cm->cur_frame->global_motion[ref] = av2_cm->global_motion[ref];
                }
            }

            context_ptr->pmgr_dec_order       = child_pcs->ppcs->decode_order;
            // Update consecutive_dec_order using the min-heap of pending decode orders.
            // When the next expected picture arrives, consecutive_dec_order is advanced
            // and any immediately following orders are popped from the heap.
            // Otherwise, the current decode_order is stored in the heap until the gap is filled.
            uint64_t* decode_order_heap = context_ptr->started_pics_dec_order;
            int*      heap_n            = &context_ptr->started_pics_dec_order_count;

            if (entry_ppcs->decode_order == context_ptr->consecutive_dec_order + 1) {
                // Next expected picture arrived
                context_ptr->consecutive_dec_order++;
                // If we update the consecutive_dec_order, then we should check all pictures in the pic_mgr_input_pic_list
                // to see if they can be started. This is necessary to avoid a hang. Consider the case where picture B is
                // stored in pic_mgr_input_pic_list in a spot after picture A. It is possible that picture B could be started
                // before A and update the consecutive_dec_order. If there are no reference or input frames that occur
                // after starting picture B (hence pic manager receives no inputs to re-check the loop) then picture A would
                // never be started. This of course assumes picture B updates the consecutive_dec_order to some value that is
                // required by picture A to start. An alternative solution to prevent the hang would be to order pic_mgr_input_pic_list
                // based on decode order, in which case re-iterating through the list would not be necessary, as the previously
                // described scenario could not happen.
                restart_list = true;
                // Consume consecutive values already waiting in the heap
                while (*heap_n > 0 && heap_min(decode_order_heap, *heap_n) == context_ptr->consecutive_dec_order + 1) {
                    heap_pop_min(decode_order_heap, heap_n);
                    context_ptr->consecutive_dec_order++;
                }
            } else if (entry_ppcs->decode_order > context_ptr->consecutive_dec_order) {
                // Out-of-order arrival, push directly
                heap_push(
                    decode_order_heap, heap_n, context_ptr->started_pics_dec_order_size, entry_ppcs->decode_order);
            }
            // 3.make all  init for ChildPCS
            const BLOCK_SIZE frame_sb_bsize   = svt_aom_get_frame_sb_bsize(entry_scs_ptr, entry_ppcs->slice_type);
            const uint16_t   frame_sb_size    = block_size_wide[frame_sb_bsize];
            uint16_t         pic_width_in_sb  = (entry_ppcs->aligned_width + frame_sb_size - 1) / frame_sb_size;
            uint16_t         pic_height_in_sb = (entry_ppcs->aligned_height + frame_sb_size - 1) / frame_sb_size;

            svt_aom_init_enc_dec_segement(entry_ppcs);
            int                      sb_size_log2 = entry_ppcs->av2_cm->mib_size_log2;
            PictureParentControlSet* ppcs         = child_pcs->ppcs;
            const int                tile_cols    = ppcs->av1_cm->tiles_info.tile_cols;
            const int                tile_rows    = ppcs->av1_cm->tiles_info.tile_rows;
            Av1Common* const         cm           = ppcs->av1_cm;
            uint16_t                 tile_row, tile_col;
            uint32_t                 x_sb_index, y_sb_index;
            SV1_TileInfo             tile_info;

            child_pcs->sb_total_count = pic_width_in_sb * pic_height_in_sb;
            svt_aom_set_coeff_buffers(child_pcs, frame_sb_size, child_pcs->sb_total_count);

            // force re-ctor sb_ptr since child_pcs_ptrs are reused, and sb_ptr could be
            // altered by frame resize when coding previous pictures
            if (scs->static_config.resize_mode > RESIZE_NONE) {
                // Modify sb_prt_array in child pcs
                uint16_t sb_index;
                uint16_t sb_origin_x = 0;
                uint16_t sb_origin_y = 0;
                for (sb_index = 0; sb_index < child_pcs->sb_total_count; ++sb_index) {
                    svt_aom_largest_coding_unit_dctor(child_pcs->sb_ptr_array[sb_index]);
                    svt_aom_largest_coding_unit_ctor(child_pcs->sb_ptr_array[sb_index],
                                                     frame_sb_size,
                                                     (uint16_t)(sb_origin_x * frame_sb_size),
                                                     (uint16_t)(sb_origin_y * frame_sb_size),
                                                     (uint16_t)sb_index,
                                                     child_pcs->enc_mode,
                                                     scs->static_config.rtc,
                                                     scs->allintra,
                                                     child_pcs);
                    // Increment the Order in coding order (Raster Scan Order)
                    sb_origin_y = (sb_origin_x == pic_width_in_sb - 1) ? sb_origin_y + 1 : sb_origin_y;
                    sb_origin_x = (sb_origin_x == pic_width_in_sb - 1) ? 0 : sb_origin_x + 1;
                }

                // reset input_frame16bit to align with enhanced_pic
                if (scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT) {
                    svt_aom_copy_buffer_info(entry_ppcs->enhanced_pic, child_pcs->input_frame16bit);
                }
            } else {
                uint16_t sb_index;
                uint16_t sb_origin_x = 0;
                uint16_t sb_origin_y = 0;
                for (sb_index = 0; sb_index < child_pcs->sb_total_count; ++sb_index) {
                    child_pcs->sb_ptr_array[sb_index]->org_x = (uint16_t)(sb_origin_x * frame_sb_size);
                    child_pcs->sb_ptr_array[sb_index]->org_y = (uint16_t)(sb_origin_y * frame_sb_size);
                    sb_origin_y = (sb_origin_x == pic_width_in_sb - 1) ? sb_origin_y + 1 : sb_origin_y;
                    sb_origin_x = (sb_origin_x == pic_width_in_sb - 1) ? 0 : sb_origin_x + 1;
                }
            }
            // Update pcs->mi_stride
            child_pcs->mi_stride = pic_width_in_sb * (frame_sb_size >> MI_SIZE_LOG2);

            // copy buffer info from the downsampled picture to the input frame 16 bit
            // buffer
            if ((entry_ppcs->frame_resize_enabled) && scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT) {
                svt_aom_copy_buffer_info(entry_ppcs->enhanced_downscaled_pic, child_pcs->input_frame16bit);
            }

            //                        child_pcs->ppcs->av1_cm->pcs = child_pcs;
            // Tile Loop
            for (tile_row = 0; tile_row < tile_rows; tile_row++) {
                svt_aom_tile_set_row(&tile_info, &cm->tiles_info, cm->mi_rows, tile_row);

                for (tile_col = 0; tile_col < tile_cols; tile_col++) {
                    svt_aom_tile_set_col(&tile_info, &cm->tiles_info, cm->mi_cols, tile_col);
                    tile_info.tile_rs_index = tile_col + tile_row * tile_cols;

                    for ((y_sb_index = cm->tiles_info.tile_row_start_mi[tile_row] >> sb_size_log2);
                         (y_sb_index < ((uint32_t)cm->tiles_info.tile_row_start_mi[tile_row + 1] >> sb_size_log2));
                         y_sb_index++) {
                        for ((x_sb_index = cm->tiles_info.tile_col_start_mi[tile_col] >> sb_size_log2);
                             (x_sb_index < ((uint32_t)cm->tiles_info.tile_col_start_mi[tile_col + 1] >> sb_size_log2));
                             x_sb_index++) {
                            int sb_index = (uint16_t)(x_sb_index + y_sb_index * pic_width_in_sb);
                            child_pcs->sb_ptr_array[sb_index]->tile_info = tile_info;
                        }
                    }
                }
            }
            cm->mi_stride = child_pcs->mi_stride;
            // Reset the Reference Lists
            svt_memset(child_pcs->ref_pic_ptr_array, 0, sizeof(child_pcs->ref_pic_ptr_array));
            svt_memset(child_pcs->ref_base_q_idx, 0, sizeof(child_pcs->ref_base_q_idx));
            svt_memset(child_pcs->ref_slice_type, 0, sizeof(child_pcs->ref_slice_type));
            svt_memset(child_pcs->ref_pic_r0, 0, sizeof(child_pcs->ref_pic_r0));

            RefFrameMapPair* ref_frame_map_pairs = av2_cm->ref_frame_map_pairs;
            if (entry_ppcs->slice_type == B_SLICE) {
                for (int ref = 0; ref < av2_cm->ref_frames_info.num_total_refs; ref++) {
                    // hardcode the reference for the overlay frame
                    uint64_t ref_poc = entry_ppcs->is_overlay ? entry_ppcs->picture_number
                                                              : entry_ppcs->av1_ref_signal.ref_poc_array[ref];
                    const uint8_t ref_view = entry_ppcs->is_overlay ? entry_ppcs->view_id
                                                                    : entry_ppcs->av1_ref_signal.ref_view[ref];

                    ref_entry = search_ref_in_ref_queue(enc_ctx, ref_poc, ref_view);
                    assert(ref_entry != 0);
                    CHECK_REPORT_ERROR((ref_entry), enc_ctx->app_callback_ptr, SVT_ENC_PM_ERROR10);

                    // Set the Reference Object
                    ReferenceObject* ref_obj = (ReferenceObject*)ref_entry->reference_object_ptr->object_ptr;
                    // Increment the reference's live_count b/c current pic will use it as a ref
                    svt_object_inc_live_count(ref_entry->reference_object_ptr, 1);
                    child_pcs->ref_pic_ptr_array[ref] = ref_entry->reference_object_ptr;
                    child_pcs->ref_base_q_idx[ref]    = ref_obj->base_q_idx;
                    child_pcs->ref_slice_type[ref]    = ref_obj->slice_type;
                    child_pcs->ref_pic_r0[ref]        = ref_obj->r0;

                    av2_cm->ref_frame_map[get_ref_frame_map_idx(av2_cm, ref)] = &ref_obj->avm_ref_buf;

                    // Update the RefFrameMapPair entries under av2cm which are used for the primary ref frame derivation
                    // The avm_ref_buf.buf should already be pointed at the actual reference pixel data (reference_picture16b)
                    // so AVM inter prediction can read real samples through cm->ref_frame_map[]. See sync_avm_ref_buf and
                    // svt_av2_link_svt_to_avm_buffers.
                    RefFrameMapPair* cur_ref = &ref_frame_map_pairs[get_ref_frame_map_idx(av2_cm, ref)];
                    cur_ref->base_qindex = ref_obj->base_q_idx;
                    cur_ref->disp_order      = (int)ref_obj->ref_poc;
                    cur_ref->frame_type  = ref_obj->frame_type;
                    cur_ref->height          = ref_obj->avm_ref_buf.buf.y_crop_height;
                    cur_ref->width           = ref_obj->avm_ref_buf.buf.y_crop_width;
                    // The embedded layer of a reference is its view, as the decoder's init_ref_map_pair() sets it
                    cur_ref->mlayer_id = ref_obj->view_id;

#if DEBUG_SFRAME
                    if (scs->static_config.pass != ENC_FIRST_PASS) {
                        fprintf(stderr,
                                "\nframe %d, layer %d, ref "
                                "frame %d, ref frame remain dep count %d\n",
                                (int)child_pcs->picture_number,
                                entry_ppcs->temporal_layer_index,
                                (int)child_pcs->ppcs->ref_pic_poc_array[ref],
                                ref_entry->dependent_count);
                    }
#endif
                }
            }

            setup_ref_scale_factors(av2_cm, entry_ppcs->slice_type == B_SLICE);

            if (av2_cm->seq_params.order_hint_info.enable_ref_frame_mvs) {
                // MFMV fields are only needed in the closed loop, so they are allocated in the pcs
                // to save memory. Since av2_cm is allocated in the ppcs, the fields must be linked
                // so av2_cm can point to the proper allocated memory.
                if (child_pcs->tpl_mvs) {
                    set_tpl_mvs_rows(child_pcs, av2_cm->mi_params.mi_rows, av2_cm->mi_params.mi_cols);
                }
                av2_cm->tpl_mvs              = child_pcs->tpl_mvs;
                av2_cm->tpl_mvs_rows         = child_pcs->tpl_mvs_rows;
                av2_cm->tpl_mvs_mem_size_row = child_pcs->tpl_mvs_mem_size_row;
                av2_cm->tpl_mvs_mem_size_col = child_pcs->tpl_mvs_mem_size_col;
                for (int rf = 0; rf < INTER_REFS_PER_FRAME; rf++) {
                    av2_cm->id_offset_map[rf]      = child_pcs->id_offset_map[rf];
                    av2_cm->id_offset_map_rows[rf] = child_pcs->id_offset_map_rows[rf];
                    for (int k = 0; k < 3; k++) {
                        av2_cm->blk_id_map[k][rf]      = child_pcs->blk_id_map[k][rf];
                        av2_cm->blk_id_map_rows[k][rf] = child_pcs->blk_id_map_rows[k][rf];
                    }
                }
                // init to -1 once per picture to decide tmvp sample step
                av2_cm->tmvp_sample_step = -1;
            }

            RateControlTasks* rc_tasks = (RateControlTasks*)out_results_wrapper->object_ptr;
            rc_tasks->pcs_wrapper      = child_pcs->c_pcs_wrapper_ptr;
            rc_tasks->task_type        = RC_INPUT;

            // Post the Full Results Object
            svt_post_full_object(out_results_wrapper);
            // Remove the Input Entry from the Input Queue
            input_entry->input_object_ptr = NULL;
            // The dependent views of a started view-0 picture may start from now on: rescan the input list for them
            if (entry_scs_ptr->static_config.num_views > 1 && entry_ppcs->view_id == 0) {
                for (uint8_t v = 1; v < entry_scs_ptr->multiview.num_views; v++) {
                    svt_aom_assert_err(entry_ppcs->multiview_dep[v - 1] != NULL,
                                       "view-0 picture without dependent view");
                    if (entry_ppcs->multiview_dep[v - 1]) {
                        entry_ppcs->multiview_dep[v - 1]->multiview_base_started = true;
                    }
                }
                restart_list = true;
            }
            svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
            for (uint32_t i = 0; i < enc_ctx->ref_pic_list_length; i++) {
                ref_entry = enc_ctx->ref_pic_list[i];
                if (ref_entry->is_valid) {
                    for (uint8_t idx = 0; idx < entry_ppcs->released_pics_count; idx++) {
                        if (ref_entry->decode_order == entry_ppcs->released_pics[idx]) {
                            ref_entry->dec_order_of_last_ref = entry_ppcs->decode_order;
                        }
                    }
                }
            }
            svt_release_mutex(enc_ctx->ref_pic_list_mutex);
        }

        svt_block_on_mutex(enc_ctx->ref_pic_list_mutex);
        for (uint32_t i = 0; i < enc_ctx->ref_pic_list_length; i++) {
            ref_entry = enc_ctx->ref_pic_list[i];
            if (ref_entry->is_valid) {
                // Remove the entry & release the reference if there are no remaining references
                if (ref_entry->dec_order_of_last_ref <= context_ptr->consecutive_dec_order &&
                    ref_entry->release_enable && ref_entry->reference_available && ref_entry->reference_object_ptr) {
                    // Release the nominal live_count value
                    svt_release_object(ref_entry->reference_object_ptr);
                    ref_entry->reference_object_ptr  = NULL;
                    ref_entry->reference_available   = false;
                    ref_entry->is_ref                = false;
                    ref_entry->is_valid              = false;
                    ref_entry->frame_context_updated = false;
                    ref_entry->feedback_arrived      = false;
                    if (scs->ref_buffer_available_semaphore) {
                        svt_post_semaphore(scs->ref_buffer_available_semaphore);
                    }
                }
            }
        }
        svt_release_mutex(enc_ctx->ref_pic_list_mutex);

        context_ptr->applied_input_wrapper = NULL;
        // Release the Input Picture Demux Results
        svt_release_object(input_pic_demux_wrapper);
        return SVT_ErrorNone;
}

void* svt_aom_picture_manager_kernel(void* input_ptr) {
    ThreadContext* thread_ctx = (ThreadContext*)input_ptr;
    for (;;) {
        if (svt_aom_picture_manager_kernel_iter(thread_ctx->priv) == SVT_NoErrorFifoShutdown) {
            return NULL;
        }
    }
}
