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

#ifndef pd_process_internal_h
#define pd_process_internal_h

#include "pd_process.h"

/* Picture decision helpers of pd_process.c that pd_multiview.c also applies to the dependent pictures of a multi-view
 * stream. Internal to picture decision. */

// Derive the settings used to encode the picture (normative frame header fields and feature levels)
void svt_aom_init_pic_settings(SequenceControlSet* scs, PictureParentControlSet* pcs, PictureDecisionContext* ctx);
// Apply the refresh of the picture to the DPB of picture decision
void svt_aom_update_dpb(PictureParentControlSet* pcs, PictureDecisionContext* ctx);
// Set the frame update type and the layer depth of the picture
void svt_aom_set_gf_group_param(PictureParentControlSet* ppcs);
// Set the layer depth of the picture
void svt_aom_set_layer_depth(PictureParentControlSet* ppcs);
// Set the frame header fields that follow from the final RPS of the picture
void svt_aom_finalize_rps(PictureParentControlSet* pcs);
// Send the picture to motion estimation
SvtErrorType svt_aom_send_picture_out(SequenceControlSet* scs, PictureParentControlSet* pcs,
                                      PictureDecisionContext* ctx);
// SAD search of a block of a 1/16 source picture (at org_x, org_y, in 1/16-picture samples) over a search area of a
// 1/16 reference picture centered on the block and clipped to its padding: the best SAD and its motion vector (in
// full-resolution samples)
void svt_aom_early_hme_b64(uint8_t* sixteenth_b64_buffer, uint32_t sixteenth_b64_buffer_stride,
                           uint8_t hme_search_method, int16_t org_x, int16_t org_y, uint32_t block_width,
                           uint32_t block_height, int16_t sa_width, int16_t sa_height,
                           PictureBufferDesc* sixteenth_ref_pic_ptr, uint64_t* best_sad, Mv* sr_center);

// Average histogram difference of ref_pcs to input_pcs (the temporal filtering error of a neighbor to the central
// picture); counts the regions that differ much in active_region_cnt
uint32_t svt_aom_calc_ahd(SequenceControlSet* scs, PictureParentControlSet* input_pcs, PictureParentControlSet* ref_pcs,
                          uint8_t* active_region_cnt);
// Temporally filter the picture, whose filtering window (temp_filt_pcs_list, past_altref_nframes,
// future_altref_nframes) and noise levels are set, in the motion estimation process
void svt_aom_pd_run_tf(SequenceControlSet* scs, PictureParentControlSet* pcs, PictureDecisionContext* pd_ctx);

#endif // pd_process_internal_h
