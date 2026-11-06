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

bool svt_multiview_pd_deps_ready(EncodeContext* enc_ctx, PictureParentControlSet* base) {
    const uint8_t num_views = base->scs->multiview.num_views;
    // Attached together by an earlier call: the base can wait at the head of the reorder queue for other reasons
    if (base->multiview_dep[num_views - 2]) {
        return true;
    }
    for (uint8_t v = 1; v < num_views; v++) {
        if (!enc_ctx->multiview_park[park_slot(enc_ctx, base->picture_number, num_views, v)]) {
            return false;
        }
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

// Settings of a dependent picture that come from its base: the head of the reorder queue, the mini-GOP loops and the
// reference loop set them on the base. The other settings these steps give the base get a fixed value: a dependent
// picture is an inter picture, in no TPL group, not temporally filtered. Every field is set, since the PPCS is
// recycled, except frm_hdr.show_existing_frame (a slot of the single-view RPS), which only the show-existing frames of
// !USE_IMPLICIT_OUTPUT read. The settings process_pics() gives the base later are copied by
// svt_multiview_pd_send_dependents().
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
        // references of the base, from the DPB before the picture. No implicit ranking.
        MultiviewDepRefs refs;
        svt_multiview_build_dep_refs(&ctx->multiview_dpb,
                                     multiview,
                                     v,
                                     dep->picture_number,
                                     base->av1_ref_signal.ref_poc_array,
                                     base->av2_cm->ref_frames_info.num_total_refs,
                                     dep->temporal_layer_index == 0 ? mrp->base_ref_count : mrp->non_base_ref_count,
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

SvtErrorType svt_multiview_pd_send_dependents(SequenceControlSet* scs, PictureDecisionContext* ctx,
                                              const PictureParentControlSet* base, bool gm_pp_detected) {
    // What process_pics() and the temporal filtering gave the base; the dependent pictures are not temporally filtered.
    // The base may already be in motion estimation, which writes none of these fields but gm_pp_detected (global
    // motion), so that one is the value the base was sent with.
    SvtErrorType status = SVT_ErrorNone;
    for (uint8_t v = 1; status == SVT_ErrorNone && v < scs->multiview.num_views; v++) {
        PictureParentControlSet* dep = base->multiview_dep[v - 1];
        dep->do_tf                   = false;
        dep->ext_mg_id               = base->ext_mg_id;
        dep->ext_mg_size             = base->ext_mg_size;
        dep->gm_pp_detected          = gm_pp_detected;
        dep->filt_to_unfilt_diff     = base->filt_to_unfilt_diff;
        dep->is_noise_level          = base->is_noise_level;
        status                       = svt_aom_send_picture_out(scs, dep, ctx);
    }
    return status;
}
