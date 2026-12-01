/*
* Copyright(c) 2026 Meta Platforms, Inc. and affiliates.
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/

#include <assert.h>

#include "pd_multiview.h"
#include "pd_process_internal.h"
#include "pic_operators.h"
#include "reference_object.h"
#include "sys_resource_manager.h"

// Park slot of the dependent picture of view (> 0) at display time picture_number. The park (enc_ctx->multiview_park)
// is a table of its own, allocated with multi-view only: num_views - 1 slots for each time instant the reorder queue
// can hold, indexed as the reorder queue is, which itself holds view-0 pictures only.
static uint32_t park_slot(const EncodeContext* enc_ctx, uint64_t picture_number, uint8_t num_views, uint8_t view) {
    return (uint32_t)(picture_number % enc_ctx->picture_decision_reorder_queue_size) * (num_views - 1) + view - 1;
}

void svt_multiview_pd_park(EncodeContext* enc_ctx, ObjectWrapper* pcs_wrapper) {
    const PictureParentControlSet* pcs = (const PictureParentControlSet*)pcs_wrapper->object_ptr;
    const uint32_t slot = park_slot(enc_ctx, pcs->picture_number, pcs->scs->multiview.num_views, pcs->view_id);
    svt_aom_assert_err(!enc_ctx->multiview_park[slot], "multi-view: the park slot of a dependent picture is in use");
    enc_ctx->multiview_park[slot] = pcs_wrapper;
}

// The dependent picture of view `view` at the time instant of the view-0 picture pcs: attached to pcs, or still in the
// park; NULL when it has not arrived
static PictureParentControlSet* dependent_at(EncodeContext* enc_ctx, const PictureParentControlSet* pcs, uint8_t view) {
    if (pcs->multiview_dep[view - 1]) {
        return pcs->multiview_dep[view - 1];
    }
    const ObjectWrapper* parked =
        enc_ctx->multiview_park[park_slot(enc_ctx, pcs->picture_number, pcs->scs->multiview.num_views, view)];
    PictureParentControlSet* dep = parked ? (PictureParentControlSet*)parked->object_ptr : NULL;
    return dep && dep->picture_number == pcs->picture_number && dep->view_id == view ? dep : NULL;
}

// Whether the dependent pictures of display time picture_number are all in the park
static bool deps_parked(const EncodeContext* enc_ctx, uint64_t picture_number, uint8_t num_views) {
    for (uint8_t v = 1; v < num_views; v++) {
        if (!enc_ctx->multiview_park[park_slot(enc_ctx, picture_number, num_views, v)]) {
            return false;
        }
    }
    return true;
}

bool svt_multiview_pd_deps_ready(EncodeContext* enc_ctx, PictureParentControlSet* base) {
    const uint8_t num_views = base->scs->multiview.num_views;
    // Not attached by an earlier call (the base can wait at the head of the reorder queue for other reasons)
    if (!base->multiview_dep[num_views - 2]) {
        if (!deps_parked(enc_ctx, base->picture_number, num_views)) {
            return false;
        }
        for (uint8_t v = 1; v < num_views; v++) {
            const uint32_t           slot = park_slot(enc_ctx, base->picture_number, num_views, v);
            PictureParentControlSet* dep  = (PictureParentControlSet*)enc_ctx->multiview_park[slot]->object_ptr;
            svt_aom_assert_err(dep->picture_number == base->picture_number && dep->view_id == v,
                               "multi-view: a parked picture belongs to another time instant");
            // The dependent picture reads the q-index of the base at its rate control input, which releases this count
            svt_object_inc_live_count(base->p_pcs_wrapper_ptr, 1);
            dep->multiview_base_ppcs      = base;
            base->multiview_dep[v - 1]    = dep;
            enc_ctx->multiview_park[slot] = NULL;
        }
    }
    // The temporal filtering of the dependent pictures (svt_multiview_pd_tf_dependents()) reads the dependent pictures
    // of the time instants in the scd_delay window, as the filtering of the base reads its view-0 pictures: they are
    // waited for as well, so that the filtered pictures do not depend on the order the pictures arrive in
    for (uint32_t i = 1; i <= base->scs->scd_delay; i++) {
        uint32_t idx = (uint32_t)base->pic_decision_reorder_queue_idx + i;
        idx -= idx >= enc_ctx->picture_decision_reorder_queue_size ? enc_ctx->picture_decision_reorder_queue_size : 0;
        const ObjectWrapper* next = enc_ctx->picture_decision_reorder_queue[idx]->ppcs_wrapper;
        // check_window_availability() waits for the view-0 pictures
        if (!next) {
            break;
        }
        if (!deps_parked(enc_ctx, ((const PictureParentControlSet*)next->object_ptr)->picture_number, num_views)) {
            return false;
        }
    }
    return true;
}

void svt_multiview_pd_complete_base_rps(PictureParentControlSet* base, const PictureDecisionContext* ctx) {
    const MultiviewConfig* multiview = &base->scs->multiview;
    Av1RpsNode*            rps       = &base->av1_ref_signal;
    // The references of view 0 are view-0 pictures
    for (int i = 0; i < INTER_REFS_PER_FRAME; i++) {
        assert(i >= base->av2_cm->ref_frames_info.num_total_refs || ctx->dpb[rps->ref_dpb_index[i]].view_id == 0);
        rps->ref_view[i] = 0;
    }
    (void)ctx;
    // View 0 refreshes the slots of its single-view reference structure only
    svt_aom_assert_err(!(rps->refresh_frame_mask & ~multiview->base_slot_mask),
                       "multi-view: a view-0 picture refreshes a slot outside the base slot set");
    // The dependent pictures of the time instant predict from the picture, so it is stored. A non-reference picture
    // refreshes no slot: the scratch slot stores it for the inter-view prediction of view 1 (the DPB plan has a scratch
    // slot whenever view 0 has non-reference pictures).
    if (!base->is_ref) {
        svt_aom_assert_err(!rps->refresh_frame_mask && multiview->scratch_slot >= 0,
                           "multi-view: a non-reference view-0 picture refreshes a slot, or there is no scratch slot");
        base->multiview_iv_ref  = true;
        rps->refresh_frame_mask = multiview->scratch_slot >= 0 ? (uint16_t)(1 << multiview->scratch_slot) : 0;
    }
    svt_aom_assert_err(rps->refresh_frame_mask != 0, "multi-view: a view-0 picture is not stored in the DPB");
}

void svt_multiview_pd_apply_dpb(PictureParentControlSet* pcs, PictureDecisionContext* ctx) {
    const MultiviewDpbPic pic = {
        .picture_number = pcs->picture_number,
        .decode_order   = pcs->decode_order,
        .view_id        = pcs->view_id,
        .temporal_layer = pcs->temporal_layer_index,
        .key_frame      = pcs->frm_hdr.frame_type == KEY_FRAME,
        .show_frame     = pcs->frm_hdr.show_frame,
        .refresh_mask   = pcs->av1_ref_signal.refresh_frame_mask,
    };
    svt_aom_assert_err(svt_multiview_dpb_apply(&ctx->multiview_dpb, &pic),
                       "multi-view: a picture refreshes the slot of a picture not output yet, or a hidden picture is "
                       "not stored");
    svt_aom_assert_err(svt_multiview_dpb_matches(&ctx->multiview_dpb, ctx->dpb),
                       "multi-view: the decoder-output model and the DPB of picture decision differ");
}

// 1/16 source picture of a picture, or NULL
static PictureBufferDesc* sixteenth_pic(const PictureParentControlSet* pcs) {
    return pcs && pcs->pa_ref_pic_wrapper
        ? ((PaReferenceObject*)pcs->pa_ref_pic_wrapper->object_ptr)->sixteenth_downsampled_picture_ptr
        : NULL;
}

// 1/16 source picture of (picture_number, view): a picture of the mini-GOP, else a picture of the DPB of the
// pre-analysis references; NULL if neither holds it
static PictureBufferDesc* find_sixteenth_pic(const PictureDecisionContext* ctx, EncodeContext* enc_ctx,
                                             uint64_t picture_number, uint8_t view) {
    for (uint32_t i = 0; i < ctx->mg_size; i++) {
        const PictureParentControlSet* pcs = ctx->mg_pictures_array[i];
        if (pcs->picture_number == picture_number) {
            return sixteenth_pic(view == 0 ? pcs : pcs->multiview_dep[view - 1]);
        }
    }
    PictureBufferDesc* pic = NULL;
    svt_block_on_mutex(enc_ctx->pd_dpb_mutex);
    for (int i = 0; i < REF_FRAMES && !pic; i++) {
        const PaReferenceEntry* entry = enc_ctx->pd_dpb[i];
        if (entry->is_valid && entry->picture_number == picture_number && entry->view_id == view &&
            entry->input_object_ptr) {
            pic = ((PaReferenceObject*)entry->input_object_ptr->object_ptr)->sixteenth_downsampled_picture_ptr;
        }
    }
    svt_release_mutex(enc_ctx->pd_dpb_mutex);
    return pic;
}

/* Percentage of the 64x64 blocks of a dependent picture where inter-view prediction from view 0 of the time instant
 * beats the nearest past and future references of the view, from SAD searches on the 1/16 source pictures: a wide and
 * flat search area for the disparity, a square one for the motion. -1 when a picture is missing. It reads source
 * pictures only, so the result does not depend on the threading. */
static int inter_view_share(const PictureDecisionContext* ctx, EncodeContext* enc_ctx,
                            const PictureParentControlSet* dep, const PictureParentControlSet* base) {
    PictureBufferDesc* dep_pic  = sixteenth_pic(dep);
    PictureBufferDesc* base_pic = sixteenth_pic(base);
    // Nearest past and future reference times of the base, which the dependent picture references in its own view
    int64_t past = -1, future = -1;
    for (int i = 0; i < base->av2_cm->ref_frames_info.num_total_refs; i++) {
        const int64_t t = (int64_t)base->av1_ref_signal.ref_poc_array[i];
        if (t < (int64_t)dep->picture_number && t > past) {
            past = t;
        }
        if (t > (int64_t)dep->picture_number && (future < 0 || t < future)) {
            future = t;
        }
    }
    PictureBufferDesc* temporal_pic[2] = {
        past >= 0 ? find_sixteenth_pic(ctx, enc_ctx, (uint64_t)past, dep->view_id) : NULL,
        future >= 0 ? find_sixteenth_pic(ctx, enc_ctx, (uint64_t)future, dep->view_id) : NULL};
    if (!dep_pic || !base_pic || (!temporal_pic[0] && !temporal_pic[1])) {
        return -1;
    }
    uint32_t wins = 0, blocks = 0;
    for (uint32_t y = 0; y + 64 <= dep->aligned_height; y += 64) {
        for (uint32_t x = 0; x + 64 <= dep->aligned_width; x += 64) {
            uint8_t*      blk = &dep_pic->y_buffer[(y >> 2) * dep_pic->y_stride + (x >> 2)];
            const int16_t bx  = (int16_t)(x >> 2);
            const int16_t by  = (int16_t)(y >> 2);
            uint64_t      iv_sad, sad;
            uint64_t      temporal_sad = UINT64_MAX;
            Mv            mv;
            svt_aom_early_hme_b64(
                blk, dep_pic->y_stride, FULL_SAD_SEARCH, bx, by, 16, 16, 64, 8, base_pic, &iv_sad, &mv);
            for (int r = 0; r < 2; r++) {
                if (temporal_pic[r]) {
                    svt_aom_early_hme_b64(
                        blk, dep_pic->y_stride, FULL_SAD_SEARCH, bx, by, 16, 16, 48, 48, temporal_pic[r], &sad, &mv);
                    temporal_sad = AOMMIN(temporal_sad, sad);
                }
            }
            wins += iv_sad < temporal_sad;
            blocks++;
        }
    }
    return blocks ? (int)(100 * wins / blocks) : -1;
}

// Settings of a dependent picture that come from its base: the head of the reorder queue, the mini-GOP loops and the
// reference loop set them on the base. The other settings these steps give the base get a fixed value: a dependent
// picture is an inter picture, in no TPL group, and not filtered until svt_multiview_pd_tf_dependents(). Every field
// is set, since the PPCS is recycled, except frm_hdr.show_existing_frame (a slot of the single-view RPS), which only
// the show-existing frames of !USE_IMPLICIT_OUTPUT read. The settings process_pics() gives the base later are copied
// by svt_multiview_pd_send_dependents().
static void inherit_from_base(PictureParentControlSet* dep, const PictureParentControlSet* base) {
    // The base keeps the time instant resource coordination gave it (no overlays)
    svt_aom_assert_err(dep->picture_number == base->picture_number,
                       "multi-view: picture decision renumbered a view-0 picture");
    dep->pred_structure                 = base->pred_structure;
    dep->pre_assignment_buffer_count    = base->pre_assignment_buffer_count;
    dep->pred_struct_ptr                = base->pred_struct_ptr;
    dep->pred_struct_index              = base->pred_struct_index;
    dep->temporal_layer_index           = base->temporal_layer_index;
    dep->is_highest_layer               = base->is_highest_layer;
    dep->hierarchical_levels            = base->hierarchical_levels;
    dep->hierarchical_layers_diff       = base->hierarchical_layers_diff;
    dep->init_pred_struct_position_flag = base->init_pred_struct_position_flag;
    dep->pic_idx_in_mg                  = base->pic_idx_in_mg;
    dep->last_idr_picture               = base->last_idr_picture;
    dep->frame_offset                   = base->frame_offset;
    dep->is_startup_gop                 = base->is_startup_gop;
    dep->transition_present             = base->transition_present;
    dep->sc_class1                      = base->sc_class1;
    dep->sc_class2                      = base->sc_class2;
    dep->end_of_sequence_flag           = base->end_of_sequence_flag;
    // The rate control interval of the time instant (update_rc_param_queue() counts view-0 pictures)
    dep->rate_control_param_ptr = base->rate_control_param_ptr;
    dep->ahd_error              = base->ahd_error;
    dep->frm_hdr.show_frame     = base->frm_hdr.show_frame;
    dep->has_show_existing      = base->has_show_existing;

    dep->slice_type             = B_SLICE;
    dep->frm_hdr.frame_type     = INTER_FRAME;
    dep->idr_flag               = false;
    dep->cra_flag               = false;
    dep->scene_change_flag      = false;
    dep->is_alt_ref             = 0;
    dep->is_overlay             = 0;
    dep->tpl_group_size         = 0;
    dep->ext_group_size         = 0;
    dep->tpl_is_valid           = 0;
    dep->r0_gen                 = false;
    dep->r0_qps                 = false;
    dep->r0_delta_qp_md         = false;
    dep->r0_delta_qp_quant      = false;
    dep->do_tf                  = false;
    dep->avm_gfu_boost          = 0;
    dep->first_frame_in_minigop = 0;
    dep->multiview_base_started = false;
    // TIP-first chains the view-0 pictures of a temporal layer: a dependent picture starts from an empty state and has
    // neither a parent nor a child to wait for
    dep->tip_first_prev_decode_order       = -1;
    dep->tip_first_reset                   = true;
    dep->tip_first_parent_decode_order     = -1;
    dep->tip_first_parent_taken            = false;
    dep->tip_first_parent_tip              = false;
    dep->tip_first_wait_child_decode_order = -1;
}

void svt_multiview_pd_setup_dependents(SequenceControlSet* scs, PictureParentControlSet* base,
                                       PictureDecisionContext* ctx) {
    const MultiviewConfig* multiview = &scs->multiview;
    const MrpCtrls*        mrp       = &scs->mrp_ctrls;
    svt_aom_assert_err(ctx->multiview_coding_order_count + multiview->num_views <=
                           sizeof(ctx->multiview_coding_order) / sizeof(ctx->multiview_coding_order[0]),
                       "multi-view: too many pictures in the mini-GOP");
    ctx->multiview_coding_order[ctx->multiview_coding_order_count++] = base;
    for (uint8_t v = 1; v < multiview->num_views; v++) {
        PictureParentControlSet* dep = base->multiview_dep[v - 1];
        inherit_from_base(dep, base);
        // Right after the base and the lower views of the time instant in decode order
        dep->decode_order               = base->temporal_unit_decode_order * multiview->num_views + v;
        dep->temporal_unit_decode_order = base->temporal_unit_decode_order;

        // DPB before the picture
        for (int i = 0; i < REF_FRAMES; i++) {
            dep->dpb_decode_order[i]   = ctx->dpb[i].decode_order;
            dep->dpb_picture_number[i] = ctx->dpb[i].picture_number;
            dep->dpb_view[i]           = ctx->dpb[i].view_id;
            dep->dpb_ref_valid[i]      = ctx->dpb[i].ref_valid;
        }
        for (int i = 0; i < INTER_REFS_PER_FRAME; i++) {
            dep->ref_order_remap[i] = (uint8_t)i;
        }
        dep->av2_cm->implicit_ref_frame_map = 0;

        // References: the lower views of the time instant, and the pictures of the view at the display times of the
        // references of the base, from the DPB before the picture. No implicit ranking. Above the base layer, the
        // lower views are kept only where inter-view prediction helps: in the list, an inter-view reference costs the
        // temporal tools that assume the first references are the nearest past and future pictures (compound pairs,
        // skip mode, TIP).
        bool inter_view = true;
        if (dep->temporal_layer_index > 0) {
            const int share = inter_view_share(ctx, scs->enc_ctx, dep, base);
            inter_view      = share < 0 || share >= multiview->iv_min_share;
        }
        MultiviewDepRefs refs;
        svt_multiview_build_dep_refs(&ctx->multiview_dpb,
                                     multiview,
                                     v,
                                     dep->picture_number,
                                     base->av1_ref_signal.ref_poc_array,
                                     base->av2_cm->ref_frames_info.num_total_refs,
                                     dep->temporal_layer_index == 0 ? mrp->base_ref_count : mrp->non_base_ref_count,
                                     inter_view,
                                     &refs);
        svt_aom_assert_err(refs.count > 0, "multi-view: a dependent picture has no reference");
        // Storage: a reference in the pool of the view at a reference time instant, the scratch slot for the next view
        // at a non-reference one, else not stored (at most one slot)
        bool      is_ref = false;
        bool      iv_ref = false;
        const int slot   = svt_multiview_dep_storage(&ctx->multiview_dpb, multiview, v, base->is_ref, &is_ref, &iv_ref);
        svt_aom_assert_err(slot >= 0 || dep->frm_hdr.show_frame,
                           "multi-view: a hidden dependent picture is not stored");
        dep->is_ref           = is_ref;
        dep->multiview_iv_ref = iv_ref;

        Av1RpsNode* rps         = &dep->av1_ref_signal;
        rps->refresh_frame_mask = slot >= 0 ? (uint16_t)(1 << slot) : 0;
        for (int i = 0; i < INTER_REFS_PER_FRAME; i++) {
            rps->ref_dpb_index[i] = refs.slot[i];
            rps->ref_poc_array[i] = refs.picture_number[i];
            rps->ref_view[i]      = refs.view_id[i];
        }
        dep->av2_cm->ref_frames_info.num_total_refs = refs.count;
        svt_aom_finalize_rps(dep);

        svt_aom_set_layer_depth(dep);
        svt_aom_update_dpb(dep, ctx);
        svt_multiview_pd_apply_dpb(dep, ctx);
        svt_aom_init_pic_settings(scs, dep, ctx);
        ctx->multiview_coding_order[ctx->multiview_coding_order_count++] = dep;

        // The dependent picture takes the position of its base in the prediction structure
        assert(dep->temporal_layer_index == base->temporal_layer_index &&
               dep->frm_hdr.show_frame == base->frm_hdr.show_frame &&
               dep->hierarchical_levels == base->hierarchical_levels &&
               dep->pred_struct_index == base->pred_struct_index &&
               dep->temporal_unit_decode_order == base->temporal_unit_decode_order &&
               dep->decode_order == base->decode_order + v);
    }
}

void svt_multiview_pd_complete_dependents(PictureDecisionContext* ctx) {
    for (uint32_t i = 0; i < ctx->multiview_coding_order_count; i++) {
        PictureParentControlSet* dep = ctx->multiview_coding_order[i];
        if (dep->view_id > 0) {
            dep->first_frame_in_minigop = 0;
            svt_aom_set_gf_group_param(dep);
            // The final value of the base (the alt ref loop clears it before an alt ref)
            dep->has_show_existing = dep->multiview_base_ppcs->has_show_existing;
        }
    }
}

SvtErrorType svt_multiview_pd_tf_dependents(SequenceControlSet* scs, PictureDecisionContext* ctx,
                                            PictureParentControlSet* base) {
    if (!base->tf_ctrls.enabled) {
        return SVT_ErrorNone;
    }
    const int window = base->past_altref_nframes + base->future_altref_nframes + 1;
    for (uint8_t v = 1; v < scs->multiview.num_views; v++) {
        PictureParentControlSet* dep = base->multiview_dep[v - 1];
        // The window of the base, with the pictures of the view at the same time instants
        int past = 0, future = 0, count = 0;
        memset(dep->temp_filt_pcs_list, 0, sizeof(dep->temp_filt_pcs_list));
        for (int i = 0; i < window; i++) {
            PictureParentControlSet* pic = i == base->past_altref_nframes
                ? dep
                : dependent_at(scs->enc_ctx, base->temp_filt_pcs_list[i], v);
            if (pic) {
                past += i < base->past_altref_nframes;
                future += i > base->past_altref_nframes;
                dep->temp_filt_pcs_list[count++] = pic;
            }
        }
        if (!(past + future)) {
            continue;
        }
        // The settings of the base, with the HME levels its signal derivation gave from them (the dependent picture's
        // were derived from the tf_ctrls of a picture that is not filtered)
        dep->tf_ctrls                  = base->tf_ctrls;
        dep->tf_enable_hme_flag        = base->tf_enable_hme_flag;
        dep->tf_enable_hme_level0_flag = base->tf_enable_hme_level0_flag;
        dep->tf_enable_hme_level1_flag = base->tf_enable_hme_level1_flag;
        dep->tf_enable_hme_level2_flag = base->tf_enable_hme_level2_flag;
        dep->past_altref_nframes       = past;
        dep->future_altref_nframes     = future;
        // The errors of the neighbors to the central picture, as derive_tf_window_params() gives them
        uint64_t tot_luma = 0;
        int      tot_err  = 0;
        for (int i = 0; i < count; i++) {
            if (i == past) {
                continue;
            }
            PictureParentControlSet* pic               = dep->temp_filt_pcs_list[i];
            uint8_t                  active_region_cnt = 0;
            pic->tf_ahd_error_to_central               = svt_aom_calc_ahd(scs, dep, pic, &active_region_cnt);
            pic->tf_active_region_present              = active_region_cnt > 0;
            tot_luma += pic->avg_luma;
            tot_err += pic->tf_ahd_error_to_central;
        }
        dep->tf_avg_luma      = tot_luma / (past + future);
        dep->tf_avg_ahd_error = tot_err / (past + future);
        // The noise levels of the base: the same scene, from another camera
        memcpy(dep->noise_levels_log1p_fp16, base->noise_levels_log1p_fp16, sizeof(dep->noise_levels_log1p_fp16));
        dep->is_noise_level      = base->is_noise_level;
        dep->filt_to_unfilt_diff = base->filt_to_unfilt_diff;
        // High bit depth: the 16-bit central picture the filter works on (it packs the other pictures itself)
        if (scs->static_config.encoder_bit_depth > SVT_EIGHT_BIT) {
            PictureBufferDesc* central = dep->enhanced_pic;
            SVT_MALLOC_ARRAY(dep->altref_buffer_highbd[PLANE_Y], central->luma_size);
            if (dep->tf_ctrls.chroma_lvl) {
                SVT_MALLOC_ARRAY(dep->altref_buffer_highbd[PLANE_U], central->chroma_size);
                SVT_MALLOC_ARRAY(dep->altref_buffer_highbd[PLANE_V], central->chroma_size);
            }
            svt_aom_pack_highbd_pic(central, dep->altref_buffer_highbd, scs->subsampling_x, scs->subsampling_y);
        }
        svt_aom_pd_run_tf(scs, dep, ctx);
    }
    return SVT_ErrorNone;
}

SvtErrorType svt_multiview_pd_send_dependents(SequenceControlSet* scs, PictureDecisionContext* ctx,
                                              const PictureParentControlSet* base, bool gm_pp_detected) {
    // What process_pics() gave the base (do_tf is the dependent picture's own, see svt_multiview_pd_tf_dependents()).
    // The base may already be in motion estimation, which writes none of these fields but gm_pp_detected (global
    // motion), so that one is the value the base was sent with.
    SvtErrorType status = SVT_ErrorNone;
    for (uint8_t v = 1; status == SVT_ErrorNone && v < scs->multiview.num_views; v++) {
        PictureParentControlSet* dep = base->multiview_dep[v - 1];
        dep->ext_mg_id               = base->ext_mg_id;
        dep->ext_mg_size             = base->ext_mg_size;
        dep->gm_pp_detected          = gm_pp_detected;
        dep->filt_to_unfilt_diff     = base->filt_to_unfilt_diff;
        dep->is_noise_level          = base->is_noise_level;
        status                       = svt_aom_send_picture_out(scs, dep, ctx);
    }
    return status;
}
