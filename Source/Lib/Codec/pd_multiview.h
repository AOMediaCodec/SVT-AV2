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

#ifndef pd_multiview_h
#define pd_multiview_h

#include "pd_process.h"

/* Picture decision of multi-view streams (num_views > 1).
 *
 * The view-0 pictures go through picture decision as single-view pictures. A dependent picture (view > 0) waits
 * outside the reorder queue until it is attached to the view-0 picture of its time instant (its base). When the base
 * gets its references and refresh (decode order), its dependent pictures follow it, in view order: they take the
 * position of the base in the prediction structure, their references and storage come from the DPB plan (multiview.h),
 * and process_pics() sends them to motion estimation right after the base. None of these functions runs with a single
 * view. */

/* Parks the dependent picture of pcs_wrapper until svt_multiview_pd_deps_ready() attaches it to its base. */
void svt_multiview_pd_park(EncodeContext* enc_ctx, ObjectWrapper* pcs_wrapper);

/* Whether the dependent pictures of the base have arrived, and those of the next scd_delay view-0 pictures of the
 * reorder queue (the temporal filtering window). When the base's have, attaches them to the base
 * (base->multiview_dep[], dep->multiview_base_ppcs, one live count on the base per dependent picture) and empties their
 * park slots. */
bool svt_multiview_pd_deps_ready(EncodeContext* enc_ctx, PictureParentControlSet* base);

/* Completes the single-view RPS of the base (av1_generate_rps_info(), before the RPS is finalized). Its references are
 * view-0 pictures, since view 0 references the slots of the base slot set only: their views are set to 0. A
 * non-reference base is stored in the scratch slot for inter-view prediction. Checks that the base refreshes only slots
 * of the base slot set (or the scratch slot) and that it is stored. Key frames, which refresh every DPB slot, do not
 * come here. */
void svt_multiview_pd_complete_base_rps(PictureParentControlSet* base, const PictureDecisionContext* ctx);

/* Applies the picture, just applied to the DPB of picture decision (svt_aom_update_dpb()), to the decoder-output
 * model. Both must accept it and agree (always-on checks). */
void svt_multiview_pd_apply_dpb(PictureParentControlSet* pcs, PictureDecisionContext* ctx);

/* Codes the dependent pictures of the base right after it, in view order: settings taken from the base, references,
 * storage, RPS and picture settings. Lists the base and its dependent pictures in ctx->multiview_coding_order. */
void svt_multiview_pd_setup_dependents(SequenceControlSet* scs, PictureParentControlSet* base,
                                       PictureDecisionContext* ctx);

/* Gives the dependent pictures of the mini-GOP the settings their bases get after the reference loop (gf group). */
void svt_multiview_pd_complete_dependents(PictureDecisionContext* ctx);

/* Temporally filters the dependent pictures of the base, which process_pics() has just filtered: each with the window
 * of the base, the pictures of its view at the same time instants (attached to their bases, or still parked; those not
 * arrived yet are left out), the filtering controls and the noise levels of the base. View 0 is not changed. */
SvtErrorType svt_multiview_pd_tf_dependents(SequenceControlSet* scs, PictureDecisionContext* ctx,
                                            PictureParentControlSet* base);

/* Sends the dependent pictures of the base, which process_pics() has just sent, in view order: they follow it in
 * decode order, which the later processes keep (their queues are sized for it). gm_pp_detected: the value the base was
 * sent with. */
SvtErrorType svt_multiview_pd_send_dependents(SequenceControlSet* scs, PictureDecisionContext* ctx,
                                              const PictureParentControlSet* base, bool gm_pp_detected);

#endif // pd_multiview_h
